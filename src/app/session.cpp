// hand::App — the shells (spawn, output, exit) and the clocks.

#include "detail.hpp"

#include <hand/core/text.hpp>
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

namespace {
/// One frame of an exponential ease of `v` toward `goal` (k: this frame's
/// share of what is left) on a grid of `px`, the size of one device pixel
/// in v's units. The grid draws whole device pixels, so a frame that moves
/// less than one draws nothing new: every frame moves at least a pixel, and
/// the last lands exactly on the goal.
void ease_on_grid(float& v, float goal, float k, float px) {
    if (v == goal) return;
    const float dir = goal > v ? 1.0f : -1.0f;
    float next = v + (goal - v) * k;
    if (std::fabs(next - v) < px) next = v + dir * px;
    if ((goal - next) * dir <= px * 0.5f) next = goal;
    v = next;
}
}  // namespace

float App::Model::strip_h() const noexcept {
    // the strip shows from the second tab on (or always, by setting), easing in
    return std::round(std::clamp(cfg.tab_height, Config::kTabHeightMin, Config::kTabHeightMax) * strip.t);
}

void App::fit(Model& m) {
    m.area = Vec2{std::max(m.win.x, 1.0f), std::max(m.win.y - m.strip_h(), 1.0f)};
    // the focused pane: its place in the area (the whole of it when the tab is not split)
    const Rect whole{0.0f, 0.0f, m.area.x, m.area.y};
    {
        const detail::PaneLayout l = detail::pane_layout(m.tab(), whole, m.dpi, false);
        m.pane = whole;
        for (const auto& b : l.panes) if (b.sid == m.tab().sid) m.pane = b.r;
    }
    m.size = Vec2{std::max(m.pane.size.x, 1.0f), std::max(m.pane.size.y, 1.0f)};
    // the cell terminal_view draws: the face's advance and the line height,
    // each a whole number of device pixels
    const mayag::dsl::TermCellMetrics cm = detail::cell_metrics(m, m.font_size);
    const float cw = cm.cell_w, ch = cm.cell_h;
    const float pad = std::max(m.cfg.padding, 0.0f);
    m.metrics.cell_w = cw;
    m.metrics.cell_h = ch;
    // Where the grid goes: detail::grid_place, the one rule every pane shares
    // (whole cells to the grid, the remainder split evenly, nothing reserved
    // twice). The minimap's resting strip is its own (the configured
    // minimap, not whether it shows: entering a full-screen program must not
    // resize it).
    const detail::GridSides sides = detail::grid_sides(m.cfg);
    const bool full = m.placed_full = detail::full_screen(m.tab());
    const detail::GridPlace gp = detail::grid_place(m.cfg, m.size, cw, ch, m.dpi, 0, 0, full);
    const int cols = gp.cols;
    const bool first = m.origin_goal < 0.0f;
    m.origin_goal = gp.x;
    // The text must move RIGIDLY with an edge being dragged. Centring it
    // every step did not: it crept half a pixel per pixel of travel, then
    // snapped back half a cell each time a column fitted or dropped out --
    // a sawtooth the eye reads as jerking.
    // So the shown origin is kept, clamped into the space, while the size
    // moves, and eases to the centred goal in Tick (frames_wanted_by:
    // "recentre") -- smooth both while dragging and after.
    const float left = full ? pad : sides.left, right = full ? pad : sides.right;
    m.origin_goal_y = gp.y;
    if (first || !m.cfg.motion || !m.sized_once) { m.metrics.origin_x = m.origin_goal; m.metrics.origin_y = gp.y; }
    else {
        m.metrics.origin_x = std::clamp(m.metrics.origin_x, left, std::max(left, m.size.x - right - static_cast<float>(cols) * cw));
        m.metrics.origin_y = std::clamp(m.metrics.origin_y, pad, std::max(pad, m.size.y - pad - static_cast<float>(gp.rows) * ch));
    }
    const int rows = gp.rows;
    m.metrics.fit_cols = cols;
    m.metrics.fit_rows = rows;
    // every pane of every tab, not just the visible one: a background shell sees the real size
    const int cell_px_w = static_cast<int>(std::lround(cw * m.dpi)), cell_px_h = static_cast<int>(std::lround(ch * m.dpi));
    m.each_session([&](Session& s) { if (s.term) s.term->set_cell_pixels(cell_px_w, cell_px_h); });   // pictures size in these
    const auto grid_of = [&](Vec2 room) {
        const detail::GridPlace g = detail::grid_place(m.cfg, room, cw, ch, m.dpi);
        return std::pair{g.cols, g.rows};
    };
    const auto size_to = [&](Session& se, int c, int r) {
        if (!se.term || (c == se.term->cols() && r == se.term->rows())) return;
        se.term->resize(c, r);   // the pty is told by the drain after this step
        se.grid_key = 0;
    };
    for (std::size_t i = 0; i < m.tab_count(); ++i) {
        Session& tab = m.at(i);
        if (tab.panes.empty()) {   // one pane: the whole area (the front tab's is the focused one's, computed above)
            if (i == m.active()) size_to(tab, cols, rows);
            else { const auto [c, r] = grid_of(whole.size); size_to(tab, c, r); }
            continue;
        }
        // a split tab: each pane its own room (zoomed: the focused one the whole tab)
        const detail::PaneLayout l = detail::pane_layout(tab, whole, m.dpi, false);
        const detail::PaneLayout all = detail::tree_layout(tab.layout, whole, m.dpi, false);   // the rooms a zoom hides
        const auto room_of = [&](SessionId id) {
            for (const auto& b : l.panes) if (b.sid == id) return b.r.size;
            for (const auto& b : all.panes) if (b.sid == id) return b.r.size;
            return whole.size;
        };
        if (i == m.active()) size_to(tab, cols, rows);
        else { const auto [c, r] = grid_of(room_of(tab.sid)); size_to(tab, c, r); }
        for (Session& p : tab.panes) { const auto [c, r] = grid_of(room_of(p.sid)); size_to(p, c, r); }
    }
}

void App::apply(Model& m, const Config& before) {
    Session& se = m.tab();
    const Config& c = m.cfg;
    if (c.font_size != before.font_size) m.font_size = c.font_size;
    if (c.ui_font_size != before.ui_font_size) m.ui_font_size = c.ui_font_size;
    if (const Palette p = palette_of(c); !(p == m.palette)) {   // another scheme, or a colour of this one edited
        m.palette = p;
        m.each_session([&](Session& s) { if (s.term) { s.input += s.term->set_palette(m.palette); s.grid_key = 0; } });
    }
    if (c.bold_is_bright != before.bold_is_bright)
        m.each_session([&](Session& s) { if (s.term) { s.term->set_bold_is_bright(c.bold_is_bright); s.grid_key = 0; } });
    if (c.scrollback != before.scrollback) m.each_session([&](Session& s) { if (s.term) s.term->set_scrollback(static_cast<int>(c.scrollback)); });
    if (!c.cursor_blink) m.cursor_on = true;
    fit(m);   // font family / size / line height / padding
    se.grid_key = 0;
}

void App::scroll_by(Model& m, float rows, bool now) {
    Session& se = m.tab();
    if (!se.term) return;
    const float top = static_cast<float>(se.term->history());
    se.scroll_goal = std::clamp(se.scroll_goal + rows, 0.0f, top);
    if (!m.cfg.smooth_scroll || now) {
        // Whole rows (smooth off) keep the fraction in the goal, so a
        // trackpad's small steps add up instead of each rounding to none.
        se.scroll_d = se.scroll_goal;
        const int whole = std::clamp(static_cast<int>(m.cfg.smooth_scroll ? std::floor(se.scroll_d) : std::round(se.scroll_d)), 0,
                                     se.term->history());
        if (whole != se.scroll_applied) { se.term->set_scroll_offset(whole); se.scroll_applied = whole; }
    }
    if (se.scroll_goal == 0.0f) se.new_below = 0;
}

void App::settle_scroll(Model& m) {
    Session& se = m.tab();
    if (!se.term) return;
    const int now = se.term->scroll_offset();
    if (now == se.scroll_applied) return;
    se.scroll_goal = static_cast<float>(now);           // fly there...
    if (!m.cfg.smooth_scroll || se.term->alt_screen()) {
        se.scroll_d = se.scroll_goal;
        se.scroll_applied = now;
        return;
    }
    se.scroll_d = std::clamp(se.scroll_d, 0.0f, static_cast<float>(se.term->history()));
    se.scroll_applied = static_cast<int>(std::floor(se.scroll_d));   // ...from where we are
    se.term->set_scroll_offset(se.scroll_applied);
    if (now == 0) se.new_below = 0;
}

namespace {
/// An empty terminal for session `sid`, as the settings have it.
auto new_term(const Model& m, SessionId sid, int cols, int rows) {
    auto t = std::make_shared<Term>(std::max(cols, 2), std::max(rows, 1), m.palette, static_cast<int>(m.cfg.scrollback), m.env.entropy ^ sid.get());
    t->set_bold_is_bright(m.cfg.bold_is_bright);
    t->set_cell_pixels(static_cast<int>(std::lround(m.metrics.cell_w * m.dpi)), static_cast<int>(std::lround(m.metrics.cell_h * m.dpi)));
    return t;
}
}  // namespace

App::Session App::spawn_session(Model& m, const std::string& cwd) {
    Session se;
    se.sid = m.session_ids.next();
    se.opened_at = m.time;
    se.term = new_term(m, se.sid, m.metrics.fit_cols, m.metrics.fit_rows);
    if (m.cfg.demo) return se;
    // `-e CMD`: a bare program runs as is; a command line (arguments, pipes)
    // goes through this OS's command runner (sh -c; cmd /c on Windows), the
    // way every terminal's -e behaves. Which runner is the OS seam's call,
    // made where the pty starts (fx::spawn): update only says "a command line".
    const bool cmdline = m.cfg.shell_args.empty() && !m.cfg.shell_cli.empty() &&
                         m.cfg.shell_cli.find_first_of(" \t|;&<>$'\"") != std::string::npos;
    Launch l{.spec = {.cols = m.metrics.fit_cols, .rows = m.metrics.fit_rows,
                      .shell = cmdline ? std::string{} : m.cfg.shell_cli.empty() ? m.cfg.shell : m.cfg.shell_cli,
                      .args = m.cfg.shell_cli.empty() ? std::vector<std::string>{} : m.cfg.shell_args,
                      .cwd = cwd},
             .integrate = m.cfg.shell_integration && !cmdline && m.cfg.shell_args.empty()};
    if (cmdline) l.command_line = m.cfg.shell_cli;
    l.keep = m.cfg.tabs_keep && m.env.keeper;
    l.keep_address = m.env.keep_address;
    if (!cwd.empty()) l.spec.env.emplace_back("PWD", cwd);
    se.launch = std::move(l);   // the drain after this step starts it (fx::spawn)
    return se;
}

App::Cmd App::init(Model& m, const Flags& f) {
    m.cfg = f.config;
    m.env = f.env;
    m.fonts = f.fonts;
    m.wall_ms = m.env.wall_epoch_ms;
    // font.family / font.ui: the lists (every installed family) came with the
    // config from main; the faces it names are in kTermRole / kUiRole
    if (std::string p = resolve_font_family(m.cfg); !p.empty()) {   // hand.vibe named a face this machine lacks
        m.toast.card = Toast{.title = "hand.vibe", .body = std::move(p), .kind = Toast::Kind::error};
        ++m.toast.serial;
    }
    m.palette = palette_of(m.cfg);
    m.font_size = m.cfg.font_size;
    m.ui_font_size = m.cfg.ui_font_size;
    m.strip.t = m.cfg.strip_always() ? 1.0f : 0.0f;
    fit(m);
    m.tab() = spawn_session(m, "");   // Tabs starts with one empty session: the shell goes in it
    std::vector<Cmd> cmds;
    // tabs.keep: the last window's tabs may still be running in the keeper.
    // The first shell waits for its answer (a few ms; none running: at once)
    // and the tabs come back in its place (KeptTabs).
    if (m.tab().launch && m.tab().launch->keep && m.cfg.shell_cli.empty()) {
        m.first_launch = std::exchange(m.tab().launch, std::nullopt);
        m.tab().starting = true;   // keys typed meanwhile wait for whichever shell comes
        // --tab ADDRESS#ID: the tabs this window was opened for
        if (m.env.keeper && !m.cfg.demo)
            for (const std::string& pick : m.cfg.tabs_pick)
                if (const auto hash = pick.rfind('#'); hash != std::string::npos)
                    if (const std::uint64_t id = std::strtoull(pick.c_str() + hash + 1, nullptr, 10); id != 0 && m.ssh.gather_keys.size() < 64)
                        m.ssh.gather_keys.push_back({.address = pick.substr(0, hash), .tab = id});
        if (!m.ssh.gather_keys.empty()) {
            // they open once their keepers have listed them (KeptNews: gather_tabs). Not in time: a shell here, and a word why
            (void)m.tab().term->feed(std::string{"\x1b[2m\u21C4 opening "} + (m.ssh.gather_keys.size() == 1 ? "the tab" : "the tabs") + "\u2026\x1b[0m\r\n");
            cmds.push_back(Cmd::after(std::chrono::seconds(4), Msg{KeptTabs{}}));
        } else if (m.cfg.tabs_of.empty() || !m.env.keeper || m.cfg.demo) {
            cmds.push_back(Cmd::task(fx::kept_tabs, m.env.keep_address, std::string{}));
        } else {
            // a window for that machine's tabs: they open once its keeper has listed them
            // (KeptNews, PlaceNews: gather_tabs). None in time: a shell here, and a word why
            m.ssh.gather = m.cfg.tabs_of;
            (void)m.tab().term->feed("\x1b[2m\u21C4 opening " + m.ssh.gather + "'s tabs\u2026\x1b[0m\r\n");
            cmds.push_back(Cmd::after(std::chrono::seconds(6), Msg{KeptTabs{}}));
        }
    }
    cmds.push_back(SetTitle{"hand"});
    // the host book: prod marks and typed `ssh` on tabs need it before the hosts page ever opens
    m.ssh.sources = host_sources(m);
    if (!m.cfg.demo) cmds.push_back(Cmd::run(fx::load_hosts, m.ssh.sources, false));
    // font.features: the terminal face's OpenType features (ss01, cv05=2, -calt)
    if (!m.cfg.font_features.empty()) cmds.push_back(mayag::SetFontFeatures{family_of(m.cfg), m.cfg.font_features});
    if (m.cfg.font_look != 0) cmds.push_back(mayag::SetTextLook{m.cfg.font_look == 1});   // font.look
    if (m.cfg.lcd_mode() != 0) cmds.push_back(mayag::SetTextLcd{static_cast<std::uint8_t>(m.cfg.lcd_mode())});   // font.antialias
    cmds.push_back(drain(m));   // the first shell starts with the first step
    return Cmd::batch(std::move(cmds));
}

/// The echo of a keystroke: the cursor stepped a cell or two along its row,
/// just after you typed. It is THERE at once -- no glide, no tail. A glide
/// between keys keeps a frame drawing every refresh, and a compositor busy
/// with that frame shows the echo a whole refresh later (measured on
/// Hyprland: typing p50 15 ms gliding, 3.3 ms not). Bigger jumps -- an
/// editor's motions, a new prompt -- still travel.
void detail::settle_typed_cursor(const Model& m, Session& se) {
    if (m.cfg.cursor_anim == CursorAnim::none || !se.cur_known || m.time - se.fx.typed_at > 0.35) return;
    const auto cur = cursor_of(m, se);
    const float tx = static_cast<float>(cur.col), ty = static_cast<float>(cur.row);
    if (ty != se.cur_y || std::fabs(tx - se.cur_x) > 2.5f) return;
    se.cur_x = tx;
    se.cur_y = ty;
    se.fx.vx = se.fx.vy = 0.0f;
}

App::Cmd detail::ahead_due(const Model& m, Session& se) {
    const int ms = se.ahead.again(m.wall_ms);
    return ms == 0 ? App::Cmd{} : App::Cmd::after(std::chrono::milliseconds(ms), App::Msg{App::AheadDue{se.sid}});
}

namespace {
/// The box the cursor is drawn in, in cells: a block fills its cell, a beam
/// is a 2 px sliver at its left, an underline one along its foot (as
/// terminal_view draws them), so the trail ends exactly in the cursor.
motion::TrailBox cursor_box(const Model& m, const Session& se) {
    const auto cur = cursor_of(m, se);
    const float l = static_cast<float>(cur.col), t = static_cast<float>(cur.row);
    const float cw = std::max(m.metrics.cell_w, 1.0f), ch = std::max(m.metrics.cell_h, 1.0f);
    const auto shape = se.grid ? se.grid->cursor_shape
                     : m.cfg.cursor == CursorShape::beam ? TermCursorShape::beam
                     : m.cfg.cursor == CursorShape::underline ? TermCursorShape::underscore : TermCursorShape::block;
    if (shape == TermCursorShape::beam) return {l, t + 1.0f / ch, l + 2.0f / cw, t + 1.0f - 1.0f / ch};
    if (shape == TermCursorShape::underscore) return {l, t + 1.0f - 3.0f / ch, l + 1.0f, t + 1.0f - 0.5f / ch};
    return {l, t, l + 1.0f, t + 1.0f};
}

/// The cursor's trail, frame by frame: a comet from where it was (see
/// mayag's Trail). It plays on a jump of 2+ cells -- an editor's motions, a
/// mouse click, a TUI moving focus -- and snaps where kitty snaps it
/// (cursor_trail_only_at_prompt and its other rules): output of a command
/// that is running, the jump to the next prompt when one finishes, a resize
/// or reflow, a scrolled-back view, a hidden cursor. Typing moves a cell at
/// a time, so it never trails (and never costs the echo a frame). A cursor
/// that glides or springs itself keeps the comet's head on it.
void step_trail(Model& m, Session& se, float mdt) {
    const motion::TrailBox to = cursor_box(m, se);
    const auto cur = cursor_of(m, se);
    const float len = m.cfg.cursor_trail;
    bool animate = m.cfg.motion && m.cfg.cursor_anim != CursorAnim::none && len > 0.0f && cur.visible && m.focused &&
                   se.term->scroll_offset() == 0 && !modal_open(m);
    if (animate && !se.term->alt_screen()) {   // the shell's own screen: only moves at its prompt trail
        const auto& cmds = se.term->commands();
        if (cmds.empty()) {   // no shell integration to tell a prompt from output: only a move you made trails
            if (m.time - se.fx.typed_at > 0.5) animate = false;
        } else {
            const auto& last = cmds.back();
            if (last.ran && !last.finished) animate = false;   // a command's output
            // the newest block and whether it finished: a new prompt (the shell's first, at startup,
            // too) or a command ending changes it, and the first move after either is the shell
            // drawing its prompt, not a move you made
            const std::uint64_t at = last.id << 1 | (last.finished ? 1u : 0u);
            if (to != se.trail.to && at != se.trail_cmd) {
                se.trail_cmd = at;
                animate = false;
            }
        }
    }
    const std::uint64_t shape = static_cast<std::uint64_t>(se.term->cols()) << 32 | static_cast<std::uint32_t>(se.term->rows());
    if (shape != se.trail_shape) {   // a resize reflows the screen: its cursor jump is no move
        se.trail_shape = shape;
        animate = false;
    }
    motion::trail_aim(se.trail, to, animate);
    // the tail closes all but 1/1024 in 0.12 s per unit of motion.trail (2.1: ~250 ms, half of it
    // gone in 25 ms -- smear-cursor's pace; kitty's slow corners take 0.4 s)
    const bool own = m.cfg.cursor_anim == CursorAnim::glide || m.cfg.cursor_anim == CursorAnim::spring;
    motion::trail_step(se.trail, mdt, m.metrics.cell_w, m.metrics.cell_h, 0.12f * len, cur.visible,
                       own ? se.cur_x - static_cast<float>(cur.col) : 0.0f, own ? se.cur_y - static_cast<float>(cur.row) : 0.0f);
}

/// A synchronized frame the last feed opened: its timeout, as kitty and
/// foot keep one (a frame that never closes is drawn anyway). 200 ms: well
/// past any real frame, short enough that a stuck one is barely noticed.
App::Cmd frame_due(const Session& se, std::uint64_t opened_before) {
    if (!se.term->frame_open() || se.term->frames_opened() == opened_before) return {};
    return App::Cmd::after(std::chrono::milliseconds(200), App::Msg{App::FrameDue{se.sid, se.term->frames_opened()}});
}

/// Output for a tab that is not in front: fed and marked unread, and a long
/// command finishing there is announced, naming the tab.
/// The program's own notifications (OSC 9 / 777 / 99) and progress (OSC
/// 9;4). A notification goes to the desktop when you are not looking at its
/// tab (another tab in front, or hand not focused) and shows as a card in the
/// window either way; o=unfocused / o=invisible ones only when you are not
/// looking. A flood reaches the desktop at most once a second per tab (the
/// card always shows the latest).
App::Cmd take_notes(Model& m, std::size_t i, Session& se, const Effects& fx) {
    if (fx.progress) se.progress = *fx.progress;
    if (fx.notes.empty()) return {};
    std::vector<App::Cmd> cmds;
    const bool looking = m.focused && i == m.active();
    const std::string where = i == m.active() ? std::string{} : "tab " + std::to_string(i + 1) + " \u00B7 ";
    for (const auto& n : fx.notes) {
        if (n.close) continue;   // (closing one on the desktop needs the daemon's id: not kept)
        if (n.when != Note::When::always && looking) continue;
        if (!looking && !m.cfg.demo && m.time - se.note_at >= 1.0) {
            se.note_at = m.time;
            cmds.push_back(App::Cmd::run(fx::notify, fx::DesktopNote{
                .title = n.title, .body = n.body,
                .tag = n.id.empty() ? std::string{} : std::to_string(se.sid.get()) + "-" + n.id,
                .urgency = n.urgency, .expire_ms = n.expire_ms}));
        }
        m.toast.card = Toast{.title = where + n.title, .body = n.body,
                             .kind = n.urgency >= 2 ? Toast::Kind::warning : Toast::Kind::info};
        ++m.toast.serial;
    }
    return App::Cmd::batch(std::move(cmds));
}

/// `se` is in tab `i`: that tab's focused pane, or another of its panes
/// (shown beside the focused one when `i` is in front: not unread).
/// A full scrollback drops its oldest line for each new one, and absolute rows
/// count from the oldest: the ones kept here move with their text (toe moves
/// the selection, the search and the commands itself).
void follow_history(Session& se) {
    const std::uint64_t now = se.term->trimmed_rows();
    const std::int64_t gone = now > se.rows_trimmed ? static_cast<std::int64_t>(now - se.rows_trimmed) : 0;
    se.rows_trimmed = now;
    if (gone == 0) return;
    const auto up = [gone](std::int64_t& row) { row = std::max<std::int64_t>(row - gone, 0); };
    up(se.sel_anchor_row);
    if (se.copy) { up(se.copy->row); up(se.copy->anchor_row); }
}

App::Cmd feed_background(Model& m, std::size_t i, Session& se, const std::string& bytes) {
    Effects fx = se.term->feed(bytes, m.wall_ms);
    se.ahead.heard(*se.term, m.wall_ms, trip_of(m, se));
    follow_history(se);
    se.input += fx.reply;   // query answers go back to the program
    App::Cmd clip = fx.clip_asks.empty() && fx.clip_puts.empty() ? App::Cmd{} : clipboard_effects(m, se, fx, false);
    if (fx.title_set) se.title = fx.title.empty() ? "hand" : fx.title;
    App::Cmd named = fx.title_set && se.kept && se.pty ? App::Cmd::run(fx::pty_name, se.pty.share(), fx.title) : App::Cmd{};
    if (fx.bell) se.bell = true;
    if (i != m.active()) se.unread = true;
    se.bytes += bytes.size();
    se.grid_key = 0;
    App::Cmd notes = take_notes(m, i, se, fx);
    // a long command finished in a background tab: say so, naming the tab
    for (const auto& c : se.term->finished_since(se.notified)) {
        se.notified = c.id;
        se.progress = {};   // a progress its program left behind ends with the command
        if (m.cfg.notify_after <= 0.0f || static_cast<double>(c.duration_ms) / 1000.0 < m.cfg.notify_after) continue;
        m.toast.card = Toast{.title = (c.exit_code == 0 ? "\u2713 tab " : "\u2717 tab ") + std::to_string(i + 1) + " " +
                                 (c.exit_code == 0 ? "done" : "failed (" + std::to_string(c.exit_code) + ")"),
                        .body = se.term->command_text(c),
                        .kind = c.exit_code == 0 ? Toast::Kind::success : Toast::Kind::error};
        ++m.toast.serial;
    }
    return App::Cmd::batch(std::move(notes), std::move(clip), std::move(named));
}
}  // namespace

App::Cmd App::update(Model& m, Output o) {
    // fed (whatever happens below): the reader may send the next chunk
    struct GiveBack {
        std::optional<mayag::CoOwned<OutputCredit>>& c;
        ~GiveBack() { if (c) (*c)->give_back(); }
    } give_back{o.credit};
    if (o.sid != kNoSession && o.sid != m.tab().sid) {   // a background tab (or a shell already gone)
        Cmd due, notes;
        if (const auto i = m.tab_of(o.sid)) {
            Session& bg = *m.session(o.sid);
            bg.map_held = false;   // nobody sees its minimap: in front again, it is drawn as it then is
            if (bg.link.launched && !o.bytes.empty()) bg.link.answered = true;   // the server spoke: connected
            const std::uint64_t opened = bg.term->frames_opened();
            notes = feed_background(m, *i, bg, o.bytes);
            due = Cmd::batch(frame_due(bg, opened), ahead_due(m, bg));
        } else if (Session* held = closed_session(m, o.sid)) {   // closed a moment ago: its screen keeps up, for an undo
            const Effects fx = held->term->feed(o.bytes, m.wall_ms);
            if (fx.title_set) held->title = fx.title.empty() ? "hand" : fx.title;
            if (!fx.reply.empty() && held->pty) notes = Cmd::run(fx::pty_write, held->pty.share(), fx.reply, held->sid);   // its program asked: it may be waiting
            held->bytes += o.bytes.size();
            held->grid_key = 0;
        }
        return Cmd::batch(std::move(due), std::move(notes), probe_soon(m));
    }
    const bool first_word = m.tab().link.launched && !m.tab().link.answered && !o.bytes.empty();
    if (first_word) m.tab().link.answered = true;   // the server spoke (a banner, a password prompt, a shell): connected
    m.tab().bytes += o.bytes.size();
    const bool blink_woke = m.cfg.cursor_blink && !modal_open(m) && blink_resting(m);
    m.blinks_idle = 0;   // output wakes a resting cursor blink
    const int off0 = m.tab().term->scroll_offset(), hist0 = m.tab().term->history();
    const std::uint64_t opened0 = m.tab().term->frames_opened();
    Effects fx = m.tab().term->feed(o.bytes, m.wall_ms);
    follow_history(m.tab());
    m.tab().ahead.heard(*m.tab().term, m.wall_ms, trip_of(m, m.tab()));
    settle_typed_cursor(m, m.tab());
    {   // toe keeps a scrolled-back view still by bumping its offset: follow it
        const int off1 = m.tab().term->scroll_offset();
        if (off0 > 0 && off1 != off0) {
            const float d = static_cast<float>(off1 - off0);
            m.tab().scroll_d += d; m.tab().scroll_goal += d;
            m.tab().scroll_applied = off1;
        } else if (off1 == 0 && off0 == 0) {
            const int grew = std::max(m.tab().term->history() - hist0, 0);
            // text selected at the live screen (selection.follow_output off):
            // the view holds on it while output arrives, as when scrolled back,
            // instead of carrying what you are selecting up and away. Not under a
            // program that has the mouse (zero, a TUI): its live rows are its UI.
            const bool hold = !m.cfg.sel_follow && grew > 0 && m.tab().term->has_selection() && !m.tab().term->mouse_reporting();
            if ((m.tab().scroll_goal > 0.0f || hold) && !m.tab().term->alt_screen()) {
                // A glide up that has not reached its first whole row yet: toe is
                // still following the bottom, so anchor to the CONTENT the user is
                // moving toward -- otherwise streaming output resets every frame and
                // a trackpad can never leave the live view.
                const float top = static_cast<float>(m.tab().term->history());
                m.tab().scroll_d = std::min(m.tab().scroll_d + static_cast<float>(grew), top);
                m.tab().scroll_goal = std::min(m.tab().scroll_goal + static_cast<float>(grew), top);
                m.tab().scroll_applied = static_cast<int>(std::floor(m.tab().scroll_d));
                m.tab().term->set_scroll_offset(m.tab().scroll_applied);
                m.tab().new_below += grew;
            } else {
                m.tab().scroll_d = m.tab().scroll_goal = 0.0f;
                m.tab().scroll_applied = 0;
                // Enter at a prompt: the screen glides up a line instead of jumping.
                // Only a lone line from rest -- a stream of output snaps, so it never lags.
                // (From rest: no line came just before it -- a key's echo is none. A
                // glide still running said as much, but the line after a snapped one
                // found none running and glided: a build log at a line a frame slid
                // and snapped by turns, and every other frame drew the whole screen
                // anew for it.)
                // Only when the WHOLE screen scrolls: under a region (zero's or
                // tmux's bar below it, a TUI's status line) the rows outside it
                // stay put, and a glide would slide them up and snap them back.
                const bool from_rest = !m.env.real_time || m.tab().grew_ms < 0 || m.wall_ms - m.tab().grew_ms >= 120;
                if (grew > 0) m.tab().grew_ms = m.wall_ms;
                if (m.cfg.motion && m.cfg.smooth_scroll && grew == 1 && from_rest && m.tab().out_shift < 0.05f && !m.tab().term->alt_screen() &&
                    m.tab().term->scrolls_whole_screen())
                    m.tab().out_shift = 1.0f;
                else if (grew > 0)
                    m.tab().out_shift = 0.0f;
            }
        }
        if (off1 > 0) m.tab().new_below += std::max(m.tab().term->history() - hist0, 0);
        // a glide still in flight when a region appears (zero starting, a TUI
        // pinning its status line): it would slide rows that now stay put
        if (m.tab().out_shift > 0.0f && !m.tab().term->scrolls_whole_screen()) m.tab().out_shift = 0.0f;
    }
    m.tab().input += fx.reply;   // query answers go back to the program
    if (fx.bell && (m.cfg.visual_bell || m.cfg.bell_shake)) m.tab().bell_at = m.time;
    // Output keeps the blink's phase, as in kitty (a streaming program would
    // otherwise pin it lit); it only wakes a blink that came to rest.
    if (blink_woke) wake_blink(m);
    if (m.cursor_on && m.cfg.blink_style != BlinkStyle::fade) m.tab().cur_a = 1.0f;
    m.tab().active_at = m.time;
    m.tab().out_ms = m.wall_ms;
    pace_minimap(m, m.tab());
    std::vector<Cmd> cmds;
    if (first_word && m.cfg.ssh_multiplex) cmds.push_back(update(m, TabLinkProbe{}));   // connected: its round trip, on the tab, now
    if (fx.title_set) {
        m.tab().title = fx.title.empty() ? "hand" : fx.title;
        cmds.push_back(SetTitle{m.tab().title});
        // the keeper lists it by that name: for the tabs page of every other window
        if (m.tab().kept && m.tab().pty) cmds.push_back(Cmd::run(fx::pty_name, m.tab().pty.share(), fx.title));
    }
    if (fx.bell) m.tab().bell = false;   // seen: it is the tab you are looking at
    if (fx.clipboard_set) cmds.push_back(WriteClipboard{fx.clipboard});
    if (!fx.clip_asks.empty() || !fx.clip_puts.empty()) cmds.push_back(clipboard_effects(m, m.tab(), fx, true));
    cmds.push_back(take_notes(m, m.active(), m.tab(), fx));   // the program's own notifications and progress
    // shell integration: a long command finished while you were away -> tell you
    for (const auto& c : m.tab().term->finished_since(m.tab().notified)) {
        m.tab().notified = c.id;
        m.tab().progress = {};   // a progress its program left behind ends with the command
        const double secs = static_cast<double>(c.duration_ms) / 1000.0;
        if (m.cfg.notify_after <= 0.0f || secs < m.cfg.notify_after) continue;
        const std::string cmd = cut_text(m.tab().term->command_text(c), 80);
        char took[32];
        std::snprintf(took, sizeof took, secs < 60 ? "%.1fs" : "%.0fm%02.0fs", secs < 60 ? secs : std::floor(secs / 60.0),
                      std::fmod(secs, 60.0));
        const std::string title = c.exit_code == 0 ? "\u2713 done in " + std::string{took}
                                                   : "\u2717 failed (" + std::to_string(c.exit_code) + ") after " + took;
        if (!m.focused && !m.cfg.demo)
            cmds.push_back(Cmd::run(fx::notify, fx::DesktopNote{.title = title, .body = cmd.empty() ? "command finished" : cmd,
                                                                  .urgency = c.exit_code == 0 ? 1 : 2}));
        m.toast.card = Toast{.title = title, .body = cmd, .kind = c.exit_code == 0 ? Toast::Kind::success : Toast::Kind::error};
        ++m.toast.serial;
    }
    cmds.push_back(frame_due(m.tab(), opened0));     // a synchronized frame just opened: its timeout
    cmds.push_back(ahead_due(m, m.tab()));           // what was typed and is not echoed yet: when that is late
    cmds.push_back(probe_soon(m));                   // what runs there may have changed
    // A flood is ahead of us (the reader had more behind this slice): the
    // host spaces frames so folding it gets the time (mayag SetBacklog). On
    // while it lasts -- the host lets it lapse on its own, so a closed tab or
    // a switch never leaves it on -- and off the moment we catch up.
    if (o.more || m.backlog) {
        m.backlog = o.more;
        cmds.push_back(mayag::SetBacklog{o.more});
    }
    return Cmd::batch(std::move(cmds));
}

/// A synchronized frame (DEC 2026) still open when its timeout fires is let
/// show: a program that died mid-frame, or never closes, can't freeze the tab.
App::Cmd App::update(Model& m, FrameDue d) {
    if (Session* s = m.session(d.sid)) {
        Term& t = *s->term;
        if (t.frame_open() && t.frames_opened() == d.serial) t.let_frame_show();
    }
    return {};
}

App::Cmd App::update(Model& m, AheadDue d) {
    Session* s = m.session(d.sid);   // (drawn anew by this message alone)
    return s == nullptr ? Cmd{} : ahead_due(m, *s);
}

App::Cmd App::update(Model& m, PtyWaits w) {
    Session* se = m.session(w.sid);
    if (se == nullptr) se = closed_session(m, w.sid);
    if (se == nullptr) return {};
    if (w.due) {
        se->flush_due = false;
        return se->pty ? Cmd::run(fx::pty_flush, se->pty.share(), w.sid) : Cmd{};
    }
    if (std::exchange(se->flush_due, true)) return {};
    return Cmd::after(std::chrono::milliseconds(20), Msg{PtyWaits{w.sid, true}});
}

App::Cmd App::update(Model& m, Exited e) {
    // let go of for a window elsewhere: its reader stopping is no exit (TabGone says one)
    if (const Session* lent = m.session(e.sid); e.sid != kNoSession && lent != nullptr && lent->lent) return {};
    // ssh's own failure (255: refused, timed out, the link died) on a tab hand
    // connected: keep it and its scrollback, reconnect on a schedule. A
    // logout (the remote shell's status) closes it like any shell.
    if (Session* se = e.sid == kNoSession ? &m.tab() : m.session(e.sid);
        se && se->link.launched && se->remote && e.code == 255 && m.cfg.ssh_reconnect) {
        // a link that was up a while dropped: the schedule starts over; one that
        // died within seconds of a try: that try failed, back off
        const double now = link_clock(m);
        const bool was_up = now - se->link.connected_at > 10.0;
        se->link.attempts = was_up ? 0 : se->link.attempts + 1;
        se->link.retry_at = now + Remote::backoff(se->link.attempts);
        if (was_up || se->link.dropped_at < 0.0) se->link.dropped_at = now;   // "how long" counts from the first drop, across failed tries
        se->link.dropped = true;
        se->pty.reset();
        se->kept = false;
        se->grid_key = 0;
        if (const auto i = m.tab_of(se->sid); i && *i != m.active() && was_up) {
            se->unread = true;
            m.toast.card = Toast{.title = "\u21C4 " + se->remote->alias + " disconnected",
                                 .body = "tab " + std::to_string(*i + 1) + " \u00B7 reconnecting by itself", .kind = Toast::Kind::warning};
            ++m.toast.serial;
        }
        return {};
    }
    // whose program ended (kNoSession: the front tab's, from a scripted run)
    if (e.sid == kNoSession) return update(m, CloseTab{TabIndex{m.active()}, Confirm::given, true});
    // the shell left: nothing to ask. A pane of a split tab closes alone.
    if (m.tab_of(e.sid)) return update(m, ClosePane{e.sid, Confirm::given, true});
    // a tab closed a moment ago, held for an undo, ended by itself: nothing to
    // bring back -- of a split one, the panes whose programs still run
    Session* held = closed_session(m, e.sid);
    if (held == nullptr) return {};
    Cmd teardown;
    if (held->pty) teardown = Cmd::run(fx::pty_release, std::exchange(held->pty, PtyRef{}).share());
    for (Model::ClosedTab& ct : m.closed) {
        if (ct.tab.sid != e.sid && std::ranges::none_of(ct.tab.panes, [&](const Session& p) { return p.sid == e.sid; })) continue;
        ct.ended.push_back(e.sid);
        if (ct.ended.size() > ct.tab.panes.size()) (void)end_closed(m, ct.serial);   // every one: no pty left to end
        break;
    }
    return teardown;
}

// ── the seam ──────────────────────────────────────────────────────────────────

App::Cmd App::update(Model& m, Msg msg, Time now) {
    // the step's time: jaal read the clock once, every handler agrees on it
    if (m.began == Time{}) m.began = now;
    m.now = now;
    m.wall_ms = m.env.wall_epoch_ms + std::chrono::duration_cast<std::chrono::milliseconds>(now - m.began).count();
    const auto front = m.tab().sid;
    const auto toast_before = m.toast.serial;
    auto cmd = step(m, std::move(msg));
    if (m.tab().sid != front) { m.blinks_idle = 0; m.blink_reset = true; }   // another tab in front: its cursor blinks again
    // a full-screen program came or went (or a tab with one): the grid takes
    // its place with the new screen, in the same frame -- never a slide
    if (m.tab().term && detail::full_screen(m.tab()) != m.placed_full) {
        m.origin_goal = -1.0f;
        fit(m);
    }
    // The blink timer, armed afresh whenever its phase restarts (a key, a
    // click, focus, output over an unlit cursor): the cursor then stays lit a
    // whole interval, as in kitty, instead of the next tick of a free-running
    // timer hiding it the moment after you typed.
    const bool blinking = m.focused && m.cfg.cursor_blink && !blink_resting(m);
    if (blinking && (!m.blink_armed || m.blink_reset)) {
        m.blink_armed = true;
        cmd = Cmd::batch(std::move(cmd), Cmd::after(std::chrono::milliseconds(static_cast<int>(m.cfg.blink_ms)), Msg{Blink{++m.blink_serial}}));
    } else if (!blinking && m.blink_armed) {
        m.blink_armed = false;
        ++m.blink_serial;   // the one in flight is spent
    }
    m.blink_reset = false;
    // SGR 5/6 text blinks while the screen shows some: a timer of its own,
    // armed only then, so a screen without it never wakes for it.
    const bool text_blinks = m.tab().term && m.tab().term->blinks();
    if (text_blinks && !m.text_blink_armed) {
        m.text_blink_armed = true;
        cmd = Cmd::batch(std::move(cmd), Cmd::after(std::chrono::milliseconds(static_cast<int>(std::max(m.cfg.blink_ms, 250.0f))),
                                                    Msg{TextBlink{++m.text_blink_serial}}));
    } else if (!text_blinks && m.text_blink_armed) {
        m.text_blink_armed = false;
        m.text_blink_on = true;
        ++m.text_blink_serial;
    }
    // Inline pictures: to the GPU as they change; an animated one wakes the
    // app when its next frame is due, and only then.
    cmd = Cmd::batch(std::move(cmd), sync_pictures(m));
    if (!m.pic_frame_armed) {
        std::uint64_t due = 0;
        m.each_session([&](const Session& x) {
            if (!x.term) return;
            if (const std::uint64_t d = x.term->next_picture_frame(); d != 0 && (due == 0 || d < due)) due = d;
        });
        if (due != 0) {
            m.pic_frame_armed = true;
            const auto now_ms = static_cast<std::uint64_t>(std::max<std::int64_t>(m.wall_ms, 0));
            const auto wait = std::clamp<std::int64_t>(static_cast<std::int64_t>(due) - static_cast<std::int64_t>(now_ms), 8, 1000);
            cmd = Cmd::batch(std::move(cmd), Cmd::after(std::chrono::milliseconds(wait), Msg{PictureFrame{++m.pic_frame_serial}}));
        }
    }
    // A new toast (any handler bumped the serial) leaves on a timer of its own:
    // one message in 3 s, instead of a frame subscription running until then.
    if (m.toast.serial != toast_before && m.toast.card)
        cmd = Cmd::batch(std::move(cmd), Cmd::after(std::chrono::milliseconds(m.toast.card->action.empty() ? ToastModel::kShowMs : Model::kUndoMs),
                                                    Msg{ToastExpired{m.toast.serial}}));
    return cmd;
}

App::Cmd App::step(Model& m, Msg msg) {
    Cmd c = std::visit([&](auto&& domain) -> Cmd {
        if constexpr (requires { update(m, std::move(domain)); }) {
            return update(m, std::move(domain));   // Edit: a leaf at the root
        } else {
            return std::visit([&](auto&& leaf) -> Cmd { return update(m, std::move(leaf)); }, std::move(domain));
        }
    }, static_cast<msg::AnyBase&&>(msg));
    return Cmd::batch(std::move(c), drain(m));
}

App::Cmd App::drain(Model& m) {
    std::vector<Cmd> cmds;
    // The same program, from the same place: a spare started for one serves the other.
    const auto same_program = [](const Launch& a, const Launch& b) {
        return a.spec.shell == b.spec.shell && a.spec.args == b.spec.args && a.spec.env == b.spec.env &&
               a.spec.cwd == b.spec.cwd && a.integrate == b.integrate && a.command_line == b.command_line &&
               a.keep == b.keep;
    };
    m.each_session([&](Session& se) {
        if (auto l = std::exchange(se.launch, std::nullopt)) {
            // a new program for this session: whatever it had is gone with its sid
            if (se.pty) cmds.push_back(Cmd::run(fx::pty_release, std::exchange(se.pty, PtyRef{}).share()));
            se.starting = true;
            if (se.term) { l->spec.cols = se.term->cols(); l->spec.rows = se.term->rows(); }   // the size fit() gave its pane
            se.pty_cols = l->spec.cols;
            se.pty_rows = l->spec.rows;
            // the plain interactive shell (no -e command) takes the spare when one waits
            SpareShell& sp = m.spare;
            const bool plain = m.env.spare_shell && l->command_line.empty() && l->integrate && l->adopt == 0;
            const bool matches = sp.launch && same_program(*sp.launch, *l);
            if (plain && matches && sp.pty) {
                se.pty = std::exchange(sp.pty, PtyRef{});
                se.starting = false;
                se.kept_base = se.kept_saved = se.bytes;
                se.kept = sp.kept;
                se.kept_tab = sp.kept_tab;
                se.kept_address = sp.kept_address;
                se.kept_origin = 0;
                if (se.term) se.term->set_prompt_protect(!sp.reflow_aware);
                sp.launch.reset();
                if (se.kept) cmds.push_back(Cmd::run(fx::pty_claim, se.pty.share()));   // a tab now: it outlives this window
                // it started at the size of the pane before
                cmds.push_back(Cmd::run(fx::pty_resize, se.pty.share(), se.pty_cols, se.pty_rows,
                                        static_cast<int>(static_cast<float>(se.pty_cols) * m.metrics.cell_w),
                                        static_cast<int>(static_cast<float>(se.pty_rows) * m.metrics.cell_h), se.sid));
                cmds.push_back(probe_soon(m));
            } else {
                cmds.push_back(Cmd::task(fx::spawn, se.sid, *l));
            }
            // ...and a replacement starts at once, aimed at this launch (a
            // spare aimed elsewhere is stale: the next one from here is instant)
            if (plain && !sp.warming && !(sp.pty && matches)) {
                if (sp.pty) cmds.push_back(Cmd::run(fx::pty_release, std::exchange(sp.pty, PtyRef{}).share()));
                sp.launch = *l;
                sp.warming = true;
                cmds.push_back(Cmd::task(fx::warm, std::move(*l)));
            }
        }
        if (!se.pty) {   // nobody to tell yet: keys typed while it starts wait for it; with no program, they go nowhere
            if (!se.starting) se.input.clear();
            return;
        }
        if (se.term && (se.term->cols() != se.pty_cols || se.term->rows() != se.pty_rows)) {
            // the pty hears a size once it has held Env::resize_settle_ms (a
            // drag's sizes are the grid's alone; the pty repaints once, at the end)
            if (se.term->cols() != se.size_cols || se.term->rows() != se.size_rows) {
                se.size_cols = se.term->cols();
                se.size_rows = se.term->rows();
                se.size_since = m.now;
            }
            const auto settle = std::chrono::milliseconds(m.env.resize_settle_ms);
            const auto held = m.now - se.size_since;
            if (held >= settle) {
                // the grid was reshaped frame by frame while the pty heard
                // nothing: reach this size from the model the pty last saw
                if (m.env.resize_settle_ms > 0) {
                    const int c = se.term->cols(), r = se.term->rows();
                    se.term->resize_for_pty(c, r);
                    se.grid_key = 0;
                }
                se.term->drop_pty_sized();
                se.pty_cols = se.term->cols();
                se.pty_rows = se.term->rows();
                cmds.push_back(Cmd::run(fx::pty_resize, se.pty.share(), se.pty_cols, se.pty_rows,
                                        static_cast<int>(static_cast<float>(se.pty_cols) * m.metrics.cell_w),
                                        static_cast<int>(static_cast<float>(se.pty_rows) * m.metrics.cell_h), se.sid));
            } else if (!m.resize_due) {
                m.resize_due = true;
                cmds.push_back(Cmd::after(std::chrono::duration_cast<std::chrono::milliseconds>(settle - held) + std::chrono::milliseconds(1),
                                          Msg{ResizeSettle{}}));
            }
        }
        if (!se.input.empty()) cmds.push_back(Cmd::run(fx::pty_write, se.pty.share(), std::exchange(se.input, {}), se.sid));
    });
    return Cmd::batch(std::move(cmds));
}

App::Cmd App::update(Model& m, Spawned s) {
    Session* found = m.session(s.sid);
    if (!found) found = closed_session(m, s.sid);   // closed while it started, held for an undo
    if (!found) return s.pty ? Cmd::run(fx::pty_release, std::move(*s.pty)) : Cmd{};   // ...or gone: ended, not left in the keeper
    Session& se = *found;
    se.starting = false;
    if (!s.refused.empty()) {   // asked back, not had: it is still on the other computer, and the card says so
        if (se.brought) {   // a pane made for it: gone with the ask, and the reason said where you are
            const SessionId sid = se.sid;
            const std::string name = !se.name.empty() ? se.name : !se.title.empty() ? se.title : std::string{"the tab"};
            m.toast.card = Toast{.title = name + " stays where it is", .body = s.refused, .kind = Toast::Kind::warning};
            ++m.toast.serial;
            return update(m, ClosePane{sid, Confirm::given, true});
        }
        se.lent = true;
        const auto out = m.ssh.out.find(se.kept_address);
        se.lent_seen = out != m.ssh.out.end() && std::ranges::any_of(out->second, [&](const kept::PlaceNow::Open& t) { return t.tab == se.kept_tab; });
        se.input.clear();
        m.toast.card = Toast{.title = "the tab did not come back", .body = s.refused + " \u00B7 enter tries again", .kind = Toast::Kind::warning};
        ++m.toast.serial;
        return {};
    }
    if (s.asked && s.pty) {   // its screen comes whole: onto a clean one, not below what was left here
        se.brought = false;   // had: a pane like any other now
        se.term = new_term(m, se.sid, se.term->cols(), se.term->rows());
        se.scroll_d = se.scroll_goal = 0.0f;
        se.scroll_applied = 0;
        se.new_below = 0;
        se.grid_key = 0;
    }
    if (!s.pty) {
        (void)se.term->feed("\x1b[31mhand: could not start a shell\x1b[0m\r\n", m.wall_ms);
        se.grid_key = 0;
        return {};
    }
    se.pty = PtyRef{std::move(*s.pty)};
    se.term->set_prompt_protect(!s.reflow_aware);
    se.kept_base = se.kept_saved = se.bytes;
    se.kept = s.kept;
    se.kept_tab = s.kept_tab;
    se.kept_address = std::move(s.kept_address);
    if (se.kept_tab != 0)   // a put-away tab taken back another way (connecting to its host): not away any more
        std::erase_if(m.away, [&](const Model::AwayTab& a) { return a.id == se.kept_tab && a.address == se.kept_address; });
    se.kept_origin = s.origin;
    if (!s.pack.empty()) {   // a kept tab whose start the keeper no longer holds: its screen, as it was
        (void)se.term->unpack(s.pack);
        se.grid_key = 0;
    }
    Cmd more;
    if (!s.place.empty()) {
        // its shell runs on the host, in the keeper there: no ssh of ours to
        // drop or reconnect -- the keepers do that, and the tab just waits
        se.place = s.place;
        se.link.launched = false;
        se.link.answered = true;
        if (s.resumed) {   // one it kept: its own screen says the rest
            m.toast.card = Toast{.title = "\u21C4 back on " + s.place, .body = "your tab kept running there; it is as you left it",
                                 .kind = Toast::Kind::success};
            ++m.toast.serial;
        } else {
            (void)se.term->feed("\x1b[2m\u21C4 kept on " + s.place + ": it lives on if hand closes, this machine restarts or the network drops\x1b[0m\r\n");
            se.grid_key = 0;
        }
        // the host kept tabs of yours that no window shows (hand closed, a
        // reboot here): they come back beside this one
        more = Cmd::task(fx::kept_tabs, m.env.keep_address, s.place);
    } else if (!s.note.empty() && se.remote) {
        // not kept there: plain ssh, and the next tab to it goes straight there too
        m.ssh.not_there[se.remote->alias] = s.note;
        (void)se.term->feed("\x1b[2m\u21C4 not kept on " + se.remote->alias + " (" + s.note + "): an ssh tab instead\x1b[0m\r\n");
        se.grid_key = 0;
        if (s.note.find("not installed") != std::string::npos && !m.ssh.installing.contains(se.remote->alias)) {
            // the one thing missing is hand there: offer to put this one there
            m.ssh.offer_install = se.remote->alias;
            m.toast.card = Toast{.title = se.remote->alias + " has no hand",
                                 .body = "with hand there, tabs on it outlive this window, a reboot here and the network",
                                 .kind = Toast::Kind::info, .action = "install on " + se.remote->alias};
            ++m.toast.serial;
        }
    }
    return Cmd::batch(probe_soon(m), std::move(more));   // the drain after this step sends what was typed meanwhile, and any new size
}

App::Cmd App::update(Model& m, SpareReady s) {
    m.spare.warming = false;
    if (!s.pty) { m.spare.launch.reset(); return {}; }
    m.spare.pty = PtyRef{std::move(*s.pty)};
    m.spare.reflow_aware = s.reflow_aware;
    m.spare.kept = s.kept;
    m.spare.kept_tab = s.kept_tab;
    m.spare.kept_address = std::move(s.kept_address);
    return {};
}

/// The keeper answered (tabs.keep, at start): the tabs no window shows --
/// the last window's, still running -- come back, the first in the tab the
/// window opened with; none: that tab starts its fresh shell now.
App::Cmd App::update(Model& m, KeptTabs k) {
    const auto adopt = [&](Session& se, const msg::KeptTab& t, Launch l) { adopt_kept(m, se, t, std::move(l)); };
    if (!k.place.empty()) {   // a tab at that host opened: the rest of its tabs come back beside it
        std::size_t n = 0;
        for (const msg::KeptTab& t : k.tabs) {
            bool mine = false;   // taken by this window already (or on its way)
            m.each_session([&](const Session& se) {
                mine = mine || (se.launch && se.launch->adopt == t.id && se.launch->keep_address == t.address);
            });
            // put away here on purpose: it stays away until asked for
            mine = mine || std::ranges::any_of(m.away, [&](const Model::AwayTab& a) { return a.id == t.id && a.address == t.address; });
            if (mine) continue;
            Session se = spawn_session(m, "");
            Launch l{.spec = {.cols = m.metrics.fit_cols, .rows = m.metrics.fit_rows}, .keep = true, .keep_address = m.env.keep_address};
            adopt(se, t, std::move(l));
            (void)m.tabs.insert(m.active() + 1 + n, std::move(se));
            ++n;
        }
        m.ssh.connected[k.place] = link_clock(m);
        if (n == 0) {
            offer_open(m);   // none free: the ones a window there shows can still come
            return {};
        }
        fit(m);
        m.toast.card = Toast{.title = n == 1 ? "a tab on " + k.place + " is back" : std::to_string(n) + " tabs on " + k.place + " are back",
                             .body = "they kept running there", .kind = Toast::Kind::info};
        offer_open(m);
        ++m.toast.serial;
        return {};
    }
    if (!m.ssh.gather_keys.empty() && m.first_launch && m.tab_count() > 0) {   // a window for chosen tabs, and not all of them came: the ones that did
        const std::size_t want = m.ssh.gather_keys.size();
        Cmd got = gather_tabs(m, true);
        if (!m.first_launch) return got;   // (some did: they are the window)
        m.toast.card = Toast{.title = want == 1 ? "the tab did not come" : "the tabs did not come",
                             .body = "it may have ended, or its machine is out of reach \u00B7 the tabs page lists what runs", .kind = Toast::Kind::warning};
        ++m.toast.serial;
    }
    std::optional<Launch> first = std::exchange(m.first_launch, std::nullopt);
    if (!first || m.tab_count() == 0) return {};
    if (!m.ssh.gather.empty()) {   // a window for one machine's tabs, and they have not come
        if (m.ssh.linking.contains(m.ssh.gather) || !m.ssh.questions.empty()) {   // being linked (ssh may be asking): its answer is waited for
            m.first_launch = std::move(first);
            return Cmd::after(std::chrono::seconds(2), Msg{KeptTabs{}});
        }
        const auto p = m.ssh.places.find(m.ssh.gather);
        // typed at a shell (`hand --tabs-of dev`), dev not linked yet: linked now, as the tabs page would
        if (p == m.ssh.places.end() && !m.ssh.not_there.contains(m.ssh.gather) && m.ssh.book.find(m.ssh.gather) != nullptr) {
            m.first_launch = std::move(first);
            return Cmd::batch(update(m, LinkPlace{m.ssh.gather}), Cmd::after(std::chrono::seconds(2), Msg{KeptTabs{}}));
        }
        const auto no = m.ssh.not_there.find(m.ssh.gather);
        m.toast.card = Toast{.title = "no tab of " + m.ssh.gather + " came",
                             .body = no != m.ssh.not_there.end() ? no->second
                                     : p == m.ssh.places.end()   ? "this computer is not linked to it \u00B7 the tabs page links it"
                                     : p->second.now.state != kept::PlaceNow::State::up ? "its link is down \u00B7 its tabs run on there"
                                                                                        : "none runs there",
                             .kind = Toast::Kind::warning};
        ++m.toast.serial;
        m.ssh.gather.clear();
    }
    Session& home = m.at(0);
    const bool home_free = !home.pty && !home.launch;
    // the last window's tabs as it had them -- in order, split -- then any loose
    // ones of this computer's. Another machine's that it did not have are not
    // taken: they are that machine's background tabs, and the tabs page lists them
    const std::size_t all = k.tabs.size();
    const std::size_t laid = k.layout.empty() || k.tabs.empty() ? 0 : restore_layout(m, k.tabs, k.layout, *first, home_free);
    const std::size_t had = all - k.tabs.size();
    std::erase_if(k.tabs, [](const msg::KeptTab& t) { return !t.place.empty(); });
    const std::size_t n = had + k.tabs.size();
    if (n == 0) {
        if (home_free) home.launch = std::move(first);
        return {};
    }
    const bool home_still_free = !m.at(0).pty && !m.at(0).launch;
    std::size_t i = 0;
    if (home_still_free && i < k.tabs.size()) adopt(m.at(0), k.tabs[i++], *first);
    for (; i < k.tabs.size(); ++i) {
        Session se = spawn_session(m, k.tabs[i].cwd);
        adopt(se, k.tabs[i], *first);
        (void)m.tabs.push_back(std::move(se));
    }
    if (m.at(0).launch == std::nullopt && !m.at(0).pty && home_still_free) m.at(0).launch = std::move(first);
    fit(m);
    m.toast.card = Toast{.title = n == 1 ? "your tab is back" : std::to_string(n) + " tabs are back",
                         .body = k.restarted ? "with a fresh shell: the computer restarted"
                                 : laid > 0  ? "as you left them, split and all \u00B7 they kept running while hand was closed"
                                             : "they kept running while hand was closed",
                         .kind = Toast::Kind::info};
    ++m.toast.serial;
    m.layout_saved = k.layout;
    return {};
}

void detail::adopt_kept(Model& m, Session& se, const msg::KeptTab& t, Launch l) {
    l.adopt = t.id;
    l.keep_address = t.address;
    l.place.clear();
    l.ssh.reset();
    se.launch = std::move(l);
    se.place = t.place;
    if (!t.title.empty()) se.title = t.title;
    // a host's tab: the book's entry, so it is named for it and a new tab
    // from it goes there too (ssh.follow)
    if (!t.place.empty())
        if (const Host* h = m.ssh.book.find(t.place)) se.remote = *h;
}

App::Cmd App::probe_soon(Model& m) {
    // throttled, not debounced: a firehose (`yes`) still gets a probe every 400 ms
    if (m.probe_due || m.cfg.demo) return {};
    m.probe_due = true;
    return Cmd::after(std::chrono::milliseconds(400), Msg{Probe{}});
}

/// The drain re-checks every tab's size (and reschedules one still moving).
App::Cmd App::update(Model& m, ResizeSettle) {
    m.resize_due = false;
    return {};
}

App::Cmd App::update(Model& m, Probe) {
    m.probe_due = false;
    if (m.cfg.demo) return {};
    std::vector<fx::ProbeTab> tabs;
    m.each_session([&](const Session& se) {
        fx::ProbeTab t{.sid = se.sid, .was = se.proc, .was_cwd = se.proc_cwd};
        // a relayed tab's pid is another computer's; an ssh tab's folder is the far one's
        const std::string th = se.term ? se.term->cwd_host() : std::string{};
        const bool far = !th.empty() && th != "localhost" && th != m.env.host_name;   // an `ssh` typed in it said where it is, there
        t.want_cwd = se.place.empty() && !se.link.launched && se.term && (se.term->cwd().empty() || far);
        t.watch_ssh = se.place.empty() && !se.link.launched;   // an `ssh host` typed in it (or a kept ssh tab, adopted)
        t.had_remote = se.remote.has_value();
        if (se.pty) t.pty = se.pty.share();
        tabs.push_back(std::move(t));
    });
    return Cmd::run(fx::probe, std::move(tabs));
}

App::Cmd App::update(Model& m, Probed p) {
    for (auto& t : p.tabs)
        if (Session* s = m.session(t.sid)) {
            s->proc = std::move(t.proc);
            s->proc_cwd = std::move(t.cwd);
            if (s->link.launched || !s->place.empty()) continue;   // a tab hand connected (or kept on a host) knows its host
            if (t.launched && t.remote) {     // ssh is its program: a kept ssh tab this window adopted -- it can reconnect
                s->link.launched = s->link.answered = true;
                s->link.connected_at = link_clock(m);
            }
            // the book's entry when it has one (prod marks, the hosts page's counts)
            if (t.remote)
                if (const Host* b = m.ssh.book.find(t.remote->alias)) t.remote = *b;
            // `ssh dev` typed in a plain tab: it dies with this window, this
            // machine's sleep or the network -- once a run, offer one kept there
            if (t.remote && !t.launched && !s->remote && m.cfg.tabs_keep && m.cfg.ssh_keep_there && m.env.keeper &&
                m.ssh.book.find(t.remote->alias) != nullptr && t.remote->command.empty() && t.remote->forwards.empty() &&
                !m.ssh.not_there.contains(t.remote->alias) && m.ssh.offered.insert(t.remote->alias).second) {
                m.ssh.offer = t.remote->alias;
                m.toast.card = Toast{.title = "ssh " + t.remote->alias + " lives in this tab only",
                                     .body = "kept on " + t.remote->alias + ", a tab outlives this window, a reboot here and the network",
                                     .kind = Toast::Kind::info, .action = "keep on " + t.remote->alias};
                ++m.toast.serial;
            }
            s->remote = std::move(t.remote);
        }
    return {};
}

App::Cmd App::update(Model& m, Second) {
    ++m.clock;
    m.tab().grid_key = 0;
    std::vector<Cmd> cmds;
    // one activity sample a second per tab: bytes in, as a 0..1 rate
    m.each_session([&](Session& se) {
        // tabs.keep: the screen to the keeper once output rests (a whole
        // second quiet), or every MB of a flood -- so a later window starts
        // from it instead of replaying the ring through its parser
        const bool quiet = se.bytes == se.bytes_sampled;
        if (se.pty && se.kept && se.term && se.bytes != se.kept_saved &&
            (quiet || se.bytes - se.kept_saved > (1u << 20))) {
            cmds.push_back(Cmd::task(fx::pty_checkpoint_live, se.pty.share(), se.kept_at(), se.term->pack(), se.sid));
            se.kept_saved = se.bytes;
        }
        se.activity.push_back(std::clamp(std::log1p(static_cast<float>(se.bytes - se.bytes_sampled)) / 9.0f, 0.0f, 1.0f));
        if (se.activity.size() > 20) se.activity.erase(se.activity.begin());
        se.bytes_sampled = se.bytes;
    });
    // the window's tabs and splits to the keeper, when they changed: the next
    // window puts them back as they were (layout_kept.cpp)
    if (m.env.keeper && m.cfg.tabs_keep && !m.cfg.demo && !m.first_launch) {
        std::string blob = window_layout(m);
        if (blob != m.layout_saved && blob.find("k:") != std::string::npos) {
            m.layout_saved = blob;
            cmds.push_back(Cmd::task(fx::save_layout_live, m.env.keep_address, std::move(blob)));
        }
    }
    return Cmd::batch(std::move(cmds));
}

App::Cmd App::update(Model& m, LayoutUnsaved) {
    m.layout_saved.clear();   // sent again with the next Second
    return {};
}

App::Cmd App::update(Model& m, ScreenUnsaved u) {
    if (Session* se = m.session(u.sid)) se->kept_saved = se->kept_base;   // sent again once it is quiet
    return {};
}

bool detail::blink_resting(const Model& m) {
    // A modal over the terminal has the keys (settings, the host manager, a
    // question, ⌘P, ⌘⇧F): the cursor under its scrim is not where you type, so
    // it holds solid. Its blink was 14 frames a cycle drawing a cursor the
    // scrim hid -- every second the manager stayed open.
    if (modal_open(m)) return true;
    const int after = std::max(4, static_cast<int>(10000.0f / std::max(m.cfg.blink_ms, 50.0f)));   // ~10 s of blinks
    return m.cfg.cursor_blink && m.blinks_idle >= after;
}

App::Cmd App::update(Model& m, TextBlink b) {
    if (b.serial != m.text_blink_serial) return {};
    m.text_blink_armed = false;   // the seam arms the next one while the screen still blinks
    m.text_blink_on = !m.text_blink_on;
    return {};
}

App::Cmd App::update(Model& m, PictureFrame f) {
    if (f.serial != m.pic_frame_serial) return {};
    m.pic_frame_armed = false;   // the seam arms the next one while something animates
    const auto now_ms = static_cast<std::uint64_t>(std::max<std::int64_t>(m.wall_ms, 0));
    m.each_session([&](Session& s) { if (s.term && s.term->tick_pictures(now_ms)) s.grid_key = 0; });
    return {};
}

App::Cmd App::sync_pictures(Model& m) {
    std::vector<Cmd> cmds;
    m.each_session([&](Session& s) {
        if (!s.term) return;
        s.term->sync_picture_colors();   // f=8/16 pictures follow the palette
        const std::uint64_t rev = s.term->pictures_revision();
        if (rev == s.pics_rev) return;
        s.pics_rev = rev;
        const auto placed = s.term->placed_images();
        // gone: nothing places it any more
        for (auto it = s.pics.begin(); it != s.pics.end();) {
            if (std::ranges::find(placed, it->first, &std::pair<std::uint64_t, std::uint64_t>::first) == placed.end()) {
                cmds.push_back(mayag::ReleaseImage{it->second.tex});
                it = s.pics.erase(it);
            } else {
                ++it;
            }
        }
        // new, or its pixels changed (a retransmission, the next frame)
        for (const auto& [id, version] : placed) {
            auto& t = s.pics[id];
            if (t.tex != 0 && t.version == version) continue;
            int w = 0, h = 0;
            const auto* px = s.term->picture_pixels(id, w, h);
            if (px == nullptr) continue;
            if (t.tex == 0) t.tex = m.next_pic_tex++;
            t.version = version;
            cmds.push_back(mayag::upload(t.tex, mayag::ImageData{*px, w, h}));
        }
    });
    return Cmd::batch(std::move(cmds));
}

App::Cmd App::update(Model& m, Blink b) {
    // Quiet for 20 blinks (10 s at the default rate): no keys, no output, the
    // cursor where it was -- stop blinking, solid, and the window draws
    // nothing more until something happens (then it blinks again).
    if (b.serial != m.blink_serial) return {};   // armed before the phase restarted: spent
    m.blink_armed = false;                        // (the seam arms the next one)
    const Session& se = m.tab();
    const auto cur = se.term ? se.term->cursor() : Term::Cursor{};
    const std::uint64_t seen = (se.term ? se.term->epoch() : 0) * 0x9E3779B97F4A7C15ull ^ m.keys_typed * 0xBF58476D1CE4E5B9ull ^
                               (static_cast<std::uint64_t>(cur.row) << 32 | static_cast<std::uint32_t>(cur.col)) ^
                               static_cast<std::uint64_t>(m.active());
    m.blinks_idle = seen == m.blink_seen ? m.blinks_idle + 1 : 0;
    m.blink_seen = seen;
    if (blink_resting(m)) {
        m.cursor_on = true;
        m.tab().cur_a = 1.0f;
        return {};
    }
    m.blink_from = m.tab().cur_a;   // the fade runs from wherever it is
    m.blink_flip_at = m.time;
    m.cursor_on = !m.cursor_on || !m.cfg.cursor_blink;
    // A cursor nobody sees keeps its phase but fades through no frames.
    if (m.cfg.blink_style == BlinkStyle::hard || !detail::cursor_in_view(se)) m.tab().cur_a = m.cursor_on ? 1.0f : 0.0f;
    return {};
}

App::Cmd App::update(Model& m, ToastExpired e) {
    if (e.serial == m.toast.serial) m.toast.card.reset();   // a newer toast keeps its own time
    return {};
}

App::Cmd App::update(Model& m, HudExpired e) {
    if (e.serial == m.hud_serial) m.hud_up = false;   // a later resize keeps it up
    return {};
}

App::Cmd App::update(Model& m, MapDue) {
    // the output it was held behind has stopped: this frame draws the map as it is
    m.each_session([&](Session& se) { se.map_held = false; });
    m.tab().map_ms = m.wall_ms;
    return {};
}

App::Cmd App::update(Model& m, Tick t) {
    Session& se = m.tab();
    m.time += t.dt;
    const float mdt = static_cast<float>(t.dt) * m.cfg.motion_speed;   // the motion clock
    if (se.selecting && se.sel_edge != 0.0f) {   // drag-select past an edge: history scrolls under the pointer
        scroll_by(m, se.sel_edge * static_cast<float>(t.dt));
        const int col = cell_of(se.sel_pos.x + m.metrics.cell_w * 0.5f, m.metrics.origin_x, m.metrics.cell_w, se.term->cols() + 1);
        drag_selection(se, col, view_row(m, se.sel_pos.y));
    }
    {   // the tab strip eases in/out (the grid refits as it does); a switched tab slides in
        const float goal = (m.cfg.strip_always() || m.tab_count() > 1) ? 1.0f : 0.0f;
        if (m.strip.t != goal) {
            // strip_h() is whole pixels: a frame that moved it by less drew nothing new
            ease_on_grid(m.strip.t, goal, 1.0f - std::exp(-mdt * 18.0f),
                         1.0f / std::clamp(m.cfg.tab_height, Config::kTabHeightMin, Config::kTabHeightMax));
            fit(m);
        }
        if (m.strip.switch_t < 1.0f) m.strip.switch_t = std::min(1.0f, m.strip.switch_t + mdt * 9.0f);   // ~110 ms
        if (m.strip.show_numbers && m.time - m.strip.numbers_at > 1.2) m.strip.show_numbers = false;   // no key-up events: a timed hint
    }
    {   // a torn tab's drop preview folds to the half it would take; arrange mode's overlay fades
        const float k = 1.0f - std::exp(-mdt * 22.0f);
        const auto toward = [&](float& v, float goal) {
            v += (goal - v) * k;
            if (std::fabs(goal - v) < 0.004f) v = goal;
        };
        const auto goal = dock_goal(m);
        toward(m.strip.dock_t, goal ? 1.0f : 0.0f);
        if (goal) {
            Rect& r = m.strip.dock_shown;
            toward(r.origin.x, goal->origin.x);
            toward(r.origin.y, goal->origin.y);
            toward(r.size.x, goal->size.x);
            toward(r.size.y, goal->size.y);
        }
        if (!m.arrange.open || m.tab().page()) toward(m.arrange.t, 0.0f);
        else toward(m.arrange.t, 1.0f);
    }
    {   // the grid eases back to centre after an edge moved (see fit)
        const float k = 1.0f - std::exp(-mdt * 14.0f), px = 1.0f / std::max(m.dpi, 0.5f);
        float& ox = m.metrics.origin_x;
        if (ox != m.origin_goal && m.origin_goal >= 0.0f) ease_on_grid(ox, m.origin_goal, k, px);
        float& oy = m.metrics.origin_y;
        if (oy != m.origin_goal_y && m.origin_goal_y >= 0.0f) ease_on_grid(oy, m.origin_goal_y, k, px);
    }
    {   // the blink fades; the settings panel and new lines glide
        const auto toward = [&](float& v, float goal, float rate) {
            v += (goal - v) * (1.0f - std::exp(-static_cast<float>(t.dt) * rate));
            if (std::fabs(v - goal) < 0.01f) v = goal;
        };
        if (m.cfg.blink_style == BlinkStyle::fade) {
            // kitty's animated blink (cursor_blink_interval 0.5 ease-in-out):
            // each flip eases over a fixed time from wherever the cursor was,
            // slow at both ends -- never the sudden start of an exponential.
            // Under a modal's scrim, or with the cursor hidden or scrolled
            // away, nothing shows the fade: it lands at once.
            const float goal = cursor_lit(m) ? 1.0f : 0.0f;
            const double dur = std::min(0.22, 0.45 * static_cast<double>(m.cfg.blink_ms) / 1000.0) / std::max(0.05, static_cast<double>(m.cfg.motion_speed));
            const float u = modal_open(m) || !m.cfg.motion || !detail::cursor_in_view(se) ? 1.0f : static_cast<float>(std::clamp((m.time - m.blink_flip_at) / dur, 0.0, 1.0));
            const float e = u * u * (3.0f - 2.0f * u);
            se.cur_a = u >= 1.0f ? goal : m.blink_from + (goal - m.blink_from) * e;
        }
        // a new line's glide, in rows: one device pixel is 1 / (cell_h * dpi) of one
        ease_on_grid(se.out_shift, 0.0f, 1.0f - std::exp(-static_cast<float>(t.dt) * 22.0f),
                     1.0f / std::max(m.metrics.cell_h * m.dpi, 1.0f));
        toward(m.dialog.t, m.dialog.ask.has_value() ? 1.0f : 0.0f, m.cfg.motion ? 20.0f : 1000.0f);
        toward(m.ssh.asked_t, m.ssh.questions.empty() ? 0.0f : 1.0f, m.cfg.motion ? 20.0f : 1000.0f);
    }
    {   // the peek card and the live tail fade / slide in and out
        const auto ease = [&](float& v, bool on, float rate) {
            v += ((on ? 1.0f : 0.0f) - v) * (1.0f - std::exp(-static_cast<float>(t.dt) * rate));
            if (std::fabs(v - (on ? 1.0f : 0.0f)) < 0.01f) v = on ? 1.0f : 0.0f;
        };
        ease(m.minimap.peek_t, m.cfg.peek && m.minimap.hover_y >= 0.0f, 24.0f);
        ease(se.tail_t, tail_wanted(m), 16.0f);
        const auto st = sticky_of(m);
        if (st && st->id != se.sticky_id) { se.sticky_id = st->id; se.sticky_t = std::min(se.sticky_t, 0.35f); }   // a new command: re-slide
        ease(se.sticky_t, st.has_value(), 20.0f);
    }
    ease_panes(m, t.dt);   // a new split slides open; inactive panes fade back
    {   // the minimap slides open / shut
        const float goal = mm_goal(m);
        m.minimap.width += (goal - m.minimap.width) * (1.0f - std::exp(-static_cast<float>(t.dt) * 22.0f));
        if (std::fabs(goal - m.minimap.width) < 0.3f) m.minimap.width = goal;
    }
    if (se.scroll_d != se.scroll_goal) {   // critically damped glide, ~100 ms, frame-rate independent (a wheel notch, a jump)
        const float k = 1.0f - std::exp(-static_cast<float>(t.dt) * 22.0f);
        // in rows, a device pixel at a time at the least: 0.004 rows was 0.08 px,
        // and the glide spent its last five frames moving nothing on screen
        ease_on_grid(se.scroll_d, se.scroll_goal, k, 1.0f / std::max(m.metrics.cell_h * m.dpi, 1.0f));
        const int whole = std::clamp(static_cast<int>(std::floor(se.scroll_d)), 0, se.term->history());
        if (whole != se.scroll_applied) { se.term->set_scroll_offset(whole); se.scroll_applied = whole; }
        if (se.scroll_d == 0.0f) se.new_below = 0;
    }
    const auto cur = cursor_of(m, se);
    const float tx = static_cast<float>(cur.col), ty = static_cast<float>(cur.row);
    const float cw = m.metrics.cell_w, chh = m.metrics.cell_h;
    // the cursor moved because you typed: the effect plays at its new cell
    if (cur.col != se.fx.last_col || cur.row != se.fx.last_row) {
        const bool typed = m.time - se.fx.typed_at < 0.35;
        if (typed && se.fx.last_col >= 0 && m.cfg.cursor_fx != CursorFx::none && se.term->scroll_offset() == 0 && cur.visible)
            motion::emit(se.fx, m.cfg.cursor_fx, m.metrics.origin_x + (tx + 0.5f) * cw, m.metrics.origin_y + (ty + 0.5f) * chh,
                         (tx - static_cast<float>(se.fx.last_col)) * cw, (ty - static_cast<float>(se.fx.last_row)) * chh, cw, chh,
                         m.time - se.fx.enter_at < 0.35, m.palette);
        se.fx.last_col = cur.col;
        se.fx.last_row = cur.row;
    }
    motion::step(se.fx, mdt);
    if (m.cfg.cursor_anim == CursorAnim::none || !se.cur_known) {
        se.cur_x = tx; se.cur_y = ty; se.cur_known = true;
        step_trail(m, se, mdt);
        return {};
    }
    motion::move_cursor(se.fx, m.cfg.cursor_anim, se.cur_x, se.cur_y, tx, ty, mdt);
    step_trail(m, se, mdt);   // after the cursor: a gliding one carries the comet's head
    if (!motion::cursor_settled(se.fx, m.cfg.cursor_anim, se.cur_x, se.cur_y, tx, ty) && se.term->scroll_offset() == 0)
        motion::travel(se.fx, m.cfg.cursor_fx, m.metrics.origin_x + (se.cur_x + 0.5f) * cw, m.metrics.origin_y + (se.cur_y + 0.5f) * chh,
                       chh, m.palette);
    return {};
}

}  // namespace hand
