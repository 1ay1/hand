// hand::view — the terminal and everything drawn over its cells.
//
//   z
//   ├── terminal_view            the grid (cached snapshot), the cursor + its trail
//   ├── cursor particles         (cursor_fx)
//   ├── remote_guard / connection_lost   (an ssh tab)
//   ├── copy_flash, copy_cursor, selection_chip
//   ├── live_tail, sticky_command, history_chip   (reading the scrollback)
//   └── scrollback_bar + scrollback_peek          (the minimap)

#include "view.hpp"

#include <hand/core/text.hpp>

#include <mayag/widget/scrollback_bar.hpp>
#include <mayag/widget/terminal/history.hpp>
#include <mayag/widget/terminal/overlays.hpp>
#include <mayag/widget/terminal/remote.hpp>
#include <mayag/widget/ssh.hpp>
#include <mayag/widget/terminal_view.hpp>

#include <algorithm>
#include <array>
#include <cmath>

namespace hand::view {

using namespace mayag;
using namespace mayag::dsl;
using namespace hand::detail;

TermTheme term_theme_of(const Palette& p, const Config& cfg) {
    // bold is bright is settled per cell (Term: the 8 ANSI colours take their
    // bright twins), so the view lightens nothing itself
    TermTheme th{.fg = p.fg, .bg = p.bg, .cursor = p.cursor, .cursor_text = p.cursor_text_or_bg(), .selection_bg = p.selection,
                 .selection_fg = p.selection_fg == kNoColor ? 0u : p.selection_fg | 0x01000000u,
                 .bold_brighten = 0.0f, .min_contrast = cfg.min_contrast, .faint = cfg.faint, .distinguish = cfg.distinguish ? 3.0f : 0.0f};
    th.mark_prompt = p.ansi[8]; th.mark_ok = p.ansi[2]; th.mark_error = p.ansi[1]; th.mark_running = p.ansi[4];
    th.match_bg = p.selection; th.hint_bg = p.ansi[3]; th.hint_fg = p.bg; th.link = p.ansi[6];
    return th;
}

namespace {

/// The grid to draw, cached until the screen (or what decorates it) changes.
/// `se` is the focused pane (hints and the input method's text are its) or
/// another pane of the tab.
const TermGrid& snapshot(const Model& m, const Session& se, bool above) {
    // a tab another window shows, followed live (tabs.mirror): its screen as it is there
    // now. Scrolled back, this pane's own history is what is asked for.
    if (se.mirror && !above && m.cfg.tabs_mirror && se.term->scroll_offset() == 0 && detail::taken_elsewhere(m, se) && !detail::lent_free(m, se)) return *se.mirror;
    const bool front = &se == &m.tab();
    const Config& cfg = m.cfg;
    // DEC 2026: the program is mid-frame (a multiplexer's bar, an inline TUI's
    // repaint). Draw the last whole frame until it closes, as kitty does --
    // never a bar half erased or rows half rewritten. Scrolled back, the live
    // rows are not what is on screen: follow the scroll as ever.
    if (!above && se.grid && se.term->frame_held() && se.term->scroll_offset() == 0 && se.grid_live) return *se.grid;
    const bool app_shape = se.term->app_cursor_shape();
    std::uint64_t key = (se.term->epoch() * 8 + (app_shape ? 7 : static_cast<std::uint64_t>(cfg.cursor))) * 2 + (above ? 1 : 0);
    if (se.hint && front) key ^= std::hash<std::string>{}(se.hint->typed) * 31 + 0x9E37;
    if (!m.preedit.empty() && front) key ^= std::hash<std::string>{}(m.preedit) * 131 + 0x51ED;
    if (!se.grid || se.grid_key != key) {
        // the grid before gives its unchanged rows to the new one, unless something else still holds it
        std::shared_ptr<TermGrid> last = std::move(se.grid);
        auto g = se.term->snapshot(above, last && last.use_count() == 1 ? last.get() : nullptr);
        if (!app_shape)
            g.cursor_shape = cfg.cursor == CursorShape::beam ? TermCursorShape::beam
                           : cfg.cursor == CursorShape::underline ? TermCursorShape::underscore : TermCursorShape::block;
        if (se.hint && front) {
            for (std::size_t i = 0; i < se.hint->hints.size(); ++i) {
                const auto& h = se.hint->hints[i];
                g.hints.push_back({TermSpan{h.row, h.col, h.len}, se.hint->labels[i]});
                g.matches.push_back({h.row, h.col, h.len});   // light up what is pickable
            }
            g.hint_typed = se.hint->typed;
        }
        if (front) g.preedit = m.preedit;
        se.grid = std::make_shared<TermGrid>(std::move(g));
        se.grid_key = key;
        se.grid_live = se.term->scroll_offset() == 0 && !above;
    }
    return *se.grid;
}

/// A session's theme: the scheme, under what its program set over it (OSC
/// 10/11/12/17/19), the screen reversed if it asked (DECSCNM).
TermTheme term_theme(const Model& m, const Session& se) {
    TermTheme th = term_theme_of(m.palette, m.cfg);
    if (!se.term) return th;
    const Term::Overrides o = se.term->overrides();
    if (!o.any()) return th;
    if (o.fg) th.fg = *o.fg;
    if (o.bg) { th.bg = *o.bg; if (m.palette.cursor_text == kNoColor) th.cursor_text = *o.bg; }
    if (o.cursor) th.cursor = *o.cursor;
    if (o.selection) th.selection_bg = th.match_bg = *o.selection;
    if (o.selection_fg) th.selection_fg = *o.selection_fg | 0x01000000u;
    if (o.reverse) {   // xterm: the default colours trade places, and the cursor's text with them
        std::swap(th.fg, th.bg);
        if (m.palette.cursor_text == kNoColor) th.cursor_text = th.bg;
    }
    return th;
}
/// The paper the window clear shows isn't this session's: the view paints its own.
bool own_paper(const Model& m, const Session& se, const TermTheme& th) { return se.term && th.bg != m.palette.bg; }

/// A full-screen program's surfaces, run on from the grid's edge cells to the
/// edges of its room (window.extend; Ghostty's window-padding-color). A grid
/// is whole cells, so up to a cell is left over each way, and a menu bar or a
/// status line that stopped at the last cell showed it as a frame of paper
/// whose width changed with every size of the window.
///   left, right  the row's surface at that edge: its first run of 3+ cells.
///                A shorter one on the edge (a scrollbar, a cursor drawn as a
///                cell) is a thing ON the surface: looked past, not smeared --
///                but on a bar, whose segments are as short as their words.
///   top, bottom  the first / last row, when it is
///                  a BAR (a menu, a status line): the row itself is taller
///                  (TermViewOptions::first_row_rise, last_row_drop), its
///                  segments, separators and selection with it, its text in
///                  the middle. Coloured from end to end, in neither the
///                  page's colour nor its neighbour's -- or at both ends
///                  alone, the page showing through between its chips;
///                  a row of the page, coloured from end to end: the page's
///                  colour. A highlighted word on it stays in its cells.
///                  (Emacs asks for the terminal's background and paints
///                  every cell in it, so "coloured" alone does not tell its
///                  echo area from a bar.)
/// Drawn under the grid; the default paper is left be.
struct EdgeBleed {
    std::vector<Node> under;
    float rise = 0.0f, drop = 0.0f;          ///< TermViewOptions::first_row_rise, last_row_drop
};
EdgeBleed edge_bleed(const Model& m, const Session& se, const TermGrid& g, const TermTheme& th, Vec2 room, float ox, float oy) {
    EdgeBleed out;
    const int rows = std::min(g.rows, static_cast<int>(g.lines.size()));
    if (!m.cfg.extend || !full_screen(se) || rows <= 0 || g.cols <= 0) return out;
    const float cw = m.metrics.cell_w, ch = m.metrics.cell_h, dpr = std::max(m.dpi, 0.5f);
    const auto snap = [&](float v) { return std::round(v * dpr) / dpr; };
    ox = snap(ox);   // where terminal_view snaps them
    oy = snap(oy);
    const float right = ox + static_cast<float>(g.cols) * cw, bottom = oy + static_cast<float>(rows) * ch;
    const auto rect = [&](float x0, float y0, float x1, float y1, std::uint32_t col) {
        if (x1 > x0 && y1 > y0) out.under.push_back((box() | size(x1 - x0, y1 - y0) | bg(rgb(col)) | absolute(x0, y0)).build());
    };
    using Colour = std::optional<std::uint32_t>;
    const auto at = [&](int r, int c) -> Colour {   // the cell's own ground; none: the default paper
        const auto& cells = g.lines[static_cast<std::size_t>(r)].cells;
        if (c >= static_cast<int>(cells.size())) return {};
        const TermCell& cell = cells[static_cast<std::size_t>(c)];
        if ((cell.flags & term_attr::inverse) != 0) return cell.default_fg ? th.fg : cell.fg;
        return cell.default_bg ? Colour{} : Colour{cell.bg};
    };
    constexpr int kSurface = 3;
    const auto surface = [&](int r, bool from_left) -> Colour {
        const auto cell = [&](int k) { return at(r, from_left ? k : g.cols - 1 - k); };
        for (int k = 0; k < std::min(kSurface, g.cols);) {
            const Colour c = cell(k);
            if (!c) return {};
            int n = 1;
            while (n < kSurface && k + n < g.cols && cell(k + n) == c) ++n;
            if (n >= kSurface) return c;
            k += n;
        }
        return {};
    };
    std::vector<Colour> side[2];   // left, right: each row's surface
    for (int r = 0; r < rows; ++r) { side[0].push_back(surface(r, true)); side[1].push_back(surface(r, false)); }
    // the page: the surface most rows have at their edges
    Colour page;
    {
        std::vector<std::pair<Colour, int>> votes;
        for (const auto& s : side)
            for (const Colour& c : s) {
                const auto it = std::find_if(votes.begin(), votes.end(), [&](const auto& v) { return v.first == c; });
                if (it == votes.end()) votes.push_back({c, 1}); else ++it->second;
            }
        page = std::max_element(votes.begin(), votes.end(), [](const auto& a, const auto& b) { return a.second < b.second; })->first;
    }
    struct Edge { bool whole = true, bar = false; };
    const auto edge = [&](int r, int next) {
        Edge e;
        int as_page = 0, as_next = 0;
        for (int c = 0; c < g.cols; ++c) {
            const Colour k = at(r, c);
            if (!k) { e.whole = false; break; }
            as_page += k == page ? 1 : 0;
            as_next += rows > 1 && k == at(next, c) ? 1 : 0;
        }
        const auto end = [&](const std::vector<Colour>& s) {
            const Colour k = s[static_cast<std::size_t>(r)];
            return k && k != page && rows > 1 && k != s[static_cast<std::size_t>(next)];
        };
        e.bar = e.whole ? as_page * 2 < g.cols && as_next * 2 < g.cols : end(side[0]) && end(side[1]);
        return e;
    };
    const int last = rows - 1;
    const Edge up = edge(0, 1), down = edge(last, last - 1);
    for (const auto& [r, e] : {std::pair{0, up}, std::pair{last, down}})
        if (e.bar) {
            side[0][static_cast<std::size_t>(r)] = at(r, 0);
            side[1][static_cast<std::size_t>(r)] = at(r, g.cols - 1);
        }
    for (const bool left : {true, false}) {
        const auto& s = side[left ? 0 : 1];
        for (int r = 0; r < rows;) {   // equal neighbours are one box: no seams, few nodes
            const Colour c = s[static_cast<std::size_t>(r)];
            int e = r + 1;
            while (e < rows && s[static_cast<std::size_t>(e)] == c) ++e;
            if (c) {
                const float y0 = r == 0 && (up.whole || up.bar) ? 0.0f : oy + static_cast<float>(r) * ch;
                const float y1 = e == rows && (down.whole || down.bar) ? room.y : oy + static_cast<float>(e) * ch;
                if (left) rect(0.0f, y0, ox, y1, *c);
                else rect(right, y0, room.x, y1, *c);
            }
            r = e;
        }
    }
    const auto across = [&](int r, int next, float y0, float y1) {   // a row of the page: its colour, and what goes on through it
        const auto ground = [&](int c) -> Colour {
            const Colour k = at(r, c);
            return !page || k == page || (rows > 1 && k == at(next, c)) ? k : page;   // else: a word on the page
        };
        for (int c = 0; c < g.cols;) {
            const Colour k = ground(c);
            int e = c + 1;
            while (e < g.cols && ground(e) == k) ++e;
            if (k) rect(ox + static_cast<float>(c) * cw, y0, ox + static_cast<float>(e) * cw, y1, *k);
            c = e;
        }
    };
    if (up.bar) out.rise = oy;
    else if (up.whole) across(0, 1, 0.0f, oy);
    if (down.bar) out.drop = std::max(room.y - bottom, 0.0f);
    else if (down.whole) across(last, last - 1, bottom, room.y);
    return out;
}

/// The cursor's blink as an opacity: hard (on/off), fade, or a slow breath.
float cursor_alpha(const Model& m) {
    const Session& se = m.tab();
    const Config& cfg = m.cfg;
    if (cfg.blink_style == BlinkStyle::fade) return se.cur_a;
    if (cfg.blink_style == BlinkStyle::breathe && cfg.cursor_blink && m.focused && m.time - se.active_at > 0.6) {
        const double period = 2.0 * static_cast<double>(cfg.blink_ms) / 1000.0 / static_cast<double>(cfg.motion_speed);
        return 0.62f + 0.38f * static_cast<float>(std::cos(6.2831853 * (m.time - se.active_at - 0.6) / period));
    }
    return 1.0f;
}

TermViewOptions term_options(const Model& m, float frac, bool above) {
    const Session& se = m.tab();
    const Config& cfg = m.cfg;
    const float bell = se.bell_at >= 0.0 && cfg.visual_bell ? static_cast<float>(std::max(0.0, 1.0 - (m.time - se.bell_at) / 0.2)) : 0.0f;
    TermViewOptions o{.font_size = m.font_size, .line_height = cfg.line_height, .cell_width = cfg.cell_width, .padding = cfg.padding,
                      .origin_x = m.metrics.origin_x,   // placed by fit(): detail::grid_place
                      .origin_y = m.metrics.origin_y,
                      .focused = m.focused,
                      .cursor_on = cfg.blink_style != BlinkStyle::hard ? true : cursor_lit(m),
                      .dim_unfocused = m.focused ? 0.0f : cfg.dim_unfocused, .bell = bell, .marks = cfg.shell_marks,
                      .opacity = 0.0f, .family = family_of(cfg)};   // the window clear is the paper
    // a still of a tab another window shows: no live cursor, and washed out --
    // it reads as where the tab was, not as a screen that takes keys (its card says the rest)
    if (detail::taken_elsewhere(m, se)) {
        o.focused = false;
        o.cursor_on = false;
        o.dim_unfocused = 0.0f;
        o.veil = 0.5f;
        // ...followed live (tabs.mirror): the screen as it is there, to be read -- its cursor
        // shown where the other one types, hollow: the keys here are not its
        if (se.mirror && m.cfg.tabs_mirror && !detail::lent_free(m, se)) {
            o.cursor_on = true;
            o.veil = 0.0f;
        }
    }
    if (cfg.cursor_anim != CursorAnim::none && cfg.cursor_anim != CursorAnim::smear && se.cur_known) {
        const auto cur = se.term->cursor();
        o.cursor_dx = se.cur_x - static_cast<float>(cur.col);
        o.cursor_dy = se.cur_y - static_cast<float>(cur.row);
    }
    if (se.trail.moving && se.trail.opacity > 0.0f && !above) {   // the cursor's comet, mid-flight
        for (int i = 0; i < 4; ++i) { o.cursor_trail_x[i] = se.trail.x[i]; o.cursor_trail_y[i] = se.trail.y[i]; }
        o.cursor_trail_a = se.trail.opacity;
    }
    o.cursor_glow = cfg.cursor_glow ? 1.0f : 0.0f;
    o.ligatures = cfg.font_ligatures;
    o.text_blink_on = m.text_blink_on;
    if (m.fonts) o.font_key = m.fonts->generation();
    o.y_offset = above ? (frac - 1.0f) * m.metrics.cell_h : 0.0f;   // row 0 is the one above: start a row up, slide down by frac
    // a cursor on the move is solid: it is where the eye is following
    const bool travelling = o.cursor_dx != 0.0f || o.cursor_dy != 0.0f || o.cursor_trail_a > 0.0f;
    o.cursor_alpha = std::max(cursor_alpha(m), travelling ? 1.0f : 0.0f);
    return o;
}

TermBox box_of(const Model& m, const TermViewOptions& o) {
    return TermBox{.size = m.size, .origin_x = m.metrics.origin_x, .origin_y = m.metrics.origin_y,
                   .cell_w = m.metrics.cell_w, .cell_h = m.metrics.cell_h, .y_offset = o.y_offset,
                   .font_size = m.font_size, .padding = m.cfg.padding, .right_inset = minimap_w(m), .family = o.family};
}

CommandState state_of(const Term::Command& c) {
    if (!c.ran) return CommandState::none;
    if (!c.finished) return CommandState::running;
    return c.exit_code == 0 ? CommandState::ok : CommandState::failed;
}

void push_all(std::vector<Node>& to, std::vector<Node>&& from) {
    for (auto& n : from) to.push_back(std::move(n));
}

// ── branches ─────────────────────────────────────────────────────────────

/// The particles of a cursor effect (the trail itself is terminal_view's,
/// drawn under the cursor).
void cursor_motion(std::vector<Node>& layers, const Model& m) {
    push_all(layers, motion::draw(m.tab().fx));
}

/// An ssh tab: a production host's red frame and tag; a dropped link's card
/// (its scrollback still readable above it).
void remote(std::vector<Node>& layers, const Ctx& c, const Model& m, const TermBox& b) {
    const Session& se = m.tab();
    if (const auto* pl = place_down(m, se)) {   // kept there: the link is down, the work is not
        int k = 0;
        m.each_session([&](const Session& s) { k += s.place == se.place ? 1 : 0; });
        k = std::max(k, static_cast<int>(pl->now.tabs));   // the keeper knows them all, this window's or not
        const double now = link_clock(m);
        using S = kept::PlaceNow::State;
        layers.push_back(connection_lost(c, "place", b, {.alias = se.place, .command = "ssh " + se.place,
                                                         .gone = pl->down_at >= 0.0 ? now - pl->down_at : 0.0, .motion = m.cfg.motion,
                                                         .retry_in = pl->retry_at >= 0.0 ? std::max(pl->retry_at - now, 0.0) : -1.0,
                                                         .kept = (k <= 1 ? std::string{"this tab is still running there"}
                                                                         : "all " + std::to_string(k) + " tabs there are still running") +
                                                                 " \u00B7 nothing is lost",
                                                         .why = pl->now.detail, .trying = pl->now.state == S::connecting}));
        return;
    }
    if (detail::taken_elsewhere(m, se)) {   // a window on another computer follows it now
        const bool live = se.mirror && m.cfg.tabs_mirror && !detail::lent_free(m, se);
        const bool part = live && (se.mirror->cols < se.mirror_cols || se.mirror->rows < se.mirror_rows);
        layers.push_back(mayag::dsl::taken_elsewhere(c, "place", b, {.alias = se.place, .since = 1.0, .motion = m.cfg.motion, .free = detail::lent_free(m, se), .where = detail::shown_where(m, se), .all_key = chord(m, "ctrl+shift+L", "\u2318\u21e7L"),
                                                                     .live = live, .sized = part ? std::to_string(se.mirror_cols) + "\u00D7" + std::to_string(se.mirror_rows) : std::string{},
                                                                     .type_takes = m.cfg.tabs_type_takes}));
        return;
    }
    if (!se.remote) return;
    const Host& r = *se.remote;
    if (se.link.dropped) {
        layers.push_back(connection_lost(c, "ssh", b, {.alias = r.alias, .command = ssh_command(r),
                                                       .gone = link_clock(m) - se.link.dropped_at, .motion = m.cfg.motion,
                                                       .retry_in = se.link.retry_at >= 0.0 ? se.link.retry_at - link_clock(m) : -1.0,
                                                       .attempt = se.link.attempts}));
    } else if (m.cfg.ssh_prod_guard && remote_env(m, r) == HostEnv::prod) {
        std::string who = (r.user.empty() ? "" : r.user + "@") + r.alias;
        if (const auto l = m.ssh.manager.links.find(r.alias); se.link.answered && l != m.ssh.manager.links.end() &&
            l->second.state == SshHost::Link::up && l->second.rtt_ms >= 0)
            who += " \u00B7 " + std::to_string(l->second.rtt_ms) + " ms";
        push_all(layers, remote_guard(c, "ssh.prod", b, {.who = std::move(who)}));
    }
}

void selection(std::vector<Node>& layers, const Ctx& c, const Model& m, const TermBox& b, bool above, float tail_h) {
    const Session& se = m.tab();
    const Config& cfg = m.cfg;
    if (cfg.sel_flash && m.time - se.copy_flash_at < 0.45 && se.grid)
        push_all(layers, copy_flash(c, b, se.grid->selection, 1.0f - static_cast<float>((m.time - se.copy_flash_at) / 0.45)));
    const std::int64_t top_abs = se.term->view_to_abs(0);
    const auto row_of = [&](std::int64_t abs) { return static_cast<float>(abs - top_abs) + (above ? 1.0f : 0.0f); };
    const auto si = se.term->selection_info();
    if (se.copy) {
        push_all(layers, copy_cursor(c, b, {.row = row_of(se.copy->row), .col = se.copy->col, .line = static_cast<int>(se.copy->row),
                                            .visual = static_cast<int>(se.copy->visual), .sel_lines = si.lines, .sel_chars = static_cast<int>(si.chars),
                                            .lift = tail_h}));
    }
    if (cfg.sel_toolbar && si.any && si.chars > 0 && !se.selecting && !se.copy && !se.term->alt_screen()) {
        const std::string text = si.lines == 1 ? se.term->selection_text() : std::string{};
        const bool openable = !text.empty() && text.find(' ') == std::string::npos &&
                              (text.find("://") != std::string::npos || text.rfind("www.", 0) == 0);   // a link: the system's opener
        const auto end_line = se.term->line(si.r1);
        int used = static_cast<int>(end_line.size());
        while (used > 0 && (end_line[static_cast<std::size_t>(used - 1)] == U' ' || end_line[static_cast<std::size_t>(used - 1)] == U'\0')) --used;
        Node chip = selection_chip(c, "sel", b, {.lines = si.lines, .chars = static_cast<int>(si.chars), .block = si.block, .openable = openable,
                                                 .c0 = si.c0, .c1 = si.c1, .row0 = row_of(si.r0), .row1 = row_of(si.r1), .end_used = used});
        if (chip.style().id != 0) layers.push_back(std::move(chip));   // off screen: an empty node
    }
}

/// Reading history: the live rows pinned below, the command's header on top,
/// a chip saying where you are. Returns the tail's height (things sit above it).
float history(std::vector<Node>& layers, const Ctx& c, const Model& m, const TermBox& b, const TermViewOptions& o) {
    const Session& se = m.tab();
    const Config& cfg = m.cfg;
    float tail_h = 0.0f;
    if (se.tail_t > 0.0f) {
        const int n = std::max(static_cast<int>(cfg.live_tail), 1);
        // The rows are cut ONLY when the screen changed, and never while the
        // program is mid-frame (DEC 2026): the last whole frame's rows stay.
        // They end at the bottom of what the screen shows, not at the cursor:
        // an inline TUI moves its cursor about its input box as it grows and
        // shrinks, and a tail that followed it jumped and flickered.
        const std::uint64_t key = se.term->epoch() * 64 + static_cast<std::uint64_t>(n);
        if (!se.tail_grid || (se.tail_key != key && !se.term->frame_held())) {
            se.tail_grid = std::make_shared<const TermGrid>(se.term->grid_at(se.term->live_bottom_abs() - n + 1, n));
            se.tail_key = key;
        }
        const TermGrid& tg = *se.tail_grid;
        auto tail = live_tail(c, "tail", b, {.grid = &tg, .theme = term_theme(m, se), .view = o, .rows = n, .ease = se.tail_t,
                                            .fresh = se.new_below}, &tail_h);
        if (!tail.empty())
            tail.front() = (node(std::move(tail.front())) | on_click([] { return App::Msg{App::ScrollLive{}}; })).build();
        push_all(layers, std::move(tail));
    }
    const bool back = se.scroll_d > 0.01f || se.term->scroll_offset() > 0;
    if (back && se.sticky_t > 0.0f)
        if (const auto cmd = sticky_of(m)) {
            const auto info = se.term->scroll_info();
            const std::int64_t out0 = cmd->output_row >= 0 ? cmd->output_row : cmd->prompt_row + 1;
            const std::int64_t out1 = cmd->finished && cmd->end_row > out0 ? cmd->end_row : static_cast<std::int64_t>(info.total);
            const std::int64_t span = std::max<std::int64_t>(out1 - out0, 1);
            const std::string time = !cmd->finished ? (cmd->start_ms > 0 ? pretty_ms(std::max<std::int64_t>(m.wall_ms - cmd->start_ms, 0)) : std::string{})
                                                    : (cmd->duration_ms > 0 ? pretty_ms(cmd->duration_ms) : std::string{});
            layers.push_back((node(sticky_command(c, "sticky", b,
                                                  {.line = se.term->command_text(*cmd), .cwd = short_path(m, cmd->cwd), .state = state_of(*cmd),
                                                   .exit_code = cmd->exit_code, .time = time,
                                                   .at = std::clamp<std::int64_t>(info.first - out0 + 1, 1, span), .span = span,
                                                   .ease = se.sticky_t, .marks = cfg.shell_marks}))
                              | on_click([prompt = cmd->prompt_row] {
                                    return App::Msg{App::ScrollToPrompt{prompt}};   // fly to its prompt
                                })).build());
        }
    if (back && !se.term->alt_screen()) {
        const auto info = se.term->scroll_info();
        const int pct = info.total > info.visible ? static_cast<int>(100.0 * info.first / (info.total - info.visible)) : 100;
        layers.push_back((node(history_chip(c, "tolive", b, {.rows_up = static_cast<int>(std::lround(se.scroll_d)), .percent = pct,
                                                            .fresh = se.new_below, .lift = tail_h}))
                          | on_click([] { return App::Msg{App::ScrollLive{}}; })).build());
    }
    return tail_h;
}

/// The minimap: the whole scrollback as a strip -- prompts, failures, search
/// hits -- and, hovering it, a peek at what is there.
void minimap(std::vector<Node>& layers, const Ctx& c, const Model& m, const TermBox& b, const TermViewOptions& o) {
    const Session& se = m.tab();
    if (!minimap_on(m)) return;
    const auto info = se.term->scroll_info();
    ScrollbackInfo sb{.total = info.total, .first = info.first, .visible = info.visible};
    const auto& cmds = se.term->commands();
    for (const auto& cmd : cmds)
        if (cmd.prompt_row >= 0 && cmd.ran)
            sb.marks.push_back({static_cast<int>(cmd.prompt_row),
                                cmd.finished && cmd.exit_code != 0 ? ScrollbackMark::Kind::error : ScrollbackMark::Kind::prompt});
    const std::int64_t current = se.term->search_current_row();
    for (const std::int64_t row : se.term->search_rows())
        sb.marks.push_back({static_cast<int>(row), row == current ? ScrollbackMark::Kind::current_match : ScrollbackMark::Kind::match});
    for (const auto& cmd : cmds) {   // command spans: a status stripe
        if (!cmd.ran || cmd.prompt_row < 0) continue;
        const int last = cmd.finished && cmd.end_row > cmd.prompt_row ? static_cast<int>(cmd.end_row) - 1 : info.total - 1;
        sb.spans.push_back({static_cast<int>(cmd.prompt_row), last,
                            !cmd.finished ? ScrollbackSpan::Kind::running
                            : cmd.exit_code != 0 ? ScrollbackSpan::Kind::error : ScrollbackSpan::Kind::ok});
    }
    const float hgt = m.size.y;
    const float rest = mm_rest(m.cfg);
    sb.rest_width = rest;
    sb.expanded = m.minimap.width > rest + 0.5f;
    sb.width = std::max(m.minimap.width, rest);
    sb.line_px = 2.0f;
    sb.text = m.cfg.minimap_text;
    sb.status = m.cfg.minimap_status;
    sb.prompts = m.cfg.minimap_prompts;
    sb.matches = m.cfg.minimap_matches;
    sb.shade = std::clamp(m.cfg.minimap_shade, 0.0f, 0.8f);
    sb.opacity = std::clamp(m.cfg.minimap_opacity, 0.3f, 1.0f);
    const float used = std::min(hgt, scrollback_scale(sb, hgt) * static_cast<float>(std::max(info.total, 1)));
    // (held: as it was when output last brought it up to date -- detail::pace_minimap)
    const Term::Map map = se.term->minimap_shown(scrollback_buckets(info.total, used, 2.0f), se.map_held);
    sb.buckets = map.buckets;
    sb.runs = map.runs;
    sb.runs_version = map.version;
    sb.lit_first = map.first;
    sb.lit_total = map.total;
    // the handlers need the scale alone, not a copy (two each) of every run of the map a frame
    const ScrollbackInfo scale{.total = sb.total, .first = sb.first, .visible = sb.visible};
    layers.push_back((node(scrollback_dock(c, "minimap", sb, m.size))
                      | on_press([scale, hgt](const Pressed& p) -> App::Msg {
                            return App::ScrollToLine{scrollback_pos_at(scale, p.local.y, hgt)};   // a jump: glide there
                        })
                      | on_drag([scale, hgt](const Dragged& d) -> App::Msg {
                            return App::ScrollToLine{scrollback_pos_at(scale, d.local.y, hgt), true};   // follow the pointer
                        })).build());

    if (m.minimap.peek_t <= 0.0f || m.minimap.hover_y < 0.0f || info.total <= 0) return;
    const std::int64_t line = std::clamp<std::int64_t>(static_cast<std::int64_t>(m.minimap.hover_y / hgt * static_cast<float>(info.total)),
                                                     0, info.total - 1);
    std::optional<Term::Command> at;
    for (const auto& cmd : cmds) {
        if (cmd.prompt_row < 0 || cmd.prompt_row > line) continue;
        const std::int64_t end = cmd.finished && cmd.end_row > cmd.prompt_row ? cmd.end_row : info.total;
        if (line < end) at = cmd;
    }
    constexpr int kRows = 7;
    const std::int64_t first = std::clamp<std::int64_t>(line - kRows / 2, 0, std::max<std::int64_t>(info.total - kRows, 0));
    const int pcols = std::min(se.term->cols(), 72);
    PeekProps pp{.grid = se.term->grid_at(first, kRows, pcols), .theme = term_theme(m, se), .view = o, .rows = kRows, .cols = pcols,
                 .line = line, .total = info.total, .hover_y = m.minimap.hover_y, .ease = m.minimap.peek_t};
    pp.grid.selection.push_back({static_cast<int>(line - first), 0, pcols});   // the hovered line, highlighted
    if (at && at->ran) {
        pp.command = se.term->command_text(*at);
        pp.state = state_of(*at);
        pp.exit_code = at->exit_code;
        pp.duration_ms = at->duration_ms;
    }
    push_all(layers, scrollback_peek(c, "peek", b, pp));
}

/// Inline pictures (kitty graphics, sixel, iTerm2), where toe says each
/// lands, in device pixels: under the cell backgrounds (kitty z <
/// INT32_MIN/2), between them and the text (z < 0), or over the text.
std::array<std::vector<Node>, 3> pictures_of(const Model& m, const Session& se, const TermBox& b, bool above) {
    std::array<std::vector<Node>, 3> pics;
    if (!se.term || se.pics.empty()) return pics;
    const float dpr = std::max(m.dpi, 0.5f);
    const auto close = [](float x, float y) { return std::fabs(x - y) < 0.01f; };
    for (const auto& p : se.term->pictures()) {
        const auto it = se.pics.find(p.image);
        if (it == se.pics.end() || p.src_w <= 0.0f || p.src_h <= 0.0f) continue;
        const float dw = static_cast<float>(p.width) / dpr, dh = static_cast<float>(p.height) / dpr;
        const float x = b.col_x(static_cast<float>(p.col)) + static_cast<float>(p.x) / dpr;
        const float y = b.row_y(static_cast<float>(p.row + (above ? 1 : 0))) + static_cast<float>(p.y) / dpr;
        const bool cropped = !close(p.src_x, 0) || !close(p.src_y, 0) || !close(p.src_w, static_cast<float>(p.img_w)) ||
                             !close(p.src_h, static_cast<float>(p.img_h));
        Node pic;
        if (!cropped) {
            pic = (image(it->second.tex) | size(dw, dh) | absolute(x, y)).build();
        } else {   // the whole image, scaled so the crop fills the box, the rest clipped away
            const float sx = dw / p.src_w, sy = dh / p.src_h;
            pic = (z(image(it->second.tex) | size(static_cast<float>(p.img_w) * sx, static_cast<float>(p.img_h) * sy)
                         | absolute(-p.src_x * sx, -p.src_y * sy))
                   | size(dw, dh) | clip | absolute(x, y)).build();
        }
        pics[static_cast<std::size_t>(std::clamp(p.layer, 0, 2))].push_back(std::move(pic));
    }
    return pics;
}

}  // namespace

const mayag::dsl::TermGrid& screen_grid(const Model& m, const Session& se) { return snapshot(m, se, false); }

Node terminal(const Ctx& c, const Model& m) {
    const Session& se = m.tab();
    const float frac = draw_frac(m);
    const bool above = frac > 0.001f;
    const TermGrid& grid = snapshot(m, se, above);
    TermViewOptions o = term_options(m, frac, above);
    const TermBox b = box_of(m, o);
    // The pointer, as kitty decides it: hand's own gestures first (a
    // selection being dragged: the I-beam; a link under it: the hand), then
    // whatever the program asked for (OSC 22: zero's "grabbing" while a tab
    // is dragged, "pointer" over its buttons), then the terminal's own --
    // an arrow over an app that took the mouse, the I-beam over text.
    const auto shape = se.selecting && se.sel_clicks > 0 && se.term->has_selection() ? mayag::CursorShape::text
                     : !se.hover_url.empty() ? mayag::CursorShape::pointer
                     : se.term->pointer_shape() ? *se.term->pointer_shape()
                     : se.term->mouse_reporting() && !se.term->mouse_passive() ? mayag::CursorShape::arrow : mayag::CursorShape::text;
    std::vector<Node> layers;
    const TermTheme th = term_theme(m, se);
    std::vector<Node> bleed;
    const TermViewOptions plain = o;   // the history's own views have no bars
    TermBox bars = b;   // where what lies on the text goes: on a bar's, in its middle
    if (!above) {
        EdgeBleed e = edge_bleed(m, se, grid, th, m.size, m.metrics.origin_x, m.metrics.origin_y);
        bleed = std::move(e.under);
        o.first_row_rise = e.rise;
        o.last_row_drop = e.drop;
        bars.rows = grid.rows;
        bars.first_shift = term_edge_shift(0.0f, grid.rows, e.rise, e.drop, std::max(m.dpi, 0.5f));
        bars.last_shift = term_edge_shift(static_cast<float>(grid.rows - 1), grid.rows, e.rise, e.drop, std::max(m.dpi, 0.5f));
    }
    auto pics = pictures_of(m, se, b, above);
    const auto shake = [&](Node&& n) {
        return m.cfg.bell_shake && se.bell_at >= 0.0 ? bell_shake(std::move(n), static_cast<float>(m.time - se.bell_at)) : std::move(n);
    };
    const auto pictures = [&](std::vector<Node>&& v) {   // clipped to the terminal: a picture scrolling off stays in it
        if (!v.empty()) layers.push_back((z(std::move(v)) | size(m.size.x, m.size.y) | clip).build());
    };
    float paper = own_paper(m, se, th) ? 1.0f : o.opacity;   // a program's own paper (OSC 11, ?5): drawn, solid
    if (!bleed.empty()) {   // under the grid -- and over the program's own paper, which then goes first
        if (own_paper(m, se, th)) {
            layers.push_back((box() | size(m.size.x, m.size.y) | bg(rgb(th.bg))).build());
            paper = o.opacity;
        }
        layers.push_back(shake((z(std::move(bleed)) | size(m.size.x, m.size.y) | clip).build()));
    }
    pictures(std::move(pics[0]));
    const bool split = !pics[1].empty();
    if (split) {   // the grid in two: its backgrounds, those pictures, then its text
        TermViewOptions ob = o;
        ob.layer = TermViewOptions::Layer::backgrounds;
        ob.opacity = paper;
        layers.push_back(shake((node(terminal_view(c, "term-bg", grid, th, ob)) | size(m.size.x, m.size.y)).build()));
        pictures(std::move(pics[1]));
    }
    TermViewOptions ot = o;
    ot.takes_typing = !modal_open(m);
    if (split) ot.layer = TermViewOptions::Layer::text;
    else ot.opacity = paper;
    layers.push_back(shake((node(terminal_view(c, "term", grid, th, ot)) | size(m.size.x, m.size.y) | cursor(shape)).build()));
    pictures(std::move(pics[2]));
    cursor_motion(layers, m);
    remote(layers, c, m, b);
    std::vector<Node> history_layers;
    const float tail_h = history(history_layers, c, m, b, plain);
    selection(layers, c, m, bars, above, tail_h);
    push_all(layers, std::move(history_layers));
    minimap(layers, c, m, b, plain);
    return (z(std::move(layers)) | size(m.size.x, m.size.y)).build();
}

/// Another pane of the tab: its screen as it is (no glide, no minimap, no
/// overlays -- those are the focused pane's), a hollow cursor where it
/// would type.
static Node other_pane(const Ctx& c, const Model& m, const Session& se, Vec2 room) {
    const Config& cfg = m.cfg;
    const TermGrid& grid = snapshot(m, se, false);
    // placed in its room by the same rule fit() places the focused pane by
    const GridPlace gp = grid_place(cfg, room, m.metrics.cell_w, m.metrics.cell_h, m.dpi,
                                    se.term ? se.term->cols() : 2, se.term ? se.term->rows() : 1, full_screen(se));
    TermViewOptions o{.font_size = m.font_size, .line_height = cfg.line_height, .cell_width = cfg.cell_width, .padding = cfg.padding,
                      .origin_x = gp.x, .origin_y = gp.y, .focused = false, .cursor_on = true, .dim_unfocused = 0.0f,
                      .marks = cfg.shell_marks, .opacity = 0.0f, .family = family_of(cfg)};
    o.ligatures = cfg.font_ligatures;
    o.text_blink_on = m.text_blink_on;
    if (m.fonts) o.font_key = m.fonts->generation();
    const TermTheme th = term_theme(m, se);
    const bool own = own_paper(m, se, th);
    EdgeBleed edges = edge_bleed(m, se, grid, th, room, gp.x, gp.y);
    std::vector<Node> bleed = std::move(edges.under);
    o.first_row_rise = edges.rise;
    o.last_row_drop = edges.drop;
    if (own && bleed.empty()) o.opacity = 1.0f;
    auto pics = pictures_of(m, se, TermBox{.size = room, .origin_x = gp.x, .origin_y = gp.y, .cell_w = m.metrics.cell_w, .cell_h = m.metrics.cell_h}, false);
    const std::string id = "pane." + std::to_string(se.sid.get());
    const auto grid_node = [&](std::string_view name, const TermViewOptions& as) {
        return (node(terminal_view(c, name, grid, th, as)) | size(room.x, room.y)).build();
    };
    if (bleed.empty() && std::ranges::all_of(pics, [](const auto& v) { return v.empty(); })) return grid_node(id, o);
    if (own && !bleed.empty()) bleed.insert(bleed.begin(), (box() | size(room.x, room.y) | bg(rgb(th.bg))).build());
    push_all(bleed, std::move(pics[0]));
    if (!pics[1].empty()) {   // the grid in two: its backgrounds, those pictures, then its text
        o.layer = TermViewOptions::Layer::backgrounds;
        bleed.push_back(grid_node(id + ".bg", o));
        push_all(bleed, std::move(pics[1]));
        o.layer = TermViewOptions::Layer::text;
        o.opacity = 0.0f;
    }
    bleed.push_back(grid_node(id, o));
    push_all(bleed, std::move(pics[2]));
    return (z(std::move(bleed)) | size(room.x, room.y) | clip).build();
}

namespace {

/// What a pane is called on a badge: your name for its tab, the program in
/// it, its title, else "shell".
std::string pane_label(const Session& se) {
    if (!se.name.empty()) return se.name;
    if (se.remote) return se.remote->alias;   // an ssh pane: the machine it is on
    if (const std::string& p = fg_process(se); !p.empty()) return p;
    if (!se.title.empty()) return cut_text(se.title, 28);
    return "shell";
}

/// A small card over a pane: a key in the accent, then what it does.
Node key_badge(const Ctx& c, const Model& m, std::string key, std::string what, float a, bool lead) {
    const Theme& t = c.theme;
    const auto accent = rgb(m.palette.ansi[4]), paper = rgb(m.palette.bg), ink = rgb(m.palette.fg);
    const float fs = t.type_at(t.font_size, Tier::small);
    auto k = (h(text_owned(std::move(key)) | font(fs * 1.15f) | semibold | fg(lead ? readable_on(accent).fade(a) : accent.fade(a)))
              | height(fs * 2.0f) | min_size(fs * 2.0f, 0.0f) | pad(0, fs * 0.55f) | center | radius(t.rounded(6.0f))
              | bg(lead ? accent.fade(a) : accent.fade(0.14f * a)));
    auto w = text_owned(std::move(what)) | font(fs) | fg(ink.fade(0.85f * a)) | ellipsis;
    return (h(std::move(k), std::move(w)) | gap(fs * 0.6f) | align(Align::center) | pad(fs * 0.35f, fs * 0.45f)
            | radius(t.rounded(9.0f)) | bg(mix(paper, ink, 0.07f).fade(0.94f * a)) | border(1.0f, mix(paper, ink, 0.2f).fade(a))
            | shadow(14.0f, colors::black.fade(0.28f * a), {0.0f, 4.0f})).build();
}

/// What sits over the panes while you move them: arrange mode's focus ring
/// and a card naming each pane, the grips that pick a pane up, and the drop
/// preview of a torn tab or a pane in hand.
std::vector<Node> pane_marks(const Ctx& c, const Model& m) {
    std::vector<Node> out;
    const Session& tab = m.tab();
    if (tab.page()) return out;
    const Theme& t = c.theme;
    const auto accent = rgb(m.palette.ansi[4]), danger = rgb(m.palette.ansi[1]);
    const auto paper = rgb(m.palette.bg), ink = rgb(m.palette.fg);
    const Rect whole{0.0f, 0.0f, m.area.x, m.area.y};
    const float rad = t.rounded(8.0f);
    const float fs = t.type_at(t.font_size, Tier::small);
    const PaneLayout l = pane_layout(tab, whole, m.dpi, true);
    const SessionId held = m.arrange.hold && m.arrange.hold->moving ? m.arrange.hold->sid : kNoSession;
    // ── arrange mode: every pane a card you can pick up ──
    if (const float a = m.arrange.t; a > 0.003f) {
        constexpr std::pair<Dir, const char*> arrows[] = {
            {Dir::left, "\u2190"}, {Dir::right, "\u2192"}, {Dir::up, "\u2191"}, {Dir::down, "\u2193"}};
        for (const auto& pb : l.panes) {
            const bool focused = pb.sid == tab.sid;
            const Rect r{pb.r.origin.x + 4.0f, pb.r.origin.y + 4.0f, pb.r.size.x - 8.0f, pb.r.size.y - 8.0f};
            if (r.size.x < 8.0f || r.size.y < 8.0f) continue;
            // the pane itself: a veil (the shell rests), and the cursor says it can be taken
            out.push_back((box() | size(r.size.x, r.size.y) | absolute(r.origin.x, r.origin.y) | radius(rad)
                           | bg(paper.fade((pb.sid == held ? 0.75f : focused ? 0.35f : 0.55f) * a))
                           | border(focused ? 2.0f : 1.0f, accent.fade((focused ? 0.95f : 0.35f) * a))
                           | shadow(10.0f, colors::black.fade(0.15f * a), {0.0f, 0.0f})
                           | cursor(m.arrange.hold ? mayag::CursorShape::grabbing : mayag::CursorShape::grab)).build());
            if (focused)
                out.push_back((box() | size(r.size.x + 6.0f, r.size.y + 6.0f) | absolute(r.origin.x - 3.0f, r.origin.y - 3.0f)
                               | radius(rad + 3.0f) | border(3.0f, accent.fade(0.18f * a))).build());
            const Session* se = m.session(pb.sid);
            if (!se || r.size.x < 110.0f || r.size.y < 56.0f) continue;
            // the card: its name, and what the mouse (or a key) does with it
            std::string how;
            if (pb.sid == held) how = "moving\u2026";
            else if (focused) how = l.panes.size() > 1 ? "selected \u00b7 drag to move \u00b7 the buttons below act on it" : "the buttons below split it";
            else {
                std::string keys;
                for (const auto& [d, glyph] : arrows)
                    if (neighbour(m, d) == pb.sid) keys += glyph;
                how = keys.empty() ? "click to select \u00b7 drag to move" : "click (or " + keys + ") to select \u00b7 drag to move";
            }
            const float cw = std::min(r.size.x - 24.0f, 360.0f);
            Node card = (v(text_owned(pane_label(*se)) | font(fs * 1.35f) | semibold | fg((focused ? accent : ink).fade(a)) | ellipsis,
                           text_owned(std::move(how)) | font(fs) | fg(ink.fade(0.6f * a)) | ellipsis)
                         | gap(fs * 0.35f) | align(Align::center) | pad(fs * 0.7f, fs * 1.1f) | radius(t.rounded(10.0f))
                         | bg(mix(paper, ink, 0.06f).fade(0.96f * a)) | border(1.0f, (focused ? accent : mix(paper, ink, 0.25f)).fade(0.8f * a))
                         | shadow(18.0f, colors::black.fade(0.3f * a), {0.0f, 5.0f}) | max_size(cw, fs * 6.0f)).build();
            const float ch = fs * 4.6f;
            out.push_back((node(std::move(card)) | absolute(r.origin.x + (r.size.x - cw) * 0.5f, r.origin.y + (r.size.y - ch) * 0.5f)
                           | width(cw) | align(Align::center)).build());
        }
    } else if (m.split() && m.cfg.pane_grips && !tab.zoomed) {
        // ── the grips: a small handle at the top middle of each pane ──
        for (const auto& pb : l.panes) {
            if (pb.r.size.x < 120.0f || pb.r.size.y < 48.0f) continue;
            const std::uint64_t id = grip_id(pb.sid);
            const bool hot = c.hovered(id) || pb.sid == held;
            const float w = hot ? 112.0f : 44.0f, gh = hot ? 14.0f : 8.0f;
            const float x = pb.r.origin.x + (pb.r.size.x - w) * 0.5f, y = pb.r.origin.y;
            Node inner = hot ? (h(text_owned("\u2807\u2807") | font(fs * 0.9f) | fg(readable_on(accent)),
                                  text_owned("drag to move") | font(fs * 0.85f) | semibold | fg(readable_on(accent)))
                                | gap(4.0f) | align(Align::center)).build()
                             : (box() | size(32.0f, 4.0f) | radius(2.0f) | bg(ink.fade(m.palette.light ? 0.4f : 0.34f))
                                | shadow(3.0f, colors::black.fade(0.25f), {0.0f, 1.0f})).build();
            out.push_back((node(std::move(inner)) | size(w, gh) | center | absolute(x, y) | radius(gh * 0.5f)
                           | bg(hot ? accent.fade(0.95f) : accent.fade(0.0f)) | cursor(mayag::CursorShape::grab)
                           | label("move this pane") | id_of_raw(id)).build());
        }
    }
    // ── the pane in hand, where it was: veiled, so the eye follows the drag ──
    if (held != kNoSession && m.arrange.t <= 0.003f)
        for (const auto& pb : l.panes)
            if (pb.sid == held)
                out.push_back((box() | size(pb.r.size.x, pb.r.size.y) | absolute(pb.r.origin.x, pb.r.origin.y)
                               | border(1.0f, accent.fade(0.5f))).build());
    // ── a torn tab or a pane in hand over a pane: the half it would take (all of it: a swap) ──
    const std::optional<Dock>* dock = m.strip.tear ? &m.strip.tear->dock : m.arrange.hold ? &m.arrange.hold->dock : nullptr;
    if (const float a = m.strip.dock_t; a > 0.003f && dock) {
        const bool room = !*dock || (*dock)->room;
        const bool swap = *dock && (*dock)->swap;
        const auto tone = room ? accent : danger;
        Rect r = m.strip.dock_shown;
        r = Rect{r.origin.x + 6.0f, r.origin.y + 6.0f, std::max(r.size.x - 12.0f, 0.0f), std::max(r.size.y - 12.0f, 0.0f)};
        out.push_back((box() | size(r.size.x, r.size.y) | absolute(r.origin.x, r.origin.y) | radius(rad + 2.0f)
                       | bg(tone.fade(0.16f * a)) | border(2.0f, tone.fade(0.9f * a))
                       | shadow(24.0f, tone.fade(0.25f * a), {0.0f, 0.0f})).build());
        const SessionId what_sid = m.strip.tear ? m.strip.tear->sid : m.arrange.hold->sid;
        if (const Session* se = m.session(what_sid); se && r.size.x > 120.0f && r.size.y > 50.0f) {
            const std::size_t n = m.strip.tear ? 1 + se->panes.size() : 1;
            std::string what = !room ? std::string{"no room here"} : swap ? "swap with this pane" : pane_label(*se);
            if (room && !swap && n > 1) what += "  +" + std::to_string(n - 1);
            Node b = key_badge(c, m, !room ? "\u2715" : swap ? "\u21c4" : "\u2913", std::move(what), a, true);
            // centred in the half (a measured guess: the badge sizes to its text)
            const float bw = std::min(r.size.x - 24.0f, 260.0f), bh = fs * 2.7f;
            out.push_back((h(std::move(b)) | size(bw, bh) | center | absolute(r.origin.x + (r.size.x - bw) * 0.5f, r.origin.y + (r.size.y - bh) * 0.5f)).build());
        }
    }
    return out;
}

}  // namespace

/// How much of itself a pane of a split tab shows: set back when another has the keys.
static float pane_fade(const Model& m, const Session& se) {
    float fade = 1.0f - std::clamp(m.cfg.pane_dim, 0.0f, 0.9f) * (1.0f - std::clamp(se.focus_t, 0.0f, 1.0f));
    // a pane in hand rests where it was, faded, so the eye follows the drag;
    // arrange mode sets the shells back behind their cards
    if (m.arrange.hold && m.arrange.hold->moving && m.arrange.hold->sid == se.sid) fade *= 0.35f;
    else if (m.arrange.t > 0.0f) fade *= 1.0f - (&se == &m.tab() ? 0.2f : 0.5f) * m.arrange.t;
    return fade;
}

static Node split_panes(const Ctx& c, const Model& m) {
    const Session& tab = m.tab();
    const Rect whole{0.0f, 0.0f, m.area.x, m.area.y};
    const PaneLayout shown = pane_layout(tab, whole, m.dpi, true);
    const PaneLayout sized = pane_layout(tab, whole, m.dpi, false);
    const auto room_of = [&](SessionId id) {
        for (const auto& p : sized.panes) if (p.sid == id) return p.r.size;
        return whole.size;
    };
    const Palette& p = m.palette;
    std::vector<Node> layers;
    for (const auto& box : shown.panes) {
        const Session* se = box.sid == tab.sid ? &tab : m.session(box.sid);
        if (!se || box.r.size.x < 1.0f || box.r.size.y < 1.0f) continue;
        // each pane drawn at its own size and shown through its room as it is
        // now: a new pane slides open over its final grid, never reflowing mid-slide
        Node inner = se == &tab ? terminal(c, m)
                                : other_pane(c, m, *se, room_of(box.sid));
        const float fade = pane_fade(m, *se);
        Node pane = (z(std::move(inner)) | size(box.r.size.x, box.r.size.y) | clip | absolute(box.r.origin.x, box.r.origin.y)).build();
        if (fade < 0.999f) pane = (node(std::move(pane)) | opacity(fade)).build();
        layers.push_back(std::move(pane));
    }
    // the dividers: a hairline, and the grip the pointer finds -- the line
    // warms to the accent under the pointer and while dragged, and a small
    // pill marks where to take it
    const auto ink = rgb(p.fg), accent = rgb(p.ansi[4]);
    for (std::size_t k = 0; k < shown.dividers.size(); ++k) {
        const Divider& d = shown.dividers[k];
        const std::uint64_t id = part_id("panes", k);
        const bool hot = c.hovered(id) || (m.pane_drag && m.pane_drag->path == d.path);
        const float g = kDividerGrab;
        const Rect line = d.across ? Rect{d.at - 0.5f, d.room.top(), 1.0f, d.room.size.y}
                                   : Rect{d.room.left(), d.at - 0.5f, d.room.size.x, 1.0f};
        const Rect hit = d.across ? Rect{d.at - g, d.room.top(), 2.0f * g, d.room.size.y}
                                  : Rect{d.room.left(), d.at - g, d.room.size.x, 2.0f * g};
        layers.push_back((box() | size(line.size.x, line.size.y) | absolute(line.origin.x, line.origin.y)
                          | bg(hot ? accent.fade(0.85f) : ink.fade(p.light ? 0.16f : 0.13f))).build());
        if (hot) {   // the grip: a short pill across the middle of the line, and a soft glow along it
            const float len = 28.0f, th = 4.0f;
            const Rect glow = d.across ? Rect{d.at - 1.5f, d.room.top(), 3.0f, d.room.size.y} : Rect{d.room.left(), d.at - 1.5f, d.room.size.x, 3.0f};
            layers.push_back((box() | size(glow.size.x, glow.size.y) | absolute(glow.origin.x, glow.origin.y) | bg(accent.fade(0.22f))).build());
            const Vec2 mid = d.across ? Vec2{d.at, d.room.top() + d.room.size.y * 0.5f} : Vec2{d.room.left() + d.room.size.x * 0.5f, d.at};
            const Vec2 sz = d.across ? Vec2{th, len} : Vec2{len, th};
            layers.push_back((box() | size(sz.x, sz.y) | absolute(mid.x - sz.x * 0.5f, mid.y - sz.y * 0.5f) | radius(th * 0.5f)
                              | bg(accent) | shadow(6.0f, accent.fade(0.45f), {0.0f, 0.0f})).build());
        }
        layers.push_back((box() | size(hit.size.x, hit.size.y) | absolute(hit.origin.x, hit.origin.y)
                          | cursor(d.across ? mayag::CursorShape::resize_h : mayag::CursorShape::resize_v)
                          | role(a11y::Role::separator) | label("resize panes") | id_of_raw(id)).build());
    }
    return (z(std::move(layers)) | size(m.area.x, m.area.y)).build();
}

Node panes(const Ctx& c, const Model& m) {
    Node base = m.split() ? split_panes(c, m) : terminal(c, m);
    std::vector<Node> marks = pane_marks(c, m);
    if (marks.empty()) return base;   // the everyday tree, untouched
    marks.insert(marks.begin(), std::move(base));
    return (z(std::move(marks)) | size(m.area.x, m.area.y)).build();
}

}  // namespace hand::view
