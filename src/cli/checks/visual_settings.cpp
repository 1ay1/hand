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
            const int x0 = static_cast<int>((hand::detail::term_left(mm) + mm.metrics.origin_x) * s);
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
            const int x0 = static_cast<int>((hand::detail::term_left(mm) + mm.metrics.origin_x) * s);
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
        std::printf("    bold: true colour plain=%d bold=%d; ANSI red plain=%d bold=%d (of 765)\n", plain_true, bold_true, plain_red, bold_red);
        ok(bold_true == plain_true, "bold leaves a true colour exactly as the program chose it");
        ok(bold_red > plain_red + 20, "...and still brightens the 8 ANSI colours");
        rt.send(hand::App::Msg{hand::App::Output{std::string{"\x1b[?25h"}}});
    }
}

}  // namespace hand::cli::checks
