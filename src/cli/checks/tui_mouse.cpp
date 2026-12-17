// hand::cli::checks — the mouse in a TUI: hover (1003) and drags (1002).

#include "suites.hpp"
#include "../../app/detail.hpp"

#include <hand/core/platform.hpp>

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

void tui_mouse([[maybe_unused]] Runtime& rt, [[maybe_unused]] Vec2 size, Check& ok) {
    // ── the mouse in a TUI: hover (1003) and drags (1002) reach it ──
    // A real program on a real pty: `hand --cat-v` goes raw and shows
    // every byte it is sent, so the test reads what the app received.
    // Using our own binary keeps this identical on every platform.
    const auto pty = hand::PtyRef::make({.cols = rt.model().tab().term->cols(), .rows = rt.model().tab().term->rows(),
                                         .shell = hand::self_exe(), .args = {"--cat-v"}});
    const bool up = static_cast<bool>(pty);
    std::string got;
    // the app's own pty reader feeds the echo into the terminal:
    // read it back from the screen
    const auto scrape = [&] {
        got.clear();
        const auto g = rt.model().tab().term->snapshot();
        for (const auto& l : g.lines) for (const auto& c : l.cells) got += c.text;
    };
    // Wait for what we EXPECT rather than for a fixed time: a
    // pty round trip through a real child is at the mercy of
    // the scheduler, and a loaded machine (a parallel build,
    // CI) makes a fixed sleep flaky. `ms` stays the ceiling.
    const auto drain_until = [&](int ms, std::string_view want) {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
        do {
            rt.settle([](const auto&) { return false; }, std::chrono::milliseconds(20));
            rt.tick();
            scrape();
            if (!want.empty() && got.find(want) != std::string::npos) return;
        } while (std::chrono::steady_clock::now() < deadline);
    };
    rt.send(hand::App::Msg{mayag::Edit<hand::App::Model>{[pty](hand::App::Model& mm) {
        mm.dialog.ask.reset(); mm.dialog.t = 0.0f; mm.settings.open = false;
        mm.tab().selecting = false; mm.tab().mouse_button = -1; mm.tab().pty = pty; }}});
    for (int i = 0; i < 30; ++i) rt.tick();   // any closing overlay is gone
    drain_until(2000, "ready");
    ok(up && rt.model().tab().term->mouse_reporting(), "a TUI turns on any-motion mouse tracking");
    const float top = hand::detail::term_top(rt.model()), cw = rt.model().metrics.cell_w, chh = rt.model().metrics.cell_h;
    const float ox = rt.model().metrics.origin_x, oy = rt.model().metrics.origin_y + top;
    const auto at = [&](int c, int r) {
        return mayag::Vec2{ox + (static_cast<float>(c) + 0.5f) * cw, oy + (static_cast<float>(r) + 0.5f) * chh};
    };
    (void)rt.model().tab().term->feed("\x1b[2J\x1b[H");   // a clean screen: only what the moves send
    rt.window().move_to(at(10, 5));
    rt.tick();
    rt.window().move_to(at(10, 5) + mayag::Vec2{1.0f, 1.0f});   // the same cell: not reported again
    rt.tick();
    rt.window().move_to(at(12, 6));
    rt.tick();
    drain_until(2000, "^[[<35;13;7M");
    const auto count = [&](std::string_view s) { std::size_t n = 0; for (auto p = got.find(s); p != std::string::npos; p = got.find(s, p + 1)) ++n; return n; };
    ok(count("^[[<35;11;6M") == 1 && count("^[[<35;13;7M") == 1,
       "hovering reports buttonless motion, once per cell (SGR 35)");
    (void)rt.model().tab().term->feed("\x1b[2J\x1b[H");
    rt.window().press(at(3, 3));
    rt.tick();
    rt.window().move_to(at(5, 3));
    rt.tick();
    rt.window().release(at(5, 3));
    rt.tick();
    drain_until(2000, "^[[<0;6;4m");   // the release is the last of the three
    ok(got.find("^[[<0;4;4M") != std::string::npos && got.find("^[[<32;6;4M") != std::string::npos &&
       got.find("^[[<0;6;4m") != std::string::npos, "press, drag and release reach the program at the cells under the pointer");
    {
        // passive (2029, zero): a left drag is hand's selection, but the app
        // heard the press, so it hears the drag too (marked handled) -- zero
        // drags its tabs by it. Without the drag, a tab dropped elsewhere was
        // a click on the tab it started on.
        (void)rt.model().tab().term->feed("\x1b[2J\x1b[H\x1b[?2029;1003h\x1b[4;1Hsome words to drag across\x1b[H");
        rt.tick();
        rt.window().press(at(3, 3));
        rt.tick();
        rt.window().move_to(at(8, 3));
        rt.tick();
        rt.window().move_to(at(10, 3));
        rt.tick();
        rt.window().release(at(10, 3));
        rt.tick();
        drain_until(2000, "^[[<0;11;4;1m");
        ok(got.find("^[[<0;4;4;0M") != std::string::npos && got.find("^[[<32;9;4;1M") != std::string::npos &&
           got.find("^[[<32;11;4;1M") != std::string::npos && got.find("^[[<0;11;4;1m") != std::string::npos,
           "passive: a drag that selects still reaches the app (press, drag, release; handled)");
        rt.send(hand::App::Msg{hand::App::SelectClear{}});
        // ...and an app that takes the mouse in full mid-press (zero, once a
        // tab is grabbed) takes the gesture: no selection, the rest reported
        (void)rt.model().tab().term->feed("\x1b[2J\x1b[H");
        rt.window().press(at(3, 3));
        rt.tick();
        rt.window().move_to(at(8, 3));
        rt.tick();
        const bool selected = rt.model().tab().selecting;
        (void)rt.model().tab().term->feed("\x1b[?2029l\x1b[?1000h\x1b[?1002h\x1b[?1003h\x1b[?1006h");
        rt.window().move_to(at(12, 3));
        rt.tick();
        const bool kept = rt.model().tab().selecting || rt.model().tab().term->has_selection();
        rt.window().release(at(12, 3));
        rt.tick();
        drain_until(2000, "^[[<0;13;4m");
        ok(selected && !kept && got.find("^[[<32;13;4M") != std::string::npos && got.find("^[[<0;13;4m") != std::string::npos,
           "...and an app that grabs the mouse mid-drag (zero dragging a tab) takes it: hand's selection goes, the drag and release are the app's");
        (void)rt.model().tab().term->feed("\x1b[?1000l\x1b[?1002l\x1b[?1006l\x1b[?1003h\x1b[?1006h");
    }
    {
        // OSC 22 (kitty's pointer shapes): a program sets the pointer over the
        // terminal -- zero's grabbing hand while a tab is dragged, a hand over
        // its buttons -- pushes and pops it, asks what is supported, resets
        // it; each screen keeps its own stack
        auto& t = *rt.model().tab().term;
        const auto drawn = [&] {
            rt.tick();
            const mayag::Node* n = rt.tree().find(mayag::dsl::node_id("term"));
            return n ? n->style().cursor : mayag::CursorShape::wait;
        };
        (void)t.feed("\x1b[?1003l\x1b[?1006l\x1b]22;grabbing\x1b\\");
        const bool grab = t.pointer_shape() == mayag::CursorShape::grabbing && drawn() == mayag::CursorShape::grabbing;
        (void)t.feed("\x1b]22;>wait\x1b\\");
        const bool pushed = drawn() == mayag::CursorShape::wait;
        (void)t.feed("\x1b]22;<\x1b\\");
        const bool popped = drawn() == mayag::CursorShape::grabbing;
        (void)t.feed("\x1b]22;left_ptr\x1b\\");   // xterm's X11 name
        const bool alias = drawn() == mayag::CursorShape::arrow;
        const auto q = t.feed("\x1b]22;?pointer,bogus,__current__\x1b\\").reply;
        (void)t.feed("\x1b[?1049h");
        const bool alt_own = !t.pointer_shape().has_value();
        (void)t.feed("\x1b[?1049l\x1b]22;\x1b\\");
        const bool reset = !t.pointer_shape().has_value() && drawn() == mayag::CursorShape::text;
        ok(grab && pushed && popped && alias && alt_own && reset && q == "\x1b]22;1,0,left_ptr\x1b\\",
           ("OSC 22 sets the pointer (grabbing), pushes/pops it, takes xterm's names, answers queries, keeps one stack per screen, and resets (" +
            q.substr(q.empty() ? 0 : 1) + ")").c_str());
        (void)t.feed("\x1b[?1003h\x1b[?1006h");
    }
    rt.send(hand::App::Msg{mayag::Edit<hand::App::Model>{[](hand::App::Model& mm) {
        if (mm.tab().pty) mm.tab().pty->write("\x04");   // cat exits
        mm.tab().pty.reset(); mm.tab().mouse_cell_col = mm.tab().mouse_cell_row = -1; }}});
    (void)rt.model().tab().term->feed("\x1b[?1003l\x1b[?1006l\x1b[2J\x1b[H");
    rt.tick();
    {
        // ── zero, inline: history above, a bar below a region, the mouse taken
        const auto& T = [&]() -> const hand::Term& { return *rt.model().tab().term; };
        rt.window().drive_frames(true);   // glides advance by frames
        std::string fill;
        for (int i = 0; i < 200; ++i) fill += "history " + std::to_string(i) + "\r\n";
        rt.send(hand::App::Msg{hand::App::Output{fill}});
        rt.tick();
        const auto wheel_up = [&] { rt.window().scroll(at(10, 5), mayag::Vec2{0.0f, 3.0f * chh}); for (int i = 0; i < 30; ++i) rt.tick(); };
        // full tracking (1000/1003, no 2029): the wheel is the app's, and a
        // report must not pull a scrolled-back view down to the live screen
        rt.send(hand::App::Msg{hand::App::Output{"\x1b[?1003h\x1b[?1006h"}});
        rt.send(hand::App::Msg{hand::App::ScrollBy{20.0f}});
        for (int i = 0; i < 60; ++i) rt.tick();
        const int off0 = T().scroll_offset();
        wheel_up();
        ok(off0 > 0 && T().scroll_offset() == off0, "a wheel tick reported to the app leaves a scrolled-back view where it is");
        rt.send(hand::App::Msg{hand::App::Output{"\x1b[?1003l\x1b[?1006l"}});
        rt.send(hand::App::Msg{hand::App::ScrollLive{}});
        for (int i = 0; i < 60; ++i) rt.tick();
        {   // a trackpad (precise deltas) moves history with the finger, a wheel notch glides
            rt.window().scroll(at(10, 5), mayag::Vec2{0.0f, 2.5f * chh}, true);
            rt.tick();
            const auto& se = rt.model().tab();
            ok(std::fabs(se.scroll_d - 2.5f) < 0.02f && se.scroll_d == se.scroll_goal && T().scroll_offset() == 2,
               "a trackpad moves history with the finger: 2.5 rows of travel, 2.5 rows at once, nothing gliding behind it");
            rt.window().scroll(at(10, 5), mayag::Vec2{0.0f, 16.0f});
            rt.tick();
            ok(rt.model().tab().scroll_d < rt.model().tab().scroll_goal - 0.5f, "...while a wheel notch glides to its rows");
            rt.send(hand::App::Msg{hand::App::ScrollLive{}});
            for (int i = 0; i < 60; ++i) rt.tick();
            // ...and into an app that took the mouse, a trackpad's small steps
            // add up to whole wheel reports (each used to round to none)
            rt.send(hand::App::Msg{hand::App::Output{"\x1b[?1000h\x1b[?1006h"}});
            rt.send(hand::App::Msg{mayag::Edit<hand::App::Model>{[](hand::App::Model& mm) {
                mm.tab().starting = true; mm.tab().input.clear(); mm.tab().wheel_acc = 0.0f; }}});
            for (int i = 0; i < 7; ++i) { rt.window().scroll(at(10, 5), mayag::Vec2{0.0f, 0.3f * chh}, true); rt.tick(); }
            std::size_t reports = 0;
            for (std::size_t p = 0; (p = rt.model().tab().input.find("\x1b[<64;", p)) != std::string::npos; ++p) ++reports;
            ok(reports == 2 && T().scroll_offset() == 0, "a trackpad's small steps add up to whole wheel reports to the app (7 x 0.3 rows: 2)");
            rt.send(hand::App::Msg{mayag::Edit<hand::App::Model>{[](hand::App::Model& mm) { mm.tab().starting = false; mm.tab().input.clear(); }}});
            rt.send(hand::App::Msg{hand::App::Output{"\x1b[?1000l\x1b[?1006l"}});
        }
        // passive (2029, what zero asks for): the wheel scrolls hand's own
        // scrollback, by the pixel, and new rows under a region keep the view
        auto reply = std::make_shared<std::string>();
        rt.send(hand::App::Msg{mayag::Edit<hand::App::Model>{[reply](hand::App::Model& mm) { *reply = mm.tab().term->feed("\x1b[?2029$p").reply; }}});
        ok(*reply == "\x1b[?2029;2$y", "hand offers passive mouse tracking (DECRQM 2029: supported)");
        const int rows = T().rows();
        rt.send(hand::App::Msg{hand::App::Output{"\x1b[?2029;1003h\x1b[1;" + std::to_string(rows - 1) + "r\x1b[" + std::to_string(rows - 1) + ";1H"}});
        rt.tick();
        ok(T().mouse_passive(), "...and takes it when asked (zero's bar)");
        wheel_up();
        const int off1 = T().scroll_offset();
        ok(off1 > 0 && rt.model().tab().scroll_goal > 0.0f, "passive: the wheel scrolls hand's own scrollback (smoothly), not the app");
        rt.send(hand::App::Msg{hand::App::Output{"new row 1\r\nnew row 2\r\nnew row 3\r\n"}});
        for (int i = 0; i < 30; ++i) rt.tick();
        ok(T().scroll_offset() >= off1, "...and rows added under zero's region keep the view where it was");
        rt.send(hand::App::Msg{hand::App::Output{"\x1b[?2029l\x1b[r\x1b[2J\x1b[H"}});
        rt.send(hand::App::Msg{hand::App::ScrollLive{}});
        for (int i = 0; i < 60; ++i) rt.tick();
        // ── a single click on text selects nothing: no highlight, no toolbar ──
        // (plain shell; zero's passive tracking; an app with full tracking)
        const auto click_leaves = [&](const char* setup, const char* teardown, float jx = 0.0f, float jy = 0.0f) {
            rt.send(hand::App::Msg{hand::App::Output{std::string{setup} + "\x1b[2J\x1b[Hsome words on this line\r\nand another line here\r\n"}});
            for (int i = 0; i < 5; ++i) rt.tick();
            const mayag::Vec2 p0 = at(4, 0);
            rt.window().press(p0);
            rt.tick();
            if (jx != 0.0f || jy != 0.0f) { rt.window().move_to(p0 + mayag::Vec2{jx, jy}); rt.tick(); }
            rt.window().release(p0 + mayag::Vec2{jx, jy});
            for (int i = 0; i < 5; ++i) rt.tick();
            const bool sel = T().has_selection() || rt.model().tab().selecting;
            rt.send(hand::App::Msg{hand::App::SelectClear{}});
            rt.send(hand::App::Msg{hand::App::Output{teardown}});
            for (int i = 0; i < 5; ++i) rt.tick();
            return sel;
        };
        const bool plain = click_leaves("", "");
        const bool passive = click_leaves("\x1b[?2029;1003h", "\x1b[?2029l");
        const bool full = click_leaves("\x1b[?1000h\x1b[?1006h", "\x1b[?1000l\x1b[?1006l");
        std::printf("    single click leaves a selection: plain %d, passive %d, full tracking %d\n", plain, passive, full);
        // a hand on a trackpad moves a few pixels during a click, across a cell
        // edge too: anything short of a whole cell is a click
        const float cellw = rt.model().metrics.cell_w;
        int jit = 0;
        for (float f : {0.25f, 0.45f, 0.55f, 0.75f, 0.9f, -0.55f, -0.9f})
            for (const auto& mode : {std::pair{"", ""}, std::pair{"\x1b[?2029;1003h", "\x1b[?2029l"}})
                if (click_leaves(mode.first, mode.second, f * cellw, 1.0f)) { ++jit; std::printf("    a %.2f-cell wobble (%s) left a selection\n", f, *mode.first ? "passive" : "plain"); }
        ok(jit == 0, ("...nor does a click that wobbles less than a cell (" + std::to_string(static_cast<int>(cellw)) + " px)").c_str());
        ok(click_leaves("", "", 3.0f * cellw, 0.0f) && click_leaves("\x1b[?2029;1003h", "\x1b[?2029l", 3.0f * cellw, 0.0f),
           "...while a drag across three cells selects them (plain and passive)");
        ok(!plain && !passive && !full, "a single click selects nothing (no SEL toolbar): plain, passive (zero), full tracking");
        {
            // Wayland reports no click count (0): the host stamps one, and a
            // click -- or a double click on zero's tab, which zero takes as
            // rename -- never shows hand's selection under passive tracking
            const auto raw_clicks = [&](const char* setup, const char* teardown, int n) {
                rt.send(hand::App::Msg{hand::App::Output{std::string{setup} + "\x1b[2J\x1b[Htab-one tab-two tab-three\r\n"}});
                for (int i = 0; i < 5; ++i) rt.tick();
                for (int k = 0; k < n; ++k) {
                    rt.window().push(mayag::MouseMove{at(4, 0), mayag::Vec2{}, mayag::Mods{}});
                    rt.window().push(mayag::MouseDown{at(4, 0), mayag::MouseButton::left, mayag::Mods{}, 0, 1000.0 + 0.15 * k + 10.0 * n});
                    rt.tick();
                    rt.window().push(mayag::MouseUp{at(4, 0), mayag::MouseButton::left, mayag::Mods{}});
                    rt.tick();
                }
                for (int i = 0; i < 5; ++i) rt.tick();
                const bool sel = T().has_selection();
                rt.send(hand::App::Msg{hand::App::SelectClear{}});
                rt.send(hand::App::Msg{hand::App::Output{teardown}});
                for (int i = 0; i < 5; ++i) rt.tick();
                return sel;
            };
            const bool one = raw_clicks("", "", 1), one_p = raw_clicks("\x1b[?2029;1003h", "\x1b[?2029l", 1);
            const bool two_p = raw_clicks("\x1b[?2029;1003h", "\x1b[?2029l", 2), two = raw_clicks("", "", 2);
            std::printf("    count-less presses select: 1x plain %d, 1x passive %d, 2x passive %d, 2x plain %d\n", one, one_p, two_p, two);
            ok(!one && !one_p && !two_p, "a click without a platform count selects nothing; a double click on a passive app's (zero's) row neither");
            ok(two, "...while a double click on plain output still selects the word");
        }
        rt.window().drive_frames(false);
    }
}

}  // namespace hand::cli::checks
