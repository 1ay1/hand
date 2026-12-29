// hand::cli::checks — visual settings, checked on actual pixels.

#include "suites.hpp"
#include "../../app/detail.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace hand::cli::checks {

using namespace mayag;

void visual_settings([[maybe_unused]] Runtime& rt, [[maybe_unused]] Vec2 size, Check& ok) {
    // ── the visual settings, checked on actual PIXELS ────────────────────
    using E = mayag::Edit<hand::App::Model>;
    rt.window().resize(size);   // selftest halved it: run alone, no suite before put it back
    rt.tick();
    const auto px_at = [&](float x, float y) {
        rt.tick();
        const auto px = rt.window().read_pixels();
        const int W = static_cast<int>(rt.window().size().x * rt.window().dpi_scale());
        const auto i = (static_cast<std::size_t>(y) * static_cast<std::size_t>(W) + static_cast<std::size_t>(x)) * 4;
        return std::array<int, 4>{px[i], px[i + 1], px[i + 2], px[i + 3]};
    };
    // bare paper, bottom-right -- left of the minimap's strip, which is chrome
    // (it is neither dimmed nor flashed, by design)
    const float bx = size.x - 4.0f - hand::detail::minimap_w(rt.model()) - 4.0f, by = size.y - 4.0f;
    const auto opaque = px_at(bx, by);
    rt.send(hand::App::Msg{E{[](hand::App::Model& m) { m.cfg.opacity = 0.5f; }}});
    const auto half = px_at(bx, by);
    std::printf("    alpha: opaque=%d  opacity 0.5=%d\n", opaque[3], half[3]);
    ok(opaque[3] == 255 && half[3] > 110 && half[3] < 145, "window.opacity reaches the pixels (alpha ~50%)");
    rt.send(hand::App::Msg{E{[](hand::App::Model& m) { m.cfg.opacity = 1.0f; m.cfg.dim_unfocused = 0.6f; }}});
    const auto lit = px_at(bx, by);
    rt.send(hand::App::Msg{E{[](hand::App::Model& m) { m.focused = false; }}});
    const auto dim = px_at(bx, by);
    ok(dim[0] + dim[1] + dim[2] < lit[0] + lit[1] + lit[2], "colors.dim_unfocused darkens an unfocused window");
    rt.send(hand::App::Msg{E{[](hand::App::Model& m) { m.focused = true; m.cfg.dim_unfocused = 0.0f; }}});
    rt.send(hand::App::Msg{hand::App::Output{std::string{"\a"}}});
    const auto flash = px_at(bx, by);
    ok(flash[0] + flash[1] + flash[2] > lit[0] + lit[1] + lit[2], "bell.visual flashes the screen on BEL");
    rt.send(hand::App::Msg{E{[](hand::App::Model& m) { m.cfg.visual_bell = false; m.tab().bell_at = -1.0; }}});
    rt.send(hand::App::Msg{hand::App::Output{std::string{"\a"}}});
    const auto quiet = px_at(bx, by);
    ok(quiet == lit, "and stays dark with it off");
    rt.send(hand::App::Msg{E{[](hand::App::Model& m) { m.cfg.visual_bell = true; }}});

    {   // window.look: one choice sets the glass; the pixels and the compositor both get it
        const float sx = size.x * 0.5f, sy = hand::detail::term_top(rt.model()) + 6.0f;   // bare paper near the top
        const float tx = size.x * 0.5f, ty = 2.0f;                                         // the tab strip
        const auto top0 = px_at(sx, sy), strip0 = px_at(tx, ty), edge0 = px_at(bx, size.y - 0.5f);
        rt.send(hand::App::Msg{E{[](hand::App::Model& m) { m.cfg.set_look(1); }}});   // glass
        const auto& g = rt.model().cfg;
        ok(g.look() == 1 && g.opacity < 1.0f && g.blur > 0.0f && g.sheen > 0.0f, "window.look glass sets opacity, blur and sheen at once");
        const Theme th = hand::App::theme(rt.model());
        ok(th.window_blur == g.blur && th.window_radius == g.window_radius() && (g.decorations || th.window_radius > 0.0f),
           "...and hands the blur and the window's round corners to the compositor");
        const auto top1 = px_at(sx, sy), strip1 = px_at(tx, ty), edge1 = px_at(bx, size.y - 0.5f);
        std::printf("    glass: paper %d,%d,%d,%d -> %d,%d,%d,%d  strip alpha %d -> %d  rim %d -> %d\n", top0[0], top0[1], top0[2], top0[3],
                    top1[0], top1[1], top1[2], top1[3], strip0[3], strip1[3], edge0[0] + edge0[1] + edge0[2], edge1[0] + edge1[1] + edge1[2]);
        ok(top1[3] < 250 && strip1[3] < 250 && strip1[3] > top1[3], "the paper and the strip are glass, the strip a little denser");
        // un-premultiplied: the sheen lifts the paper's own colour near the top
        const auto lum = [](const std::array<int, 4>& p) { return p[3] > 0 ? (p[0] + p[1] + p[2]) * 255 / p[3] : 0; };
        ok(lum(top1) > lum(top0), "window.sheen lights the top of the window");
        rt.send(hand::App::Msg{E{[](hand::App::Model& m) { m.cfg.opacity = 0.84f; }}});
        ok(rt.model().cfg.look() == 4, "...and tuning any of the three reads back as custom");
        rt.send(hand::App::Msg{E{[](hand::App::Model& m) { m.cfg.set_look(0); }}});   // solid
        const auto top2 = px_at(sx, sy);
        ok(rt.model().cfg.opacity == 1.0f && rt.model().cfg.blur == 0.0f && top2 == top0, "solid puts every pixel back");
    }

    {   // colors.min_contrast: a pale yellow on white is lifted to readable,
        // keeping its hue; off, the pixels are the program's own
        const auto darkest = [&]() {   // the darkest pixel in the text's own row (not the tab strip's text above it)
            rt.tick();
            const auto px = rt.window().read_pixels();
            const float s = rt.window().dpi_scale();
            const int W = static_cast<int>(rt.window().size().x * s);
            const auto& mm = rt.model();
            const int y0 = static_cast<int>((hand::detail::term_top(mm) + mm.metrics.origin_y) * s);
            const int y1 = y0 + static_cast<int>(mm.metrics.cell_h * s);
            const int x0 = static_cast<int>(mm.metrics.origin_x * s);
            const int x1 = x0 + static_cast<int>(20.0f * mm.metrics.cell_w * s);
            int best = 255 * 3;
            for (int y = y0; y < y1; ++y)
                for (int x = x0; x < x1 && x < W; ++x) {
                    const auto i = (static_cast<std::size_t>(y) * static_cast<std::size_t>(W) + static_cast<std::size_t>(x)) * 4;
                    best = std::min(best, px[i] + px[i + 1] + px[i + 2]);
                }
            return best;
        };
        rt.send(hand::App::Msg{E{[](hand::App::Model& m) { m.palette.bg = 0xFAFAFA; m.palette.fg = 0x383A42; }}});
        // the cursor hidden as a program hides it (DECTCEM), so only text is measured
        rt.send(hand::App::Msg{hand::App::Output{std::string{"\x1b[?25l\x1b[2J\x1b[H\x1b[38;2;240;220;130mMMMMMMMMMMMMMMMMMMMM\x1b[0m"}}});
        const int off = darkest();
        rt.send(hand::App::Msg{E{[](hand::App::Model& m) { m.cfg.min_contrast = 4.5f; }}});
        const int on = darkest();
        std::printf("    min_contrast: darkest text pixel off=%d  4.5:1=%d (of 765)\n", off, on);
        ok(on < off - 150, "colors.min_contrast darkens pale text on a light background");
        rt.send(hand::App::Msg{E{[](hand::App::Model& m) { m.cfg.min_contrast = 1.0f; }}});
        ok(darkest() == off, "...and off, the program's colour is drawn exactly");
        rt.send(hand::App::Msg{E{[](hand::App::Model& m) { m.palette = hand::palette_of(m.cfg); }}});
        rt.send(hand::App::Msg{hand::App::Output{std::string{"\x1b[?25h"}}});
    }

    {   // colors.distinguish: a palette grey label on a chip of the same grey (rockbottom's native
        // theme chips) is lifted to readable; a true-colour pair the program chose is drawn as chosen
        const auto spread = [&]() {   // brightest minus darkest pixel over the text's own 20 cells: 0 = nothing to read
            rt.tick();
            const auto px = rt.window().read_pixels();
            const float s = rt.window().dpi_scale();
            const int W = static_cast<int>(rt.window().size().x * s);
            const auto& mm = rt.model();
            const int y0 = static_cast<int>((hand::detail::term_top(mm) + mm.metrics.origin_y) * s);
            const int y1 = y0 + static_cast<int>(mm.metrics.cell_h * s);
            const int x0 = static_cast<int>(mm.metrics.origin_x * s);
            const int x1 = x0 + static_cast<int>(20.0f * mm.metrics.cell_w * s);
            int lo = 255 * 3, hi = 0;
            for (int y = y0; y < y1; ++y)
                for (int x = x0; x < x1 && x < W; ++x) {
                    const auto i = (static_cast<std::size_t>(y) * static_cast<std::size_t>(W) + static_cast<std::size_t>(x)) * 4;
                    lo = std::min(lo, px[i] + px[i + 1] + px[i + 2]);
                    hi = std::max(hi, px[i] + px[i + 1] + px[i + 2]);
                }
            return hi - lo;
        };
        const auto show = [&](const char* sgr) {
            rt.send(hand::App::Msg{hand::App::Output{std::string{"\x1b[?25l\x1b[2J\x1b[H"} + sgr + "MMMMMMMMMMMMMMMMMMMM\x1b[0m"}});
        };
        const auto set = [&](bool on) { rt.send(hand::App::Msg{E{[on](hand::App::Model& m) { m.cfg.distinguish = on; }}}); };
        set(false);
        show("\x1b[37;47m");
        const int off = spread();
        set(true);
        const int on = spread();
        std::printf("    distinguish: white on white (one slot as both), ink spread off=%d on=%d (of 765)\n", off, on);
        ok(off < 20 && on > 120, "colors.distinguish: text in the same palette slot as its ground is lifted to readable");
        show("\x1b[38;2;80;80;80;48;2;80;80;80m");
        ok(spread() < 10, "...a true-colour pair is the program's: drawn as chosen");
        rt.send(hand::App::Msg{hand::App::Output{std::string{"\x1b[?25l\x1b[2J\x1b[H\x1b[37;47m"} +
                                                 "\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2588" +
                                                 "\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2588\x1b[0m"}});
        ok(spread() < 10, "...and a block drawn in the ground's own colour stays a seamless groove");
        // faint: dims toward its own ground, and colors.faint says how far
        show("\x1b[2m");
        const int f6 = spread();
        rt.send(hand::App::Msg{E{[](hand::App::Model& m) { m.cfg.faint = 0.3f; }}});
        const int f3 = spread();
        rt.send(hand::App::Msg{E{[](hand::App::Model& m) { m.cfg.faint = 0.6f; }}});
        std::printf("    faint: ink spread 60%%=%d 30%%=%d\n", f6, f3);
        ok(f3 < f6 && f3 > 20, "colors.faint: less of faint text shows at 30% than 60%, still there");
        rt.send(hand::App::Msg{hand::App::Output{std::string{"\x1b[0m\x1b[2J\x1b[H\x1b[?25h"}}});
    }

    {   // colors.bold_is_bright is for the 8 ANSI colours: a true colour (a program's own gradient, a thinking
        // animation that flips bold between neighbours) is drawn exactly, bold or not
        const auto brightest = [&](std::string_view sgr) {
            rt.send(hand::App::Msg{hand::App::Output{std::string{"\x1b[?25l\x1b[2J\x1b[H"} + std::string{sgr} + "MMMMMMMMMMMMMMMMMMMM\x1b[0m"}});
            rt.tick();
            const auto px = rt.window().read_pixels();
            const float s = rt.window().dpi_scale();
            const int W = static_cast<int>(rt.window().size().x * s);
            const auto& mm = rt.model();
            const int y0 = static_cast<int>((hand::detail::term_top(mm) + mm.metrics.origin_y) * s);
            const int y1 = y0 + static_cast<int>(mm.metrics.cell_h * s);
            const int x0 = static_cast<int>(mm.metrics.origin_x * s);
            const int x1 = x0 + static_cast<int>(20.0f * mm.metrics.cell_w * s);
            int best = 0;
            for (int y = y0; y < y1; ++y)
                for (int x = x0; x < x1 && x < W; ++x) {
                    const auto i = (static_cast<std::size_t>(y) * static_cast<std::size_t>(W) + static_cast<std::size_t>(x)) * 4;
                    best = std::max(best, px[i] + px[i + 1] + px[i + 2]);
                }
            return best;
        };
        ok(rt.model().cfg.bold_is_bright, "bold_is_bright is on by default");
        const int plain_true = brightest("\x1b[38;2;90;110;140m"), bold_true = brightest("\x1b[1;38;2;90;110;140m");
        const int plain_red = brightest("\x1b[31m"), bold_red = brightest("\x1b[1;31m");
        std::printf("    bold: true colour plain=%d bold=%d; ANSI red plain=%d bold=%d (of 765)\n", plain_true, bold_true, plain_red, bold_red);   // the scheme's 9 may equal its 1
        ok(bold_true == plain_true, "bold leaves a true colour exactly as the program chose it");
        const int bright_red = brightest("\x1b[91m");
        ok(bold_red == bright_red && plain_red > 0, "...and draws bold in the 8 ANSI colours as their bright twins (31 as 91)");
        rt.send(hand::App::Msg{hand::App::Output{std::string{"\x1b[?25h"}}});
    }
    {   // window.extend: a full-screen program's bars reach the edges, its margins are even
        const auto cfg0 = rt.model().cfg;
        const auto out = [&](std::string s) { rt.send(hand::App::Msg{hand::App::Output{std::move(s)}}); };
        const auto& mm = rt.model();
        const int cols0 = mm.metrics.fit_cols, rows0 = mm.metrics.fit_rows;
        const std::string last = std::to_string(rows0);
        const std::string bars = "\x1b[?25l\x1b[2J\x1b[1;1H\x1b[48;2;200;10;10m\x1b[K\x1b[0m\x1b[" + last + ";1H\x1b[48;2;10;10;200m\x1b[K\x1b[0m"
                                 "\x1b[3;1H\x1b[48;2;10;200;10m \x1b[0m";   // and one lone cell on the left edge
        const float s = rt.window().dpi_scale();
        const auto rgb_at = [&](float x, float y) {   // logical px in the terminal area
            const auto p = px_at(x * s, (y + hand::detail::term_top(mm)) * s);
            return std::array<int, 3>{p[0], p[1], p[2]};
        };
        const std::array<int, 3> red{200, 10, 10}, blue{10, 10, 200};
        const auto row_mid = [&](int r) { return mm.metrics.origin_y + (static_cast<float>(r) + 0.5f) * mm.metrics.cell_h; };
        out(bars);
        const auto shell = rgb_at(1.0f, row_mid(0));
        ok(shell != red, "on the shell's screen colours stay in their cells");
        out("\x1b[?1049h" + bars);
        const float l = mm.metrics.origin_x, r = mm.size.x - (l + static_cast<float>(cols0) * mm.metrics.cell_w);
        ok(mm.metrics.fit_cols == cols0 && mm.metrics.fit_rows == rows0 && std::fabs(l - r) <= 1.0f / s + 1e-3f,
           "a full-screen program sits dead centre, at the size the shell had");
        const float w = mm.size.x, h = mm.size.y;
        ok(rgb_at(1.0f, row_mid(0)) == red && rgb_at(w - 2.0f, row_mid(0)) == red && rgb_at(w * 0.5f, mm.metrics.origin_y - 1.5f) == red &&
               rgb_at(1.0f, row_mid(rows0 - 1)) == blue && rgb_at(w - 2.0f, row_mid(rows0 - 1)) == blue &&
               rgb_at(w * 0.5f, mm.metrics.origin_y + static_cast<float>(rows0) * mm.metrics.cell_h + 1.0f) == blue && h > 0.0f,
           "window.extend: its top and bottom bars run on to every edge");
        ok(rgb_at(1.0f, row_mid(2)) == rgb_at(1.0f, row_mid(4)), "...a lone coloured cell on the edge does not");
        rt.send(hand::App::Msg{E{[](hand::App::Model& m) { m.cfg.extend = false; }}});
        ok(rgb_at(1.0f, row_mid(0)) != red, "...and off, the padding is paper");
        out("\x1b[?1049l\x1b[2J\x1b[H\x1b[?25h");
        ok(!mm.placed_full && mm.metrics.fit_cols == cols0 && mm.metrics.origin_x == mm.origin_goal, "back at the shell the grid is in the shell's place again");
        {   // the margins of a full-screen program are the padding, give or take what a cell leaves over
            rt.send(hand::App::Msg{E{[](hand::App::Model& m) { m.cfg.extend = true; m.cfg.padding = 8.0f; hand::App::fit(m); }}});
            const std::string end = std::to_string(mm.metrics.fit_rows), above = std::to_string(mm.metrics.fit_rows - 1);
            // as Emacs draws: every cell in the page's colour, a menu bar with a mark in it (braille, the text's size)
            // and a block (a shape: the bar's), a status line, and under it a message line with one highlighted word
            out("\x1b[?1049h\x1b[?25l\x1b[48;2;20;30;40m\x1b[2J\x1b[1;1H\x1b[48;2;200;10;10m\x1b[K\x1b[1;4H\x1b[38;2;255;255;255m\u28ff\x1b[1;9H\u2588\x1b[" + above +
                ";1H\x1b[48;2;10;10;200m\x1b[K\x1b[" + end + ";1H\x1b[48;2;20;30;40m\x1b[K\x1b[" + end + ";5H\x1b[48;2;10;200;10mword\x1b[0m");
            for (int i = 0; i < 40; ++i) rt.tick();
            const float cw = mm.metrics.cell_w, chh = mm.metrics.cell_h, x = mm.metrics.origin_x, y = mm.metrics.origin_y;
            const float rx = mm.size.x - x - static_cast<float>(mm.metrics.fit_cols) * cw, by_low = mm.size.y - y - static_cast<float>(mm.metrics.fit_rows) * chh;
            const auto near = [](float v, float cell) { return v >= 7.5f && v <= 12.0f + cell * 0.5f + 1.0f; };
            ok(near(x, cw) && near(rx, cw) && near(y, chh) && near(by_low, chh),
               ("the marks and the minimap's strip sit in the padding, not beside it: margins " + std::to_string(x) + " " + std::to_string(rx) + " " +
                std::to_string(y) + " " + std::to_string(by_low)).c_str());
            // the mark in the bar: as much bar above it as below
            const float mark_x = x + 3.25f * cw;
            float top = -1.0f, bot = -1.0f;
            rt.tick();
            const auto px = rt.window().read_pixels();
            const auto W = static_cast<std::size_t>(rt.window().size().x * s);
            for (float yy = 0.5f / s; yy < y + chh; yy += 1.0f / s) {
                const auto i = (static_cast<std::size_t>((yy + hand::detail::term_top(mm)) * s) * W + static_cast<std::size_t>(mark_x * s)) * 4;
                if (px[i + 1] > 200) { if (top < 0.0f) top = yy; bot = yy; }
            }
            ok(top >= 0.0f && std::fabs(top - (y + chh - bot)) <= 1.0f + 1.0f / s, "a bar's text is centred in the bar the padding made taller");
            const std::array<int, 3> white{255, 255, 255};
            ok(rgb_at(x + 8.5f * cw, y - 1.5f) == white && rgb_at(x + 8.5f * cw, y + chh - 1.5f) == white,
               "...and a character that draws a shape (a block, a separator) fills it");
            const std::array<int, 3> pg{20, 30, 40}, green{10, 200, 10};
            const float wx = x + 4.2f * cw, ry = y + static_cast<float>(mm.metrics.fit_rows) * chh;
            ok(rgb_at(wx, ry - chh + 1.5f) == green && rgb_at(wx, ry + 1.5f) == pg && rgb_at(1.0f, mm.size.y - 1.5f) == pg,
               "a highlighted word on the last row stays in its cells; the page runs on to the edges");
            {   // a bar that is chips at both ends, the page between them; and the cursor on it
                rt.send(hand::App::Msg{E{[](hand::App::Model& m) { m.cfg.cursor_blink = false; m.cfg.blink_style = hand::BlinkStyle::hard; }}});   // lit at once
                const int cols = mm.metrics.fit_cols;
                out("\x1b[0m\x1b[2J\x1b[" + end + ";1H\x1b[48;2;200;10;10m left \x1b[" + end + ";" + std::to_string(cols - 5) + "H\x1b[48;2;10;10;200m right\x1b[0m\x1b[" + end + ";3H\x1b[?25h");
                for (int i = 0; i < 40; ++i) rt.tick();
                const float low = mm.size.y - 2.5f, mid = x + 0.5f * static_cast<float>(cols) * cw;
                ok(rgb_at(1.0f, low) == red && rgb_at(mm.size.x - 2.0f, low) == blue && rgb_at(mid, low) == rgb_at(mid, ry - 2.5f * chh),
                   "a bar of chips with the page between them: the chips reach the edges, the page stays page");
                const std::uint32_t cur = mm.palette.cursor;
                const std::array<int, 3> ink{static_cast<int>(cur >> 16 & 255), static_cast<int>(cur >> 8 & 255), static_cast<int>(cur & 255)};
                float c0 = -1.0f, c1 = -1.0f;
                for (float yy = ry - chh + 0.5f / s; yy < mm.size.y; yy += 1.0f / s)
                    if (rgb_at(x + 2.1f * cw, yy) == ink) { if (c0 < 0.0f) c0 = yy - 0.5f / s; c1 = yy + 0.5f / s; }
                ok(c0 >= 0.0f && std::fabs((c0 - (ry - chh)) - (mm.size.y - c1)) <= 1.0f + 1.0f / s,
                   ("the cursor on a bar stands where its text does: " + std::to_string(c0) + ".." + std::to_string(c1) + " of " + std::to_string(ry - chh) + ".." + std::to_string(mm.size.y)).c_str());
            }
            out("\x1b[?1049l\x1b[2J\x1b[H\x1b[?25h");
        }
        rt.send(hand::App::Msg{E{[cfg0](hand::App::Model& m) { m.cfg = cfg0; hand::App::fit(m); }}});
    }
}

}  // namespace hand::cli::checks
