// hand::cli — `hand --png x --shot demo`: a scripted tour of hand, in a real
// shell, filmed. Every frame of the tour's own 60 Hz clock is written raw
// (RGBA8, straight alpha, the window's pixels) to HAND_DEMO_OUT -- a fifo an
// encoder reads -- with the mouse pointer drawn in; the captions go to
// HAND_DEMO_CAPTIONS as "start end text" lines (seconds). tools/demo.sh
// puts the film on a desktop and encodes it.
//
// The clock is the tour's, not the wall's: a frame is 1/60 s however long it
// took to draw, so animations play at their real speed. What runs in the
// shells (and their output) runs on the wall clock, between frames.

#include "cli.hpp"
#include "../app/detail.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <string>
#include <string_view>
#include <vector>

namespace hand::cli {

namespace {

using mayag::Key;
using mayag::Mods;
using mayag::Vec2;

/// The macOS arrow, tip at (0,0), logical px.
constexpr std::array<Vec2, 7> kArrow{{{0.0f, 0.0f}, {0.0f, 16.5f}, {4.0f, 12.8f}, {6.7f, 18.8f}, {9.3f, 17.7f}, {6.7f, 11.8f}, {11.8f, 11.8f}}};

/// Signed distance from p to the arrow (negative inside), logical px.
float arrow_sd(Vec2 p) {
    float d = 1e9f;
    bool inside = false;
    for (std::size_t i = 0, j = kArrow.size() - 1; i < kArrow.size(); j = i++) {
        const Vec2 a = kArrow[j], b = kArrow[i];
        const Vec2 e{b.x - a.x, b.y - a.y}, w{p.x - a.x, p.y - a.y};
        const float t = std::clamp((w.x * e.x + w.y * e.y) / (e.x * e.x + e.y * e.y), 0.0f, 1.0f);
        const float dx = w.x - e.x * t, dy = w.y - e.y * t;
        d = std::min(d, std::sqrt(dx * dx + dy * dy));
        if ((a.y > p.y) != (b.y > p.y) && p.x < (b.x - a.x) * (p.y - a.y) / (b.y - a.y) + a.x) inside = !inside;
    }
    return inside ? -d : d;
}

struct Tour {
    Runtime& rt;
    Vec2 size;
    float dpi;
    std::FILE* out = nullptr;
    struct Caption { double start, end; std::string text; };
    std::vector<Caption> caps;
    long frame = 0;
    std::mt19937 rng{7};
    Vec2 ptr{0, 0};
    float ptr_a = 0.0f, ptr_goal = 0.0f;
    double drawn_ms = 0.0;

    [[nodiscard]] double now() const { return static_cast<double>(frame) / 60.0; }

    void pointer_into(std::vector<std::uint8_t>& px) const {
        if (ptr_a <= 0.0f) return;
        const int W = static_cast<int>(size.x * dpi), H = static_cast<int>(size.y * dpi);
        const int x0 = std::max(0, static_cast<int>((ptr.x - 3.0f) * dpi)), y0 = std::max(0, static_cast<int>((ptr.y - 3.0f) * dpi));
        const int x1 = std::min(W, static_cast<int>((ptr.x + 18.0f) * dpi)), y1 = std::min(H, static_cast<int>((ptr.y + 25.0f) * dpi));
        const auto over = [&](std::uint8_t* d, float c, float a) {   // a grey of c over the straight-alpha pixel
            if (a <= 0.0f) return;
            const float da = d[3] / 255.0f, oa = a + da * (1.0f - a);
            for (int k = 0; k < 3; ++k) d[k] = static_cast<std::uint8_t>(std::lround((c * a + d[k] / 255.0f * da * (1.0f - a)) / oa * 255.0f));
            d[3] = static_cast<std::uint8_t>(std::lround(oa * 255.0f));
        };
        for (int y = y0; y < y1; ++y)
            for (int x = x0; x < x1; ++x) {
                const Vec2 p{(static_cast<float>(x) + 0.5f) / dpi - ptr.x, (static_cast<float>(y) + 0.5f) / dpi - ptr.y};
                const float sd = arrow_sd(p) * dpi;                                        // device px
                const float sh = arrow_sd(Vec2{p.x - 0.4f, p.y - 1.4f}) * dpi;             // the drop shadow
                const float shadow = std::clamp(1.0f - (sh + 1.4f * dpi) / (3.2f * dpi), 0.0f, 1.0f) * 0.32f;
                const float white = std::clamp(0.5f - (sd - 1.25f * dpi), 0.0f, 1.0f);
                const float black = std::clamp(0.5f - sd, 0.0f, 1.0f);
                auto* d = &px[(static_cast<std::size_t>(y) * static_cast<std::size_t>(W) + static_cast<std::size_t>(x)) * 4];
                over(d, 0.0f, shadow * (1.0f - white) * ptr_a);
                over(d, 1.0f, white * ptr_a);
                over(d, 0.0f, black * ptr_a);
            }
    }

    /// One frame: what the shells said since the last one (on the wall clock),
    /// then 1/60 s of the tour's clock, drawn and written.
    void shoot() {
        auto& w = rt.window();
        w.drive_frames(false);
        w.set_raster(false);
        rt.settle([](const auto&) { return false; }, std::chrono::milliseconds(3));
        w.set_raster(true);
        w.drive_frames(true);
        const auto a = std::chrono::steady_clock::now();
        rt.tick();
        auto px = w.read_pixels();
        drawn_ms += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - a).count();
        ptr_a = ptr_goal > ptr_a ? std::min(ptr_goal, ptr_a + 1.0f / 9.0f) : std::max(ptr_goal, ptr_a - 1.0f / 9.0f);
        pointer_into(px);
        if (out) std::fwrite(px.data(), 1, px.size(), out);
        if (++frame % 120 == 0) {
            std::fprintf(stderr, "demo: %.1f s filmed, %.0f ms a frame\n", now(), drawn_ms / static_cast<double>(frame));
        }
    }
    void hold(double s) { for (long n = std::lround(s * 60.0); n > 0; --n) shoot(); }

    /// A caption from now, for `secs`; it ends the one before, if still up.
    void caption(const std::string& text, double secs) {
        if (!caps.empty()) caps.back().end = std::min(caps.back().end, now());
        caps.push_back({now(), now() + secs, text});
    }

    /// Typed a key at a time, at a person's uneven pace.
    void type(std::string_view s, int lo = 3, int hi = 7) {
        for (std::size_t k = 0; k < s.size();) {
            std::size_t len = 1;
            const auto c0 = static_cast<unsigned char>(s[k]);
            if (c0 >= 0xF0) len = 4; else if (c0 >= 0xE0) len = 3; else if (c0 >= 0xC0) len = 2;
            rt.type(std::string{s.substr(k, len)});
            k += len;
            for (int n = std::uniform_int_distribution<int>{lo, hi}(rng); n > 0; --n) shoot();
        }
    }
    void key(Key k, Mods m = {}, double after = 0.35) { rt.press_key(k, m); hold(after); }
    void run(std::string_view cmd, double after = 1.2) {
        type(cmd);
        hold(0.25);
        key(Key::enter, {}, after);
    }

    /// The pointer glides to `to` (shown), the way a hand moves a mouse.
    void move(Vec2 to, double secs) {
        ptr_goal = 1.0f;
        const Vec2 from = ptr;
        const long n = std::max(1L, std::lround(secs * 60.0));
        for (long i = 1; i <= n; ++i) {
            const float t = static_cast<float>(i) / static_cast<float>(n);
            const float e = t < 0.5f ? 4.0f * t * t * t : 1.0f - std::pow(-2.0f * t + 2.0f, 3.0f) / 2.0f;
            ptr = Vec2{from.x + (to.x - from.x) * e, from.y + (to.y - from.y) * e};
            rt.window().move_to(ptr);
            shoot();
        }
    }
    void hide_pointer(double after = 0.2) { ptr_goal = 0.0f; hold(after); }

    /// A trackpad swipe: `px` of travel (up into history when positive),
    /// fast then coasting out, as the system's momentum does.
    void swipe(float px, double secs) {
        const long n = std::max(2L, std::lround(secs * 60.0));
        // velocity ~ e^(-k t), summed to px over n frames
        const float k = 4.0f / static_cast<float>(n);
        float sum = 0.0f;
        for (long i = 0; i < n; ++i) sum += std::exp(-k * static_cast<float>(i));
        for (long i = 0; i < n; ++i) {
            const float d = px * std::exp(-k * static_cast<float>(i)) / sum;
            rt.window().scroll(ptr, Vec2{0.0f, d}, true);
            shoot();
        }
    }

    [[nodiscard]] const App::Model& m() const { return rt.model(); }
    /// The centre of terminal cell (col, row) of the focused pane, window coordinates.
    [[nodiscard]] Vec2 cell(int col, int row) const {
        const auto& mm = m();
        return Vec2{hand::detail::term_left(mm) + mm.metrics.origin_x + (static_cast<float>(col) + 0.5f) * mm.metrics.cell_w,
                    hand::detail::term_top(mm) + mm.metrics.origin_y + (static_cast<float>(row) + 0.5f) * mm.metrics.cell_h};
    }
};

}  // namespace

int demo(Runtime& rt, mayag::Vec2 size) {
    const Mods cs{.shift = true, .ctrl = true};
    const float dpi = rt.window().dpi_scale();
    Tour t{rt, size, dpi};
    if (const char* o = std::getenv("HAND_DEMO_OUT"); o && *o) t.out = std::fopen(o, "wb");
    // the tour changes settings: never in the user's own hand.vibe (tools/demo.sh gives it its own)
    if (const char* hc = std::getenv("HAND_CONFIG"); hc == nullptr || *hc == '\0') {
        std::fprintf(stderr, "demo: set HAND_CONFIG to a scratch file (the tour changes settings); tools/demo.sh does\n");
        return 2;
    }
    // the wall clock drives the blink, and the film's runs slower: no blink
    rt.send(App::Msg{mayag::Edit<App::Model>{[](App::Model& m) { m.cfg.cursor_blink = false; m.cursor_on = true; }}});
    rt.settle([](const auto& m) { return static_cast<bool>(m.tab().pty); }, std::chrono::seconds(3));
    rt.settle([](const auto&) { return false; }, std::chrono::milliseconds(1500));   // the shell's first prompt
    t.ptr = Vec2{size.x * 0.62f, size.y * 0.55f};
    const auto steps = [](const char* only) { const char* s = std::getenv("HAND_DEMO_ONLY"); return s == nullptr || std::string_view{s}.find(only) != std::string_view::npos; };

    t.hold(0.8);
    if (steps("shell")) {
        t.caption("hand -- a terminal, nothing else, done well", 3.5);
        t.run("git log --oneline --graph --decorate -8", 1.3);
        t.run("ls -G src/app", 1.0);
        t.caption("every prompt marked in the gutter; a failed command in red", 3.0);
        t.run("ls /nope", 1.6);
    }
    if (steps("scroll")) {
        t.run("git --no-pager log --stat --color -60", 0.6);
        t.caption("trackpad scrolling moves 1:1 with your fingers", 3.5);
        t.move(Vec2{size.x * 0.55f, size.y * 0.5f}, 0.5);
        t.swipe(900.0f, 0.9);
        t.hold(0.3);
        t.swipe(1400.0f, 1.1);
        t.hold(0.3);
        t.swipe(-500.0f, 0.8);
        t.caption("the live tail keeps the newest lines in view below", 2.5);
        t.hold(1.6);
        t.caption("the minimap: hover to peek anywhere in history, click to go there", 4.0);
        t.move(Vec2{size.x - 6.0f, size.y * 0.75f}, 0.7);
        for (int i = 0; i < 50; ++i) {   // a slow pass up the map
            t.ptr.y -= size.y * 0.009f;
            rt.window().move_to(t.ptr);
            t.shoot();
        }
        t.hold(0.6);
        rt.window().click(t.ptr);
        t.hold(0.9);
        t.move(Vec2{size.x * 0.5f, size.y * 0.5f}, 0.5);
        t.hide_pointer(0.2);
    }
    if (steps("find")) {
        t.caption("\u2318F  find in the scrollback", 3.0);
        t.key(Key::f, cs, 0.3);
        t.type("fix", 5, 9);
        t.hold(0.6);
        for (int i = 0; i < 3; ++i) t.key(Key::enter, {}, 0.6);
        t.key(Key::escape, {}, 0.3);
        t.caption("\u21E7End  glide back to the prompt", 2.0);
        t.key(Key::end, Mods{.shift = true}, 1.2);
    }
    if (steps("hints")) {
        t.run("git log --format='%h %an  https://github.com/1ay1/hand/commit/%h' -6", 0.8);
        t.caption("\u2303\u21E7Space  hints: open or copy any link, path or hash from the keyboard", 3.5);
        t.key(Key::space, cs, 2.6);
        t.key(Key::escape, {}, 0.4);
    }
    if (steps("select")) {
        t.caption("select with the mouse: copy, find or open it from the chip", 3.5);
        const Vec2 a = t.cell(0, std::max(0, rt.model().tab().term->cursor().row - 4));
        const Vec2 b = t.cell(40, std::max(0, rt.model().tab().term->cursor().row - 3));
        t.move(Vec2{a.x - t.m().metrics.cell_w * 0.4f, a.y}, 0.6);
        rt.window().press(t.ptr);
        t.hold(0.1);
        t.move(b, 0.7);
        rt.window().release(t.ptr);
        t.hold(2.2);
        t.move(Vec2{size.x * 0.6f, size.y * 0.35f}, 0.4);
        rt.window().click(t.ptr);
        t.hide_pointer(0.3);
    }
    if (steps("tabs")) {
        t.caption("\u2318T  tabs: the strip slides in with the second", 3.0);
        t.key(Key::t, cs, 1.0);
        t.run("htop", 2.2);
        t.caption("\u2318D  split beside", 2.2);
        t.key(Key::e, cs, 0.9);
        t.run("vim -c 'syntax on' src/app/panes.cpp", 1.4);
        t.caption("\u2318\u21E7D  split below", 2.2);
        t.key(Key::o, cs, 0.9);
        t.run("cmatrix -b -u 3", 2.0);
        t.caption("\u2318\u2325\u2190\u2192  move between panes; the others dim", 3.5);
        t.key(Key::left, Mods{.ctrl = true, .alt = true}, 1.0);
        t.key(Key::right, Mods{.ctrl = true, .alt = true}, 1.0);
        t.key(Key::up, Mods{.ctrl = true, .alt = true}, 1.2);
        t.caption("\u2318\u21E7\u21A9  zoom a pane, and back", 2.8);
        t.key(Key::enter, cs, 1.4);
        t.key(Key::enter, cs, 1.2);
        t.caption("\u2318\u21E7[ ]  switch tabs", 2.5);
        t.key(Key::tab, Mods{.ctrl = true}, 1.1);
        t.key(Key::tab, Mods{.ctrl = true}, 1.1);
    }
    if (steps("settings")) {
        t.caption("\u2318,  every setting, live", 2.5);
        t.key(Key::comma, Mods{.ctrl = true}, 1.2);
        t.type("/", 6, 6);
        t.type("scheme", 4, 7);
        t.key(Key::enter, {}, 0.5);
        t.key(Key::enter, {}, 0.7);
        t.caption("913 colour schemes, previewed as you move", 4.0);
        for (int i = 0; i < 7; ++i) t.key(Key::down, {}, 0.55);
        t.key(Key::escape, {}, 0.6);   // back to the one we had
        t.key(Key::escape, {}, 0.3);   // the filter
        t.type("/", 6, 6);
        t.type("effect", 4, 7);
        t.key(Key::enter, {}, 0.5);
        t.caption("cursor effects as you type", 2.5);
        for (int i = 0; i < 4; ++i) t.key(Key::right, {}, 0.35);   // pixiedust
        t.hold(0.6);
        t.key(Key::escape, {}, 0.3);
        t.key(Key::escape, {}, 0.8);   // closes the settings tab
        t.key(Key::n1, Mods{.alt = true}, 0.8);
        t.type("echo 'hand: fast, and a joy to use'", 5, 9);
        t.hold(0.3);
        t.key(Key::enter, {}, 2.0);
    }
    t.hold(1.5);
    if (t.out) std::fclose(t.out);
    if (const char* c = std::getenv("HAND_DEMO_CAPTIONS"); c && *c) {
        if (std::FILE* f = std::fopen(c, "w")) {
            for (const auto& cap : t.caps) std::fprintf(f, "%.3f %.3f %s\n", cap.start, std::min(cap.end, t.now()), cap.text.c_str());
            std::fclose(f);
        }
    }
    std::fprintf(stderr, "demo: %ld frames (%.1f s), %.0f ms a frame to draw\n", t.frame, t.now(), t.drawn_ms / static_cast<double>(std::max(1L, t.frame)));
    return 0;
}

}  // namespace hand::cli
