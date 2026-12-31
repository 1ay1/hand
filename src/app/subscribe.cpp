// hand::App — what the program listens to: one reader stream per shell,
// the blink, the 1 Hz clock, and frames only while something animates.

#include "detail.hpp"
#include "fx/fx.hpp"

#include <hand/core/shell.hpp>

#include <mayag/widget/term_dialog.hpp>
#include <mayag/widget/terminal/overlays.hpp>
#include <mayag/widget/toast.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>

namespace hand {

using namespace mayag;
using namespace mayag::dsl;
using namespace hand::detail;

void App::subscribe_rest(const Model& m, std::vector<Sub>& s) {
    // every shell keeps running (each pane of each tab): one reader per session, keyed by its id
    m.each_session([&](const Session& se) {
        if (se.pty) s.push_back(Sub::stream("pty." + std::to_string(se.sid.get()), fx::read_pty, se.pty.share(), se.sid));
    });
    // ...and a tab closed a moment ago, held for an undo: it runs on meanwhile
    for (const Model::ClosedTab& ct : m.closed) {
        if (ct.tab.pty) s.push_back(Sub::stream("pty." + std::to_string(ct.tab.sid.get()), fx::read_pty, ct.tab.pty.share(), ct.tab.sid));
        for (const Session& p : ct.tab.panes)
            if (p.pty) s.push_back(Sub::stream("pty." + std::to_string(p.sid.get()), fx::read_pty, p.pty.share(), p.sid));
    }
    // activity sparklines; the layout kept; a sticky command's clock; and a
    // kept tab's screen, until the keeper has it (one resting tab: no timer)
    bool second = m.tab_count() > 1 || !m.tab().panes.empty();
    // (the tabs page: a row that says its tab prints stops saying so)
    if (m.tab().tabs_page && std::ranges::any_of(m.ssh.tabs_page.glances, [&](const auto& g) { return link_clock(m) - g.second.printed < 4.0; })) second = true;
    if (const auto st = sticky_of(m); st && st->ran && !st->finished) second = true;
    m.each_session([&](const Session& se) { second = second || (se.pty && se.kept && se.bytes != se.kept_saved); });
    if (second) s.push_back(Sub::every(std::chrono::milliseconds(1000), Msg{Second{}}));
    // colors.pair: the desktop's light / dark, watched only while there is a pair to switch to
    if (m.cfg.scheme_pair >= 0 && m.env.watch_desktop) s.push_back(Sub::stream("desktop", fx::watch_desktop));
    // a dropped ssh tab reconnects by itself, on a schedule (the card counts down)
    bool retrying = false, elsewhere = false;
    m.each_session([&](const Session& se) {
        retrying = retrying || (se.link.dropped && se.link.retry_at >= 0.0) || place_down(m, se) != nullptr;
        // ...or on its way there: ssh may ask this window something meanwhile
        elsewhere = elsewhere || !se.place.empty() || (se.starting && se.remote && m.cfg.ssh_keep_there);
    });
    if (retrying) s.push_back(Sub::every(std::chrono::milliseconds(250), Msg{RetryTick{}}));
    // tabs kept on other machines: how their links are doing (the keepers say),
    // and ssh's questions for them; the hosts page too, which counts the tabs
    // kept on each host; and a question still open (its answer settles it)
    if ((elsewhere || m.ssh.manager.open || m.tab().tabs_page || !m.ssh.questions.empty() || !m.ssh.gather.empty() || !m.ssh.gather_keys.empty()) && m.env.keeper && !m.cfg.demo) s.push_back(Sub::stream("places." + m.env.keep_address, fx::watch_places, m.env.keep_address));
    // the tabs page's preview: the selected tab's screen, from the keeper that holds it;
    // and a tab in view here that another window shows, followed live (tabs.mirror)
    {
        std::vector<LookAt> looks = mirror_targets(m);
        if (const auto at = look_target(m); at && std::ranges::find(looks, *at) == looks.end()) looks.push_back(*at);
        for (const LookAt& at : looks) s.push_back(Sub::stream("look." + at.address + "#" + std::to_string(at.tab), fx::watch_look, at.address, at.tab));
    }
    // ...and its rows: what every listed tab shows now, from each keeper that lists some
    if (m.tab().tabs_page && m.cfg.tabs_glance && m.env.keeper && !m.cfg.demo)
        for (const auto& [address, rows] : m.ssh.listed)
            if (!rows.empty()) s.push_back(Sub::stream("glance." + address, fx::watch_glances, address));
    // a kept tab may be wanted by a window on another computer: its keeper asks here
    if (m.env.keeper && !m.cfg.demo) {
        std::vector<std::string> at;
        m.each_session([&](const Session& se) {
            if (se.kept && (se.pty || se.lent) && se.kept_tab != 0 && std::ranges::find(at, se.kept_address) == at.end()) at.push_back(se.kept_address);
        });
        for (const std::string& a : at) s.push_back(Sub::stream("wanted." + a, fx::watch_wanted, a));
    }
    // the hosts page's live tunnel status: who listens on each -L / -D port
    if (m.ssh.manager.open) s.push_back(Sub::every(std::chrono::milliseconds(900), Msg{TunnelProbe{}}));
    // the connected ssh tab in front: its round trip, every 20 s, over the
    // shared connection (without multiplexing each probe would be a login)
    if (const Session& se = m.tab(); se.remote && m.cfg.ssh_multiplex && se.link.launched && se.link.answered && !se.link.dropped)
        s.push_back(Sub::every(std::chrono::milliseconds(20000), Msg{TabLinkProbe{}}));
    // (the blink is a one-shot timer the update seam re-arms each time its
    // phase restarts -- a key, output, focus -- and stops once it rests: an
    // idle window has no timer left and draws nothing)
}

std::string frames_wanted_by(const Model& m) {
    const auto cur = detail::cursor_of(m, m.tab());
    const bool gliding = m.cfg.cursor_anim != CursorAnim::none &&
                         (!m.tab().cur_known || !motion::cursor_settled(m.tab().fx, m.cfg.cursor_anim, m.tab().cur_x, m.tab().cur_y,
                                                                  static_cast<float>(cur.col), static_cast<float>(cur.row)));
    const bool breathing = m.cfg.blink_style == BlinkStyle::breathe && m.cfg.cursor_blink && m.focused && !blink_resting(m);
    const bool tailing = m.tab().trail.moving;
    const bool strip_goal = m.cfg.strip_always() || m.tab_count() > 1;
    // Every reason the model needs frames, by name: --motion prints the ones
    // that held on a frame that changed no pixel (a fade that ran past
    // visible, a timer counted in frames).
    const std::pair<const char*, bool> reasons[] = {
        {"cursor glide", gliding},
        {"cursor breathe", breathing},
        {"cursor trail", tailing},
        {"cursor fx", m.tab().fx.busy()},
        // the cursor moved: the next Tick decides whether a typed move fires its
        // effect (and records where it is). Without this an effect fired only
        // if something ELSE was animating -- a toast's frames had masked it.
        {"cursor moved", m.cfg.cursor_fx != CursorFx::none && (cur.col != m.tab().fx.last_col || cur.row != m.tab().fx.last_row)},
        {"dialog", m.dialog.t != (m.dialog.ask.has_value() ? 1.0f : 0.0f)},   // its entrance/exit; the pulse schedules itself
        {"question", m.ssh.asked_t != (m.ssh.questions.empty() ? 0.0f : 1.0f)},   // ssh's question: its entrance
        {"copy flash", m.cfg.sel_flash && m.time - m.tab().copy_flash_at < 0.45},
        // (the tab pill is a Tracked: the host steps it and asks for its frames
        //  while the strip is drawn -- no reason of ours)
        {"strip slide", m.strip.t != (strip_goal ? 1.0f : 0.0f)},
        {"tab switch", m.strip.switch_t < 1.0f},
        {"tab drag", m.strip.drag_tab >= 0},
        {"dock preview", m.strip.dock_t != (dock_goal(m) ? 1.0f : 0.0f)},
        {"pane drag", m.arrange.hold.has_value()},
        {"arrange", m.arrange.t != (m.arrange.open && !m.tab().page() ? 1.0f : 0.0f)},
        {"panes", !panes_settled(m)},
        {"tab numbers", m.strip.show_numbers},
        {"scroll glide", m.tab().scroll_d != m.tab().scroll_goal},
        {"output glide", m.tab().out_shift != 0.0f},
        {"bell", m.tab().bell_at >= 0.0 && m.time - m.tab().bell_at < (m.cfg.bell_shake ? static_cast<double>(kBellShake) : m.cfg.visual_bell ? 0.2 : 0.0)},
        {"blink fade", m.cfg.blink_style == BlinkStyle::fade && m.tab().cur_a != (cursor_lit(m) ? 1.0f : 0.0f)},
        {"edge scroll", m.tab().selecting && m.tab().sel_edge != 0.0f},
        {"minimap", m.minimap.width != mm_goal(m)},
        {"peek", m.minimap.peek_t != ((m.cfg.peek && m.minimap.hover_y >= 0.0f) ? 1.0f : 0.0f)},
        {"live tail", m.tab().tail_t != (tail_wanted(m) ? 1.0f : 0.0f)},
        {"recentre", (m.origin_goal >= 0.0f && m.metrics.origin_x != m.origin_goal) || (m.origin_goal_y >= 0.0f && m.metrics.origin_y != m.origin_goal_y)},
        {"sticky header", m.tab().sticky_t != (sticky_of(m) ? 1.0f : 0.0f)},
        {"link dropped", m.tab().link.dropped && detail::link_clock(m) - m.tab().link.dropped_at < 0.3},   // the card's entrance
        {"place down", [&] {   // a kept tab's card, the same
            const auto* pl = detail::place_down(m, m.tab());
            return pl != nullptr && pl->down_at >= 0.0 && detail::link_clock(m) - pl->down_at < 0.3;
        }()},
    };
    std::string why;
    for (const auto& [name, on] : reasons)
        if (on) why += (why.empty() ? "" : ",") + std::string{name};
    return why;
}

App::Sub App::subscribe(const Model& m) {
    std::vector<Sub> s;
    subscribe_rest(m, s);
    // a minimap held behind streaming output: while it streams, the output
    // itself brings the map up to date (and this never fires: it starts
    // again each time the map is held anew); this is for when it stops
    bool map_held = false;
    m.each_session([&](const Session& se) { map_held = map_held || se.map_held; });
    // (longer than detail::pace_minimap's pace, or it would be the pace)
    if (map_held) s.push_back(Sub::every(std::chrono::milliseconds(350), Msg{MapDue{}}));
    // A blink alone needs no frame per refresh: one cell's slow fade is as
    // smooth in 33 ms steps, and at 100 Hz that is a third of the wakeups for
    // as long as the cursor blinks. Anything else moving runs on the display's clock.
    // So does a blink while output streams: on a timer of its own every step
    // of the fade was a frame beside the output's (a spinner's 60 frames a
    // second were 90 while the cursor faded); on the display's clock the
    // output rides the fade's frame, and it is one.
    const std::string why = frames_wanted_by(m);
    const bool streaming = m.tab().out_ms >= 0 && m.wall_ms - m.tab().out_ms < 50;
    if (m.env.blink_timer && !streaming && (why == "blink fade" || why == "cursor breathe"))
        s.push_back(Sub::every(std::chrono::milliseconds(33), Msg{Tick{0.033}}));
    else if (!why.empty())
        s.push_back(Sub::on_frame([](double dt) -> Msg { return Tick{dt}; }));
    return Sub::batch(std::move(s));
}

}  // namespace hand
