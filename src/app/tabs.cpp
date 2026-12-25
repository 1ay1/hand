// hand::App — tabs: open, close, switch, reorder.

#include "detail.hpp"
#include "fx/fx.hpp"

#include <hand/core/shell.hpp>

#include <mayag/widget/term_dialog.hpp>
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

App::Cmd App::update(Model& m, NewTab) {
    // the new tab opens where you are (on that machine too, from an ssh tab)
    Session ns = m.tab().page() ? spawn_session(m, "") : spawn_like(m, m.tab());
    const bool first_split = m.tab_count() == 1 && !m.cfg.strip_always();
    const std::size_t i = m.tabs.insert(m.cfg.tabs_new_end ? m.tab_count() : m.active() + 1, std::move(ns));
    m.strip.switch_dir = 1;
    activate(m, i);
    m.strip.switch_t = m.cfg.motion ? 0.0f : 1.0f;
    if (first_split && !m.cfg.motion) m.strip.t = 1.0f;
    fit(m);
    if (m.tab_count() == 2) teach(m, Tip::tabs);
    return SetTitle{m.tab().title};
}

App::Cmd App::update(Model& m, CloseTab c) {
    const std::size_t i = c.tab.get();
    if (i >= m.tab_count()) return {};
    if (c.confirm == Confirm::asking && m.cfg.close_confirm != CloseConfirm::never && !m.dialog.ask) {
        bool busy = !busy_of(m, m.at(i), nullptr).empty();
        for (const Session& p : m.at(i).panes) busy = busy || !busy_of(m, p, nullptr).empty();
        if (busy || m.cfg.close_confirm == CloseConfirm::always) {
            m.dialog.ask = Ask{.kind = m.tab_count() == 1 ? Ask::Kind::quit : Ask::Kind::close_tab, .sid = m.at(i).sid, .focus = 1};
            return {};
        }
    }
    if (m.tab_count() == 1) {   // the last one: like foot, the window goes with it
        // ...and its programs end, kept or not: closing a tab is not closing the window
        std::vector<Cmd> out = end_closed(m);
        if (m.at(i).pty) out.push_back(Cmd::run(fx::pty_release, m.at(i).pty.share()));
        for (const Session& p : m.at(i).panes)
            if (p.pty) out.push_back(Cmd::run(fx::pty_release, p.pty.share()));
        if (!m.cfg.demo) out.push_back(Cmd::run(fx::save_config, m.cfg, m.env.config_path));
        out.push_back(Cmd::quit());
        return Cmd::batch(std::move(out));
    }
    if (i == m.active()) {
        const std::size_t to = i + 1 < m.tab_count() ? i + 1 : i - 1;   // the neighbour on the right, else left
        m.strip.switch_dir = to > i ? 1 : -1;
        activate(m, to);
        m.strip.switch_t = m.cfg.motion ? 0.0f : 1.0f;
    }
    // the closing session's pty dies with its Session (SIGHUP to the shell)
    const bool closing_settings = m.at(i).settings;
    const SessionId gone = m.at(i).sid;
    std::vector<Cmd> teardown;
    const bool runs = m.at(i).pty || std::ranges::any_of(m.at(i).panes, [](const Session& p) { return static_cast<bool>(p.pty); });
    if (!c.ended && !m.at(i).page() && runs) {
        // a shell: not ended yet. It is held a moment, still running, and
        // Undo (the toast, ctrl+shift+r) puts it back exactly as it was --
        // a kept tab's program, a remote shell's, a build half done
        const std::string where = m.at(i).place.empty() ? std::string{} : " on " + m.at(i).place;
        const std::uint64_t serial = ++m.closed_serial;
        m.closed.push_back(Model::ClosedTab{.tab = m.tabs.take(i), .at = i, .serial = serial});
        if (m.closed.size() > kMaxClosed) {   // a burst of closes: the oldest ends now
            std::vector<Cmd> old = end_closed(m, m.closed.front().serial);
            for (Cmd& x : old) teardown.push_back(std::move(x));
        }
        m.toast.card = Toast{.title = "tab closed" + where,
                             .body = "it ends in " + std::to_string(Model::kUndoMs / 1000) + " s \u00B7 ctrl+shift+r brings it back",
                             .kind = Toast::Kind::info, .action = "undo"};
        ++m.toast.serial;
        teardown.push_back(Cmd::after(std::chrono::milliseconds(Model::kUndoMs), Msg{ClosedDue{serial}}));
    } else {
        // The pty's destructor joins its spawn worker, closes the ConPTY and waits on
        // the shell (up to 250 ms): never on the UI thread. An extra owner goes to the
        // world lane, so the drop below is not the last and the teardown happens there.
        if (m.at(i).pty) teardown.push_back(Cmd::run(fx::pty_release, m.at(i).pty.share()));
        for (const Session& p : m.at(i).panes)
            if (p.pty) teardown.push_back(Cmd::run(fx::pty_release, p.pty.share()));
        m.tabs.erase(i);   // the active tab stays in front
    }
    // a question about that tab has nothing left to ask (closing a shown
    // "close tab 3?" by any other way: exit, a dropped link, the mouse)
    if (m.dialog.ask && m.dialog.ask->sid == gone) m.dialog.ask.reset();
    if (m.tab_count() == 1 && !m.cfg.strip_always() && !m.cfg.motion) m.strip.t = 0.0f;
    fit(m);
    if (closing_settings) {   // done with them: what was changed is kept
        m.settings.open = m.tab().settings;
        if (!m.cfg.demo) teardown.push_back(Cmd::run(fx::save_config, m.cfg, m.env.config_path));
    }
    m.ssh.manager.open = m.tab().hosts;
    teardown.push_back(SetTitle{m.tab().title});
    return Cmd::batch(std::move(teardown));
}

App::Cmd App::update(Model& m, SelectTab st) {
    const std::size_t i = st.tab.get();
    if (i >= m.tab_count() || i == m.active()) return {};
    m.strip.switch_dir = i > m.active() ? 1 : -1;
    activate(m, i);
    m.strip.switch_t = m.cfg.motion ? 0.0f : 1.0f;
    return SetTitle{m.tab().title};
}

App::Cmd App::update(Model& m, UndoClose) {
    if (m.toast.card && m.toast.card->action == "bring here") return update(m, BringOpen{m.ssh.open_offer});   // the offer on screen says this key
    if (m.toast.card && m.toast.card->action == "take them back") return update(m, TakeBack{});
    // on the hosts page: the selected machine's tabs, as its button says
    if (m.tab().hosts && m.ssh.manager.ui.sel >= 0 && m.ssh.manager.ui.sel < static_cast<int>(m.ssh.book.hosts.size())) {
        const std::string& alias = m.ssh.book.hosts[static_cast<std::size_t>(m.ssh.manager.ui.sel)].alias;
        bool some = !open_there(m, alias).empty() || std::ranges::any_of(m.away, [&](const Model::AwayTab& a) { return a.place == alias; });
        m.each_session([&](const Session& se) { some = some || (se.place == alias && taken_elsewhere(m, se)); });
        if (some) return update(m, BringOpen{alias});
    }
    // whichever went last: a tab closed, or one put away
    if (!m.away.empty() && (m.closed.empty() || m.away.back().serial > m.closed.back().serial))
        return update(m, BringBack{m.away.back().serial});
    if (m.closed.empty()) {
        // nothing closed or put away: the tabs that are somewhere else, then --
        // this computer's on another one first, then the ones open at a place
        bool lent = !out_there(m).empty();
        m.each_session([&](const Session& se) { lent = lent || taken_elsewhere(m, se); });
        if (lent) return update(m, TakeBack{});
        for (const auto& [place, link] : m.ssh.places)
            if (!open_there(m, place).empty()) return update(m, BringOpen{place});
        m.toast.card = Toast{.title = "nothing to bring back", .body = "a closed tab can be had back for " + std::to_string(Model::kUndoMs / 1000) + " s",
                             .kind = Toast::Kind::info};
        ++m.toast.serial;
        return {};
    }
    Model::ClosedTab ct = std::move(m.closed.back());
    m.closed.pop_back();
    const std::size_t at = m.tabs.insert(ct.at, std::move(ct.tab));
    m.strip.switch_dir = at > m.active() ? 1 : -1;
    activate(m, at);
    m.strip.switch_t = m.cfg.motion ? 0.0f : 1.0f;
    m.ssh.manager.open = m.tab().hosts;
    if (m.toast.card && m.toast.card->action == "undo") m.toast.card.reset();   // done: the offer goes
    std::vector<Cmd> out;
    for (const SessionId sid : ct.ended) out.push_back(update(m, ClosePane{sid, Confirm::given, true}));   // its program left meanwhile
    fit(m);
    out.push_back(SetTitle{m.tab().title});
    return Cmd::batch(std::move(out));
}

App::Cmd App::update(Model& m, ClosedDue d) { return Cmd::batch(end_closed(m, d.serial)); }

std::vector<App::Cmd> detail::end_closed(Model& m, std::uint64_t serial) {
    std::vector<App::Cmd> out;
    std::erase_if(m.closed, [&](const Model::ClosedTab& ct) {
        if (serial != 0 && ct.serial != serial) return false;
        if (ct.tab.pty) out.push_back(App::Cmd::run(fx::pty_release, ct.tab.pty.share()));
        for (const Session& p : ct.tab.panes)
            if (p.pty) out.push_back(App::Cmd::run(fx::pty_release, p.pty.share()));
        return true;
    });
    return out;
}

std::string detail::cannot_put_away(const Session& se) {
    if (se.page()) return "it is a page, not a shell";
    if (!se.pty) return "its shell has not started yet";
    if (!se.kept || se.kept_tab == 0) return "only a kept tab keeps running without a window (tabs.keep)";
    return {};
}

/// Put away: the pane's pty goes (detached, not ended) and the pane with it,
/// as a close would take it -- but the program runs on in its keeper, and
/// the menu (and ctrl+shift+r) has it back, screen and all.
App::Cmd App::update(Model& m, PutAway p) {
    const auto t = m.tab_of(p.sid);
    Session* se = m.session(p.sid);
    if (!t || se == nullptr) return {};
    if (const std::string why = cannot_put_away(*se); !why.empty()) {
        m.toast.card = Toast{.title = "this tab can't be put away", .body = why, .kind = Toast::Kind::info};
        ++m.toast.serial;
        return {};
    }
    const std::string title = !se->name.empty() ? se->name : se->title;
    m.away.push_back(Model::AwayTab{.id = se->kept_tab, .address = se->kept_address, .title = title, .place = se->place,
                                    .serial = ++m.closed_serial});
    if (m.away.size() > kMaxAway) m.away.erase(m.away.begin());   // still running: a new window has them back
    const std::string where = se->place.empty() ? std::string{} : " on " + se->place;
    std::vector<Cmd> out;
    out.push_back(Cmd::run(fx::pty_let_go, std::exchange(se->pty, PtyRef{}).share()));
    // without its pty, closing it ends nothing: the pane (or tab) just goes
    if (m.at(*t).panes.empty() && m.tab_count() == 1) {
        // the window's only tab: a fresh shell here takes its place, the window stays
        (void)m.tabs.push_back(spawn_session(m, ""));
        activate(m, 1);
        out.push_back(update(m, CloseTab{TabIndex{0}, Confirm::given, true}));
    } else {
        out.push_back(update(m, ClosePane{p.sid, Confirm::given, true}));
    }
    m.toast.card = Toast{.title = "put away" + where + " \u00B7 " + (title.empty() ? "shell" : title),
                         .body = "it keeps running \u00B7 ctrl+shift+r or the menu brings it back",
                         .kind = Toast::Kind::info, .action = "bring back"};
    ++m.toast.serial;
    return Cmd::batch(std::move(out));
}

App::Cmd App::update(Model& m, BringBack b) {
    const auto it = std::ranges::find(m.away, b.serial, &Model::AwayTab::serial);
    if (it == m.away.end()) return {};
    msg::KeptTab t{.id = it->id, .title = it->title, .place = it->place, .address = it->address};
    m.away.erase(it);
    if (m.toast.card && m.toast.card->action == "bring back") m.toast.card.reset();   // taken up: the offer goes
    return Cmd::task(fx::away_check, std::move(t));
}

App::Cmd App::update(Model& m, AwayBack a) {
    if (a.silent) {   // it may well run on: the offer stays
        m.away.push_back(Model::AwayTab{.id = a.tab.id, .address = a.tab.address, .title = a.tab.title, .place = a.tab.place, .serial = ++m.closed_serial});
        m.toast.card = Toast{.title = "the keeper is not answering", .body = "the tab is still put away: try again in a moment",
                             .kind = Toast::Kind::warning, .action = "bring back"};
        ++m.toast.serial;
        return {};
    }
    if (!a.alive) {   // it ended while away (exit, the host rebooted), or another window took it
        m.toast.card = Toast{.title = (a.tab.title.empty() ? std::string{"the tab"} : a.tab.title) + " is not there any more",
                             .body = "it ended while put away, or another window has it", .kind = Toast::Kind::info};
        ++m.toast.serial;
        return {};
    }
    Session se = spawn_session(m, "");
    adopt_kept(m, se, a.tab, Launch{.spec = {.cols = m.metrics.fit_cols, .rows = m.metrics.fit_rows}, .keep = true, .keep_address = m.env.keep_address});
    const std::size_t at = m.tabs.insert(m.active() + 1, std::move(se));
    m.strip.switch_dir = 1;
    activate(m, at);
    m.strip.switch_t = m.cfg.motion ? 0.0f : 1.0f;
    m.ssh.manager.open = m.tab().hosts;
    fit(m);
    return SetTitle{m.tab().title};
}

Session* detail::closed_session(Model& m, SessionId sid) {
    for (Model::ClosedTab& ct : m.closed) {
        if (ct.tab.sid == sid) return &ct.tab;
        for (Session& p : ct.tab.panes)
            if (p.sid == sid) return &p;
    }
    return nullptr;
}

App::Cmd App::update(Model& m, StepTab st) {
    if (m.tab_count() < 2) return {};
    return update(m, SelectTab{TabIndex{wrap(m.active(), st.step, m.tab_count())}});
}

App::Cmd App::update(Model& m, MoveTab mv) {
    (void)m.tabs.move_active(mv.step);   // no-op at either end
    return {};
}

// ── reordering by drag, and tearing a tab off to dock it as a split ───────────────
//
// Along the strip a dragged tab reorders. Pulled off it (down into the
// window, or up from a strip at the bottom) it TEARS: the window shows the
// tab you were on before (the one it would join), and wherever the pointer
// is over one of its panes, a preview shows the half the dragged tab would
// take -- the pane's edge nearest the pointer. Drop: every pane of the
// dragged tab docks there (JoinTab). Back on the strip, or dropped on
// nothing: it is put back, in front, as it was.

namespace {

/// How far past the strip's edge a drag must go to tear the tab off: a
/// reorder that wanders a little stays a reorder.
constexpr float kTearPx = 18.0f;

bool off_strip(const Model& m, Vec2 p) {
    const float h = m.strip_h();
    return m.cfg.tab_bottom ? p.y < m.win.y - h - kTearPx : p.y > h + kTearPx;
}

/// The tab a torn tab is shown over: the one in front before the press, else
/// the one used last, else the nearest neighbour -- never itself or a page.
std::optional<std::size_t> tear_target(const Model& m, std::size_t dragged) {
    const auto usable = [&](SessionId s) -> std::optional<std::size_t> {
        const auto t = m.tab_of(s);
        if (!t || *t == dragged || m.at(*t).page()) return std::nullopt;
        return t;
    };
    if (const auto t = usable(m.strip.press_from)) return t;
    if (const auto t = usable(m.strip.prev)) return t;
    for (std::size_t d = 1; d < m.tab_count(); ++d) {
        if (dragged >= d && !m.at(dragged - d).page()) return dragged - d;
        if (dragged + d < m.tab_count() && !m.at(dragged + d).page()) return dragged + d;
    }
    return std::nullopt;
}

/// Tab i to the front, sliding in from its side.
void slide_to(Model& m, std::size_t i) {
    if (i == m.active()) return;
    m.strip.switch_dir = i > m.active() ? 1 : -1;
    activate(m, i);
    m.strip.switch_t = m.cfg.motion ? 0.0f : 1.0f;
}

}  // namespace

App::Cmd App::update(Model& m, TabPress p) {
    m.strip.press_from = m.tab().sid;   // what a tear shows: the tab you were on
    (void)update(m, SelectTab{p.tab});   // instantly, like a browser
    m.strip.drag_tab = static_cast<int>(m.active());
    m.strip.drag_dx = m.strip.drag_shift = 0.0f;
    m.strip.tear.reset();
    return {};
}

App::Cmd App::update(Model& m, TabDrag d) {
    if (m.strip.drag_tab < 0 || m.strip.tear) return {};   // torn: it docks, it does not reorder
    // by position: the pointer's travel since the press, less the slots the
    // tab has already moved (so the tab stays under the pointer)
    const float tab_w = std::clamp(m.area.x / static_cast<float>(m.tab_count()), 34.0f, std::max(34.0f, m.cfg.tab_width));
    m.strip.drag_dx = d.travel.x() - m.strip.drag_shift;
    // past half a tab: swap with the neighbour (the pill slides after it)
    while (m.strip.drag_dx > tab_w * 0.5f && m.active() + 1 < m.tab_count()) {
        (void)update(m, MoveTab{Step::forward});
        m.strip.drag_shift += tab_w;
        m.strip.drag_dx -= tab_w;
    }
    while (m.strip.drag_dx < -tab_w * 0.5f && m.active() > 0) {
        (void)update(m, MoveTab{Step::backward});
        m.strip.drag_shift -= tab_w;
        m.strip.drag_dx += tab_w;
    }
    m.strip.drag_tab = static_cast<int>(m.active());
    return {};
}

App::Cmd App::update(Model& m, TabDragAt a) {
    if (m.strip.drag_tab < 0) return {};
    m.strip.drag_at = a.at;
    const bool off = off_strip(m, a.at);
    if (!m.strip.tear) {
        if (!off || m.tab_count() < 2 || m.tab().page()) return {};
        const auto into = tear_target(m, m.active());
        if (!into) return {};
        const TabTear tear{.sid = m.tab().sid, .into_tab = m.at(*into).sid, .prev = m.strip.prev};
        slide_to(m, *into);
        m.strip.tear = tear;
        m.strip.dock_t = 0.0f;
    } else if (!off) {   // back on the strip: put back, and the drag reorders again
        const TabTear tear = *std::exchange(m.strip.tear, std::nullopt);
        if (const auto i = m.tab_of(tear.sid)) {
            slide_to(m, *i);
            m.strip.drag_tab = static_cast<int>(*i);
        }
        m.strip.prev = tear.prev;
        return {};
    }
    // torn: the pane under the pointer, and the side nearest it
    const std::optional<Dock> was = m.strip.tear->dock;
    m.strip.tear->dock = dock_at(m, a.at);
    const auto& dock = m.strip.tear->dock;
    if (dock && (!was || was->into != dock->into)) {
        // over a new pane: the preview starts as that whole pane and folds to its half
        for (const auto& b : pane_layout(m.tab(), Rect{0.0f, 0.0f, m.area.x, m.area.y}, m.dpi, true).panes)
            if (b.sid == dock->into) m.strip.dock_shown = b.r;
    }
    if (!m.cfg.motion) {
        if (const auto g = dock_goal(m)) m.strip.dock_shown = *g;
        m.strip.dock_t = dock ? 1.0f : 0.0f;
    }
    return {};
}

App::Cmd App::update(Model& m, TabRelease) {
    const std::optional<TabTear> tear = std::exchange(m.strip.tear, std::nullopt);
    m.strip.drag_tab = -1;
    m.strip.drag_dx = m.strip.drag_shift = 0.0f;
    m.strip.drag_at = Vec2{-1.0f, -1.0f};
    m.strip.dock_t = 0.0f;
    if (!tear) return {};
    if (tear->dock && tear->dock->room) return update(m, JoinTab{tear->sid, tear->dock->into, tear->dock->side});
    // dropped on nothing (or on a pane with no room to share): back in front, as it was
    if (const auto i = m.tab_of(tear->sid)) slide_to(m, *i);
    m.strip.prev = tear->prev;
    if (tear->dock) {
        m.toast.card = Toast{.title = "no room there", .body = "that pane is too small to share", .kind = Toast::Kind::info};
        ++m.toast.serial;
    }
    return SetTitle{m.tab().title};
}

}  // namespace hand
