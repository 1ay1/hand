// hand::view — the terminal and everything drawn over its cells.
//
//   z
//   ├── terminal_view            the grid (cached snapshot), the cursor + its trail
//   ├── cursor particles         (cursor_fx)
//   ├── copy_flash, copy_cursor, selection_chip
//   ├── live_tail, sticky_command, history_chip   (reading the scrollback)
//   └── scrollback_bar + scrollback_peek          (the minimap)

#include "view.hpp"

#include <mayag/widget/scrollback_bar.hpp>
#include <mayag/widget/terminal/history.hpp>
#include <mayag/widget/terminal/overlays.hpp>
#include <mayag/widget/terminal_view.hpp>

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
        auto g = se.term->snapshot(above);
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
        se.grid = std::make_shared<const TermGrid>(std::move(g));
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
                      .origin_x = m.metrics.origin_x,   // centred by fit(): equal gaps both sides
                      .focused = m.focused,
                      .cursor_on = cfg.blink_style != BlinkStyle::hard ? true : cursor_lit(m),
                      .dim_unfocused = m.focused ? 0.0f : cfg.dim_unfocused, .bell = bell, .marks = cfg.shell_marks,
                      .opacity = 0.0f, .family = family_of(cfg)};   // the window clear is the paper
    if (cfg.cursor_anim != CursorAnim::none && cfg.cursor_anim != CursorAnim::smear && se.cur_known) {
        const auto cur = se.term->cursor();
        o.cursor_dx = se.cur_x - static_cast<float>(cur.col);
        o.cursor_dy = se.cur_y - static_cast<float>(cur.row);
    }
    if (se.trail.moving && se.trail.opacity > 0.0f && !above) {   // kitty's trail, mid-flight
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
    const auto rows = se.term->search_rows();
    for (std::size_t i = 0; i < rows.size(); ++i)
        sb.marks.push_back({static_cast<int>(rows[i]), i + 1 == se.term->search_current() ? ScrollbackMark::Kind::current_match
                                                                                         : ScrollbackMark::Kind::match});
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
    sb.buckets = scrollback_buckets(info.total, used, 2.0f);
    sb.runs = se.term->minimap(sb.buckets);
    sb.runs_version = se.term->minimap_version();
    layers.push_back((node(scrollback_dock(c, "minimap", sb, m.size))
                      | on_press([sb, hgt](const Pressed& p) -> App::Msg {
                            return App::ScrollToLine{scrollback_pos_at(sb, p.local.y, hgt)};   // a jump: glide there
                        })
                      | on_drag([sb, hgt](const Dragged& d) -> App::Msg {
                            return App::ScrollToLine{scrollback_pos_at(sb, d.local.y, hgt), true};   // follow the pointer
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

}  // namespace

Node terminal(const Ctx& c, const Model& m) {
    const Session& se = m.tab();
    const float frac = draw_frac(m);
    const bool above = frac > 0.001f;
    const TermGrid& grid = snapshot(m, se, above);
    const TermViewOptions o = term_options(m, frac, above);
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
    // Inline pictures (kitty graphics, sixel, iTerm2), where toe says each
    // lands, in device pixels: under the cell backgrounds (kitty z <
    // INT32_MIN/2), between them and the text (z < 0), or over the text.
    std::vector<Node> pics[3];
    if (se.term && !se.pics.empty()) {
        const float dpr = std::max(m.dpi, 0.5f);
        const auto close = [](float a, float b) { return std::fabs(a - b) < 0.01f; };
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
            pics[std::clamp(p.layer, 0, 2)].push_back(std::move(pic));
        }
    }
    const auto shake = [&](Node&& n) {
        return m.cfg.bell_shake && se.bell_at >= 0.0 ? bell_shake(std::move(n), static_cast<float>(m.time - se.bell_at)) : std::move(n);
    };
    const auto pictures = [&](std::vector<Node>&& v) {   // clipped to the terminal: a picture scrolling off stays in it
        if (!v.empty()) layers.push_back((z(std::move(v)) | size(m.size.x, m.size.y) | clip).build());
    };
    pictures(std::move(pics[0]));
    const bool split = !pics[1].empty();
    const TermTheme th = term_theme(m, se);
    const float paper = own_paper(m, se, th) ? 1.0f : o.opacity;   // a program's own paper (OSC 11, ?5): drawn, solid
    if (split) {   // the grid in two: its backgrounds, those pictures, then its text
        TermViewOptions ob = o;
        ob.layer = TermViewOptions::Layer::backgrounds;
        ob.opacity = paper;
        layers.push_back(shake((node(terminal_view(c, "term-bg", grid, th, ob)) | size(m.size.x, m.size.y)).build()));
        pictures(std::move(pics[1]));
    }
    TermViewOptions ot = o;
    if (split) ot.layer = TermViewOptions::Layer::text;
    else ot.opacity = paper;
    layers.push_back(shake((node(terminal_view(c, "term", grid, th, ot)) | size(m.size.x, m.size.y) | cursor(shape)).build()));
    pictures(std::move(pics[2]));
    cursor_motion(layers, m);
    std::vector<Node> history_layers;
    const float tail_h = history(history_layers, c, m, b, o);
    selection(layers, c, m, b, above, tail_h);
    push_all(layers, std::move(history_layers));
    minimap(layers, c, m, b, o);
    return (z(std::move(layers)) | size(m.size.x, m.size.y)).build();
}

/// Another pane of the tab: its screen as it is (no glide, no minimap, no
/// overlays -- those are the focused pane's), a hollow cursor where it
/// would type.
static Node other_pane(const Ctx& c, const Model& m, const Session& se, Vec2 room) {
    const Config& cfg = m.cfg;
    const TermGrid& grid = snapshot(m, se, false);
    // centred in its room, as fit() centres the focused pane
    const float strip = mm_reserve(cfg);
    const float side_gap = cfg.padding + (cfg.shell_marks ? 10.0f : 0.0f);
    const float avail = std::max(room.x - strip - 2.0f * side_gap, m.metrics.cell_w);
    const int cols = se.term ? se.term->cols() : 2;
    const float ox = side_gap + std::round((avail - static_cast<float>(cols) * m.metrics.cell_w) * 0.5f * m.dpi) / m.dpi;
    TermViewOptions o{.font_size = m.font_size, .line_height = cfg.line_height, .cell_width = cfg.cell_width, .padding = cfg.padding,
                      .origin_x = ox, .focused = false, .cursor_on = true, .dim_unfocused = 0.0f,
                      .marks = cfg.shell_marks, .opacity = 0.0f, .family = family_of(cfg)};
    o.ligatures = cfg.font_ligatures;
    o.text_blink_on = m.text_blink_on;
    if (m.fonts) o.font_key = m.fonts->generation();
    const TermTheme th = term_theme(m, se);
    if (own_paper(m, se, th)) o.opacity = 1.0f;
    return (node(terminal_view(c, "pane." + std::to_string(se.sid.get()), grid, th, o)) | size(room.x, room.y)).build();
}

Node panes(const Ctx& c, const Model& m) {
    if (!m.split()) return terminal(c, m);
    const Session& tab = m.tab();
    const Rect whole{0.0f, 0.0f, m.area.x, m.area.y};
    const PaneLayout shown = pane_layout(tab, whole, m.dpi, true);
    const PaneLayout sized = pane_layout(tab, whole, m.dpi, false);
    const auto room_of = [&](SessionId id) {
        for (const auto& p : sized.panes) if (p.sid == id) return p.r.size;
        return whole.size;
    };
    const Palette& p = m.palette;
    const float dim = std::clamp(m.cfg.pane_dim, 0.0f, 0.9f);
    std::vector<Node> layers;
    for (const auto& box : shown.panes) {
        const Session* se = box.sid == tab.sid ? &tab : m.session(box.sid);
        if (!se || box.r.size.x < 1.0f || box.r.size.y < 1.0f) continue;
        // each pane drawn at its own size and shown through its room as it is
        // now: a new pane slides open over its final grid, never reflowing mid-slide
        Node inner = se == &tab ? terminal(c, m) : other_pane(c, m, *se, room_of(box.sid));
        const float fade = 1.0f - dim * (1.0f - std::clamp(se->focus_t, 0.0f, 1.0f));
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

}  // namespace hand::view
