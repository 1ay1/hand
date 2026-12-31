#pragma once
// hand::screen -- a Term as it is drawn, wherever: this window, and the phone's
// app (hand-mobile, core/src/screen.hpp). The scheme with what the program set
// over it, its last whole frame, its pictures between the layers they belong
// to, and a full-screen program's surfaces run on to the edges of the room.
// What else lies over the cells is each app's own.

#include <hand/core/palette.hpp>
#include <hand/core/term.hpp>

#include <mayag/mayag.hpp>
#include <mayag/widget/terminal_view.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace hand::screen {

using namespace mayag;
using namespace mayag::dsl;

/// Where the cells are in the terminal's room, in logical px.
struct Place {
    Vec2  room{};
    float x = 0.0f, y = 0.0f, cell_w = 8.0f, cell_h = 16.0f, dpr = 1.0f;
};

// ── colours ─────────────────────────────────────────────────────────────

/// How colours are read, beside the scheme: as the settings have it.
struct Eyes {
    float contrast = 1.0f, faint = 0.6f;
    bool  distinguish = true;
    Eyes(float least = 1.0f, float faint_ = 0.6f, bool distinguish_ = true) : contrast(least), faint(faint_), distinguish(distinguish_) {}
};

/// The scheme, all of it: marks, matches, hints and links too. (Bold is bright
/// is settled per cell, by Term: the view lightens nothing itself.)
[[nodiscard]] inline TermTheme theme_of(const Palette& p, Eyes eyes) {
    TermTheme th{.fg = p.fg, .bg = p.bg, .cursor = p.cursor, .cursor_text = p.cursor_text_or_bg(), .selection_bg = p.selection,
                 .selection_fg = p.selection_fg == kNoColor ? 0u : p.selection_fg | 0x01000000u,
                 .min_contrast = eyes.contrast, .faint = eyes.faint, .distinguish = eyes.distinguish ? 3.0f : 0.0f};
    th.mark_prompt = p.ansi[8]; th.mark_ok = p.ansi[2]; th.mark_error = p.ansi[1]; th.mark_running = p.ansi[4];
    th.match_bg = p.selection; th.match_current_bg = p.ansi[3]; th.match_current_fg = p.bg;
    th.hint_bg = p.ansi[3]; th.hint_fg = p.bg; th.link = p.ansi[6];
    return th;
}
/// ...under what the program in `t` set over it (OSC 10/11/12/17/19), the screen reversed if it asked (DECSCNM).
[[nodiscard]] inline TermTheme theme_of(const Palette& p, Eyes eyes, const Term& t) {
    TermTheme th = theme_of(p, eyes);
    const Term::Overrides o = t.overrides();
    if (!o.any()) return th;
    const bool follows = p.cursor_text == kNoColor;
    if (o.fg) th.fg = *o.fg;
    if (o.bg) { th.bg = *o.bg; if (follows) th.cursor_text = *o.bg; }
    if (o.cursor) th.cursor = *o.cursor;
    if (o.selection) th.selection_bg = th.match_bg = *o.selection;
    if (o.selection_fg) th.selection_fg = *o.selection_fg | 0x01000000u;
    if (o.reverse) { std::swap(th.fg, th.bg); if (follows) th.cursor_text = th.bg; }   // xterm: the default colours trade places, and the cursor's text with them
    return th;
}

// ── the grid ────────────────────────────────────────────────────────────

/// The grid to draw: `grid`, made anew when the screen or what is on it changed
/// (`key` says what it was made from, 0: make it), its unchanged rows going over
/// to the new one. `live`: it shows the screen as it is, not scrolled back.
/// `shape`: the user's, over the program's. `salt`: what else `more(grid)` puts
/// on it was made from.
template <class More>
const TermGrid& grid_of(std::shared_ptr<TermGrid>& grid, std::uint64_t& key, bool& live, const Term& t, bool above, std::optional<TermCursorShape> shape,
                        std::string_view preedit, std::uint64_t salt, More&& more) {
    // DEC 2026: the program is mid-frame (a multiplexer's bar, an inline TUI's
    // repaint). The last whole frame stays until it closes, as kitty has it:
    // never a bar half erased or rows half rewritten. Scrolled back, the live
    // rows are not what is on screen: follow the scroll as ever.
    if (!above && grid && live && t.frame_held() && t.scroll_offset() == 0) return *grid;
    std::uint64_t now = ((t.epoch() * 8 + (shape ? static_cast<std::uint64_t>(*shape) + 1 : 7)) * 2 + (above ? 1 : 0)) ^ salt;
    if (!preedit.empty()) now ^= std::hash<std::string_view>{}(preedit) * 131 + 0x51ED;
    if (grid && key == now) return *grid;
    // (unless something else still holds it)
    std::shared_ptr<TermGrid> last = std::move(grid);
    TermGrid g = t.snapshot(above, last && last.use_count() == 1 ? last.get() : nullptr);
    if (shape) g.cursor_shape = *shape;
    g.preedit = preedit;
    more(g);
    grid = std::make_shared<TermGrid>(std::move(g));
    key = now;
    live = t.scroll_offset() == 0 && !above;
    return *grid;
}

// ── pictures ────────────────────────────────────────────────────────────

/// Inline pictures (kitty graphics, sixel, iTerm2), where toe says each lands,
/// by layer: under the cells' grounds (kitty z < INT32_MIN/2), between them and
/// the text (z < 0), over the text. `texture(image)`: its number, 0: none yet.
template <class F>
[[nodiscard]] std::array<std::vector<Node>, 3> pictures(const Term& t, F&& texture, const Place& at, bool above, float y_offset) {
    std::array<std::vector<Node>, 3> out;
    const auto close = [](float a, float b) { return std::fabs(a - b) < 0.01f; };
    for (const auto& p : t.pictures()) {
        const std::uint32_t tex = texture(p.image);
        if (tex == 0 || p.src_w <= 0.0f || p.src_h <= 0.0f) continue;
        const float w = static_cast<float>(p.width) / at.dpr, h = static_cast<float>(p.height) / at.dpr;
        const float x = at.x + static_cast<float>(p.col) * at.cell_w + static_cast<float>(p.x) / at.dpr;
        const float y = at.y + y_offset + static_cast<float>(p.row + (above ? 1 : 0)) * at.cell_h + static_cast<float>(p.y) / at.dpr;
        const bool whole = close(p.src_x, 0) && close(p.src_y, 0) && close(p.src_w, static_cast<float>(p.img_w)) && close(p.src_h, static_cast<float>(p.img_h));
        Node pic;
        if (whole) pic = (image(tex) | size(w, h) | absolute(x, y)).build();
        else {   // all of it, scaled so that the part fills the box, the rest cut off
            const float sx = w / p.src_w, sy = h / p.src_h;
            pic = (z(image(tex) | size(static_cast<float>(p.img_w) * sx, static_cast<float>(p.img_h) * sy) | absolute(-p.src_x * sx, -p.src_y * sy))
                   | size(w, h) | clip | absolute(x, y)).build();
        }
        out[static_cast<std::size_t>(std::clamp(p.layer, 0, 2))].push_back(std::move(pic));
    }
    return out;
}

// ── to the edges ────────────────────────────────────────────────────────

/// A full-screen program's surfaces, run on from the grid's edge cells to the
/// edges of its room (Ghostty's window-padding-color). A grid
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
struct Edges {
    std::vector<Node> under;
    float rise = 0.0f, drop = 0.0f;   ///< TermViewOptions::first_row_rise, last_row_drop
};
[[nodiscard]] inline Edges edges(const TermGrid& g, const TermTheme& th, const Place& at) {
    Edges out;
    const int rows = std::min(g.rows, static_cast<int>(g.lines.size()));
    if (rows <= 0 || g.cols <= 0) return out;
    const auto snap = [&](float v) { return std::round(v * at.dpr) / at.dpr; };   // where terminal_view snaps them
    const float ox = snap(at.x), oy = snap(at.y), cw = at.cell_w, ch = at.cell_h;
    const float right = ox + static_cast<float>(g.cols) * cw, bottom = oy + static_cast<float>(rows) * ch;
    const auto rect = [&](float x0, float y0, float x1, float y1, std::uint32_t c) {
        if (x1 > x0 && y1 > y0) out.under.push_back((box() | size(x1 - x0, y1 - y0) | bg(rgb_of(c)) | absolute(x0, y0)).build());
    };
    using Colour = std::optional<std::uint32_t>;
    const auto ground = [&](int r, int c) -> Colour {   // none: the paper
        const auto& cells = g.lines[static_cast<std::size_t>(r)].cells;
        if (c < 0 || static_cast<std::size_t>(c) >= cells.size()) return {};
        const TermCell& cell = cells[static_cast<std::size_t>(c)];
        if ((cell.flags & term_attr::inverse) != 0) return cell.default_fg ? th.fg : cell.fg;
        return cell.default_bg ? Colour{} : Colour{cell.bg};
    };
    constexpr int kSurface = 3;
    const auto surface = [&](int r, bool left) -> Colour {
        const auto cell = [&](int k) { return ground(r, left ? k : g.cols - 1 - k); };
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
    std::array<std::vector<Colour>, 2> side;
    for (int r = 0; r < rows; ++r) { side[0].push_back(surface(r, true)); side[1].push_back(surface(r, false)); }
    // the page: the surface most rows have at their edges
    std::vector<std::pair<Colour, int>> votes;
    for (const auto& s : side)
        for (const Colour& c : s) {
            const auto it = std::ranges::find(votes, c, &std::pair<Colour, int>::first);
            if (it == votes.end()) votes.emplace_back(c, 1); else ++it->second;
        }
    const Colour page = std::ranges::max_element(votes, {}, &std::pair<Colour, int>::second)->first;
    struct Edge { bool whole = true, bar = false; };
    const auto edge = [&](int r, int next) {
        Edge e;
        int as_page = 0, as_next = 0;
        for (int c = 0; c < g.cols; ++c) {
            const Colour k = ground(r, c);
            if (!k) { e.whole = false; break; }
            as_page += k == page ? 1 : 0;
            as_next += rows > 1 && k == ground(next, c) ? 1 : 0;
        }
        const auto end = [&](const std::vector<Colour>& s) { const Colour k = s[static_cast<std::size_t>(r)]; return k && k != page && rows > 1 && k != s[static_cast<std::size_t>(next)]; };
        e.bar = e.whole ? as_page * 2 < g.cols && as_next * 2 < g.cols : end(side[0]) && end(side[1]);
        return e;
    };
    const int last = rows - 1;
    const Edge up = edge(0, 1), down = edge(last, last - 1);
    for (const auto& [r, e] : {std::pair{0, up}, std::pair{last, down}})
        if (e.bar) { side[0][static_cast<std::size_t>(r)] = ground(r, 0); side[1][static_cast<std::size_t>(r)] = ground(r, g.cols - 1); }
    for (const bool left : {true, false}) {
        const auto& s = side[left ? 0 : 1];
        for (int r = 0; r < rows;) {   // (equal neighbours are one box: no seams)
            const Colour c = s[static_cast<std::size_t>(r)];
            int e = r + 1;
            while (e < rows && s[static_cast<std::size_t>(e)] == c) ++e;
            if (c) {
                const float y0 = r == 0 && (up.whole || up.bar) ? 0.0f : oy + static_cast<float>(r) * ch;
                const float y1 = e == rows && (down.whole || down.bar) ? at.room.y : oy + static_cast<float>(e) * ch;
                if (left) rect(0.0f, y0, ox, y1, *c); else rect(right, y0, at.room.x, y1, *c);
            }
            r = e;
        }
    }
    const auto across = [&](int r, int next, float y0, float y1) {   // a row of the page: its colour, and what goes on through it
        const auto below = [&](int c) -> Colour { const Colour k = ground(r, c); return !page || k == page || (rows > 1 && k == ground(next, c)) ? k : page; };
        for (int c = 0; c < g.cols;) {
            const Colour k = below(c);
            int e = c + 1;
            while (e < g.cols && below(e) == k) ++e;
            if (k) rect(ox + static_cast<float>(c) * cw, y0, ox + static_cast<float>(e) * cw, y1, *k);
            c = e;
        }
    };
    if (up.bar) out.rise = oy; else if (up.whole) across(0, 1, 0.0f, oy);
    if (down.bar) out.drop = std::max(at.room.y - bottom, 0.0f); else if (down.whole) across(last, last - 1, bottom, at.room.y);
    return out;
}

}  // namespace hand::screen
