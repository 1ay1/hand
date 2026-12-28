// hand::cli::checks — every cache draws exactly what a fresh frame draws.
//
// The terminal rows are reused across frames on toe's row versions, the
// minimap's history bins on toe's history epoch, the paint and the raster
// tiles on their own keys. A key that misses one input draws stale pixels
// and nothing else notices; a key that changes when nothing did (it hashed
// Theme's padding bytes, once) silently caches nothing. So: run a mutation,
// draw it through every cache, then draw the same model again with memo()
// off -- from scratch -- and the two images must be identical, byte for
// byte; and a one-row change must reuse the other rows.

#include "suites.hpp"

#include <hand/app.hpp>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <iterator>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace hand::cli::checks {

using namespace mayag;

void caches_exact([[maybe_unused]] Runtime& rt, [[maybe_unused]] Vec2 size, Check& ok) {
    const auto out = [&](std::string s) { rt.send(App::Msg{App::Output{std::move(s)}}); };
    // warm the caches, apply one mutation, draw it through them; then draw the
    // same model from scratch. Also: the mutation frame must actually REUSE
    // rows (hits > 0), or the comparison proves nothing.
    const auto same = [&](const char* what, std::string bytes, bool reuses = false) {
        rt.tick();
        rt.tick();
        const auto h0 = rt.host().memo_stats();
        rt.post(App::Msg{App::Output{std::move(bytes)}});
        rt.tick();
        const auto h1 = rt.host().memo_stats();
        if (reuses)   // one row changed: the rest come back from the cache (a key that churns caches nothing)
            ok(h1.hits + 2 >= h0.hits + static_cast<std::uint64_t>(rt.model().tab().term->rows()) - 1,
               (std::string{"the frame after "} + what + " reuses the unchanged rows (" + std::to_string(h1.hits - h0.hits) + " of " +
                std::to_string(rt.model().tab().term->rows()) + ")").c_str());
        const auto cached = rt.window().read_pixels();
        rt.host().set_memo(false);
        rt.tick();
        const auto fresh = rt.window().read_pixels();
        rt.host().set_memo(true);
        rt.tick();
        std::size_t diff = 0;
        for (std::size_t i = 0; i < cached.size() && i < fresh.size(); ++i) diff += cached[i] != fresh[i] ? 1 : 0;
        if (diff != 0) {   // where: a box in window px, so a failure says which widget
            const int W = static_cast<int>(rt.window().size().x * rt.window().dpi_scale());
            int x0 = 1 << 30, y0 = 1 << 30, x1 = -1, y1 = -1;
            for (std::size_t i = 0; i < cached.size() && i < fresh.size(); ++i)
                if (cached[i] != fresh[i]) {
                    const int p = static_cast<int>(i / 4), x = p % W, y = p / W;
                    x0 = std::min(x0, x); y0 = std::min(y0, y); x1 = std::max(x1, x); y1 = std::max(y1, y);
                }
            const double s = rt.window().dpi_scale();
            std::printf("    differs in [%g,%g]-[%g,%g] (window px)\n", static_cast<double>(x0) / s, static_cast<double>(y0) / s,
                        static_cast<double>(x1) / s, static_cast<double>(y1) / s);
        }
        ok(cached.size() == fresh.size() && diff == 0,
           (std::string{"cached frame == fresh frame: "} + what + (diff ? " (" + std::to_string(diff) + " bytes differ)" : "")).c_str());
    };
    std::string hist;
    for (int i = 0; i < 300; ++i) hist += "\x1b[3" + std::to_string(1 + i % 6) + "m" + std::to_string(i) + "\x1b[0m " + std::string(20 + i % 40, 'x') + "\r\n";
    out(hist);
    same("typing on the live row", "typed", true);
    same("erasing it", "\b\b\b\b\b\x1b[K", true);
    same("rewriting a row in the middle", "\x1b[5;1H\x1b[2K\x1b[41mred row\x1b[0m", true);
    same("an OSC 4 palette edit (same cells, new colour)", "\x1b]4;1;rgb:00/ff/00\x1b\\");
    same("an OSC 104 palette reset", "\x1b]104\x1b\\");
    same("a scroll region", "\x1b[3;12r\x1b[12;1H\r\nscrolled in a region\x1b[r");
    same("a newline scrolling history", "\x1b[999;1H\r\nnext line");
    same("the alternate screen", "\x1b[?1049h\x1b[2J\x1b[Halt screen");
    same("back from the alternate screen", "\x1b[?1049l");
    same("clearing the scrollback", "\x1b[3J");
    same("a full reset", "\x1b" "c");
    // zoom: every glyph re-laid at a new size, the grid re-fitted
    out("zoom me\r\n");
    for (int i = 0; i < 6; ++i) {
        rt.tick(); rt.tick();
        const auto before = rt.window().read_pixels();
        rt.press_key(i % 2 == 0 ? Key::equal : Key::minus, Mods{.ctrl = true});
        const auto after = rt.window().read_pixels();
        ok(before != after, (std::string{"zoom "} + (i % 2 == 0 ? "in" : "out") + " changes the very next frame").c_str());
        same(i % 2 == 0 ? "after zooming in" : "after zooming out", "");
    }
    {   // an empty screen with the cursor in its blink's off phase: the zoom is still seen at once
        out("\x1b[2J\x1b[H");
        rt.send(App::Msg{mayag::Edit<App::Model>{[](App::Model& mm) { mm.cursor_on = false; mm.tab().cur_a = 0.0f; }}});
        rt.tick(); rt.tick();
        const auto before = rt.window().read_pixels();
        rt.press_key(Key::equal, Mods{.ctrl = true});
        ok(rt.window().read_pixels() != before, "zooming a blank screen mid-blink shows at once (the cursor, at its new size)");
        rt.press_key(Key::minus, Mods{.ctrl = true});
    }
    {   // the glyph atlas starts small (1024) and must make room as it goes:
        // every printable glyph in four styles at ever larger zooms (each size
        // is a fresh set of rasters), and a colour glyph -- frames stay exact
        // across the repacks that forces
        const int w0 = rt.model().fonts ? rt.model().fonts->atlas().width() : 0;
        const auto gen0 = rt.model().fonts ? rt.model().fonts->atlas().generation() : 0u;
        int zooms = 0;
        for (int screen = 0; screen < 8; ++screen) {
            for (int z = 0; z < 3; ++z, ++zooms) rt.press_key(Key::equal, Mods{.ctrl = true});
            std::string s = "\x1b[2J\x1b[H";
            for (const char* sgr : {"\x1b[0m", "\x1b[1m", "\x1b[3m", "\x1b[1;3m"}) {
                s += sgr;
                for (char ch = '!'; ch <= '~'; ++ch) s += ch;
                s += "\U0001F680\x1b[0m\r\n";
            }
            same(("new glyphs at zoom +" + std::to_string(zooms) + ": the atlas makes room, frames stay exact").c_str(), s);
        }
        ok(w0 == 1024 && rt.model().fonts->atlas().generation() != gen0,
           ("the glyph atlas starts at 1024 and moved its glyphs (compacted or grew, now " + std::to_string(rt.model().fonts->atlas().width()) +
            "): the frames above crossed a repack (" + std::to_string(rt.model().fonts->atlas().glyph_count()) + " glyphs, " +
            std::to_string(static_cast<int>(rt.model().fonts->atlas().occupancy() * 100.0f)) + "% full)").c_str());
        for (int z = 0; z < zooms; ++z) rt.press_key(Key::minus, Mods{.ctrl = true});
    }
    {   // random escape-heavy output -- an inline TUI redrawing its bottom
        // rows, regions, erases, wide text, the alternate screen -- with the
        // window dragged and the history scrolled between chunks: every
        // frame drawn through the caches is the frame drawn from scratch
        static const char* kOps[] = {
            "\r\n", "\x1bM", "\x1b[2S", "\x1b[3T", "\x1b[3;8r", "\x1b[r", "\x1b[2J", "\x1b[J", "\x1b[K", "\x1b[1K", "\x1b[2K",
            "\x1b[3X", "\x1b[2P", "\x1b[2@", "\x1b[2L", "\x1b[2M", "\x1b[?1049h", "\x1b[?1049l", "\x1b[H", "\x1b[5;3H", "\x1b[31m",
            "\x1b[0m", "\x1b[44m", "\x1b[1;3m", "\x1b[48;2;40;30;50m", "\xe4\xb8\xad", "\xe2\x9a\xa1", "\xe2\x8b\xae", "\x1b[3A\r\x1b[J",
            "\x1b[2A\r\x1b[2K", "\x1b[?2026h", "\x1b[?2026l", "\x1b[1;20r", "\x1b[999;1H", "\x1b[60G", "\x1b[?7l", "\x1b[?7h", "\x1b[3J",
        };
        std::uint32_t seed = std::getenv("HAND_FUZZ_SEED") ? static_cast<std::uint32_t>(std::atol(std::getenv("HAND_FUZZ_SEED"))) : 12345;
        const int nsteps = std::getenv("HAND_FUZZ_STEPS") ? std::atoi(std::getenv("HAND_FUZZ_STEPS")) : 160;
        const auto rnd = [&] { seed = seed * 1664525u + 1013904223u; return seed >> 8; };
        out("\x1b" "c");
        const Vec2 size0 = rt.window().size();
        int bad = 0, steps = 0, changed = 0;
        std::vector<std::uint8_t> last;
        for (int step = 0; step < nsteps && bad < 3; ++step, ++steps) {
            std::string s;
            const int n = 2 + static_cast<int>(rnd() % 8);
            for (int i = 0; i < n; ++i) {
                if (rnd() % 3 == 0) s += kOps[rnd() % (sizeof kOps / sizeof *kOps)];
                else s.append(1 + rnd() % 40, static_cast<char>('a' + rnd() % 26));
            }
            out(s);
            if (step % 9 == 4)   // a drag step: the grid reflows
                rt.window().resize(Vec2{size0.x * (0.55f + 0.45f * static_cast<float>(rnd() % 100) / 100.0f), size0.y}, rt.window().dpi_scale());
            if (step % 13 == 7)   // a wheel notch into history and back out later
                rt.window().scroll(Vec2{size0.x * 0.4f, size0.y * 0.5f}, Vec2{0.0f, (rnd() % 2 ? 1.0f : -1.0f) * 3.0f * rt.model().metrics.cell_h});
            // settle: animations (a glide, the size HUD's fade) finish first; its
            // 0.8 s is the wall clock's, and could end between the two frames
            rt.send(App::Msg{App::HudExpired{rt.model().hud_serial}});
            std::vector<std::uint8_t> cached;
            for (int t = 0; t < 40; ++t) {
                rt.tick();
                auto px = rt.window().read_pixels();
                const bool still = px == cached;
                cached = std::move(px);
                if (still && t >= 2) break;
            }
            changed += cached != last ? 1 : 0;
            last = cached;
            if (rt.model().tab().term->frame_open()) continue;   // held on purpose: the last whole frame shows
            rt.host().set_memo(false);
            rt.tick();
            const auto fresh = rt.window().read_pixels();
            rt.host().set_memo(true);
            rt.tick();
            if (cached != fresh) {
                ++bad;
                std::printf("    random stream step %d: the cached frame differs from a fresh one\n", step);
                if (bad == 1) {
                    const int W = static_cast<int>(rt.window().size().x * rt.window().dpi_scale());
                    const int H = static_cast<int>(cached.size() / 4 / static_cast<std::size_t>(W));
                    (void)imageio::write_png("/tmp/fuzz_cached.png", cached, W, H);
                    (void)imageio::write_png("/tmp/fuzz_fresh.png", fresh, W, H);
                }
            }
        }
        rt.window().resize(size0, rt.window().dpi_scale());
        out("\x1b[?2026l\x1b[?1049l\x1b[r\x1b" "c");   // later suites start from a clean screen
        rt.send(App::Msg{mayag::Edit<App::Model>{[](App::Model& mm) { mm.tab().term->set_scroll_offset(0); }}});
        for (int t = 0; t < 4; ++t) rt.tick();
        ok(bad == 0 && changed > steps / 3, ("random output, drags and scrolls: every cached frame == a fresh frame (" + std::to_string(steps) + " steps, " +
                                       std::to_string(changed) + " frames changed)").c_str());
    }
    {   // the minimap keeps its bins across output: history's as they stand or
        // slide, live rows' by toe's row tokens. Two terminals read the same
        // random stream; one bins from nothing at every step. A line a bucket
        // is the same map; binned coarser, the history may lag under a pixel
        // by design, the live rows never.
        static const char* kOps[] = {
            "\r\n", "\r\n", "\r\n", "\x1bM", "\x1b[2S", "\x1b[3T", "\x1b[3;8r", "\x1b[r", "\x1b[2J", "\x1b[J", "\x1b[K", "\x1b[3X", "\x1b[2P",
            "\x1b[2L", "\x1b[2M", "\x1b[?1049h", "\x1b[?1049l", "\x1b[?1049l", "\x1b[H", "\x1b[5;3H", "\x1b[31m", "\x1b[0m",
            "\x1b[38;2;40;30;50m", "\xe4\xb8\xad", "\x1b[999;1H", "\x1b[60G", "\x1b[3J", "\x1b]4;1;rgb:00/ff/00\x1b\\", "\x1b]104\x1b\\", " ", " ",
        };
        std::uint32_t seed = 4242;
        const auto rnd = [&] { seed = seed * 1664525u + 1013904223u; return seed >> 8; };
        int bad = 0, steps = 0, reused = 0;
        for (const int scrollback : {40, 10000}) {
            for (const bool line_each : {true, false}) {
                Term kept{70, 12, palette_of(reference_config()), scrollback}, afresh{70, 12, palette_of(reference_config()), scrollback};
                for (int step = 0; step < 1500 && bad < 3; ++step, ++steps) {
                    std::string s;
                    for (int i = 0, n = 1 + static_cast<int>(rnd() % 5); i < n; ++i) {
                        // "clear the scrollback" and the alternate screen now and then only: a history has to grow
                        const char* op = kOps[rnd() % (sizeof kOps / sizeof *kOps)];
                        if (rnd() % 2 != 0) s.append(1 + rnd() % 12, static_cast<char>('a' + rnd() % 26));
                        else if ((std::string_view{op} != "\x1b[3J" && std::string_view{op} != "\x1b[?1049h") || rnd() % 8 == 0) s += op;
                    }
                    if (step % 211 == 100) { const int c = 50 + static_cast<int>(rnd() % 40); kept.resize(c, 12); afresh.resize(c, 12); }
                    if (step % 97 == 50) { const int up = static_cast<int>(rnd() % 5); kept.set_scroll_offset(up); afresh.set_scroll_offset(up); }
                    (void)kept.feed(s);
                    (void)afresh.feed(s);
                    const auto at = kept.scroll_info();
                    const int buckets = line_each ? at.total : std::max(1, at.total * 2 / 5);
                    const auto v0 = kept.minimap_version();
                    const auto& a = kept.minimap(buckets);
                    reused += kept.minimap_version() == v0 ? 1 : 0;
                    const auto b = afresh.minimap_afresh(buckets);
                    // the first bucket that samples live rows only
                    const std::int64_t above = at.total - at.visible;
                    int live = 0;
                    if (!line_each) while (live < buckets && static_cast<std::int64_t>(at.total) * live / buckets < above) ++live;
                    const auto from = [&](const std::vector<dsl::ScrollbackRun>& runs) {
                        std::vector<dsl::ScrollbackRun> v;
                        std::ranges::copy_if(runs, std::back_inserter(v), [&](const dsl::ScrollbackRun& r) { return r.row >= live; });
                        return v;
                    };
                    if (!std::ranges::equal(from(a), from(b), [](const dsl::ScrollbackRun& x, const dsl::ScrollbackRun& y) {
                            return x.row == y.row && x.x0 == y.x0 && x.x1 == y.x1 && x.rgb == y.rgb;
                        })) {
                        ++bad;
                        std::printf("    minimap step %d (%s, scrollback %d, %d rows in %d buckets): the kept map differs from one binned afresh\n", step,
                                    line_each ? "a line each" : "binned", scrollback, at.total, buckets);
                    }
                }
            }
        }
        ok(bad == 0 && reused > 0, ("random output: the minimap it kept == one binned afresh (" + std::to_string(steps) + " steps, " +
                                    std::to_string(reused) + " drew the same)").c_str());
    }
}

}  // namespace hand::cli::checks
