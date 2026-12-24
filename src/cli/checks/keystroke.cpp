// hand::cli::checks — what a keystroke costs on the real screen.
//
// Measured with tools/photon.sh on Hyprland: a surface that is idle when an
// input lands is shown ~1 ms after its commit; one that is already drawing
// every refresh (an animation) waits for the next vblank -- ~11 ms more. So
// the echo of a typed key must arrive with nothing left moving: the cursor
// is at its cell in the very frame that shows the character, and no frame
// clock keeps running after it.

#include "suites.hpp"

#include "../../app/detail.hpp"   // frames_wanted_by

#include <hand/app.hpp>

#include <cmath>
#include <string>

namespace hand::cli::checks {

using namespace mayag;

void keystroke([[maybe_unused]] Runtime& rt, [[maybe_unused]] Vec2 size, Check& ok) {
    using E = mayag::Edit<App::Model>;
    rt.send(App::Msg{E{[](App::Model& m) { m.cfg.cursor_anim = CursorAnim::smear; m.cfg.cursor_trail = 1.0f; m.cfg.cursor_blink = false; }}});
    rt.window().drive_frames(true);   // the frame clock runs: Tick moves the cursor
    rt.send(App::Msg{App::Output{"\x1b[2J\x1b[H$ "}});
    for (int i = 0; i < 120; ++i) rt.tick();   // anything from before has settled
    bool at_cell = true;
    for (const char ch : std::string{"echo"}) {
        rt.send(App::Msg{E{[](App::Model& m) { m.tab().fx.typed_at = m.time; }}});   // a key went to the pty...
        rt.send(App::Msg{App::Output{std::string(1, ch)}});                           // ...and its echo came back
        const auto& se = rt.model().tab();
        const auto cur = se.term->cursor();
        at_cell = at_cell && std::fabs(se.cur_x - static_cast<float>(cur.col)) < 0.001f && !se.trail.moving;
    }
    ok(at_cell, "a typed key's echo: the cursor is at its cell in the frame that shows it, with no trail");
    rt.tick();
    ok(cli::motion_settled(rt.model()) && !rt.host().frames_on(),
       "...and nothing keeps animating after it (an idle surface is shown a refresh sooner)");
    // a big jump still travels: the glide is for motion you'd lose track of
    rt.send(App::Msg{E{[](App::Model& m) { m.tab().fx.typed_at = m.time; }}});
    rt.send(App::Msg{App::Output{"\x1b[1;60H"}});
    ok(std::fabs(rt.model().tab().cur_x - 59.0f) > 1.0f, "a jump across the row still glides");
    for (int i = 0; i < 120; ++i) rt.tick();
    rt.window().drive_frames(false);
    rt.send(App::Msg{E{[](App::Model& m) { m.cfg.cursor_blink = true; }}});

    // An idle window draws nothing: after ~10 s of blinks with no keys and no
    // output the cursor rests, solid, and no frames are asked for (a fading
    // blink otherwise animated ~40 frames a second forever).
    {
        // kitty's blink: a key restarts its phase. The timer armed before the
        // key is spent (its Blink is dropped), so the cursor stays lit a whole
        // interval after typing instead of a free-running timer hiding it the
        // moment after the key -- and the fade eases (slow at both ends).
        rt.send(App::Msg{E{[](App::Model& m) { m.cfg.blink_style = hand::BlinkStyle::fade; }}});
        const auto armed = rt.model().blink_serial;
        rt.send(App::Msg{App::Typed{"y"}});
        rt.send(App::Msg{App::Blink{armed}});
        ok(rt.model().blink_serial != armed && rt.model().cursor_on,
           "a key restarts the blink: the timer armed before it is spent, the cursor stays lit");
        rt.window().drive_frames(true);
        rt.send(App::Msg{App::Blink{rt.model().blink_serial}});
        std::vector<float> a;
        for (int i = 0; i < 20; ++i) { rt.tick(); a.push_back(rt.model().tab().cur_a); }
        rt.window().drive_frames(false);
        const float first = 1.0f - a[0], mid = a[3] - a[4];
        ok(!rt.model().cursor_on && a.back() == 0.0f && first > 0.0f && first < mid,
           ("the blink eases out (kitty's ease-in-out): it starts slow, speeds up, lands at 0 (" + std::to_string(first) + " then " +
            std::to_string(mid) + ")").c_str());
        rt.send(App::Msg{App::Typed{"z"}});
        // in a window: a blink alone steps on a timer (~30 a second), the display's clock stays off
        for (int i = 0; i < 60; ++i) rt.send(App::Msg{App::Tick{1.0 / 60.0}});   // the key's own motion at rest
        // (alone: no output of late either -- while output streams the fade takes the display's frames, one with the output's)
        rt.send(App::Msg{E{[](App::Model& m) { m.env.blink_timer = true; m.tab().out_ms = -1; }}});
        rt.send(App::Msg{App::Blink{rt.model().blink_serial}});
        const bool lone = hand::frames_wanted_by(rt.model()) == "blink fade" && !rt.host().frames_on();
        for (int i = 0; i < 8; ++i) rt.send(App::Msg{App::Tick{0.033}});
        ok(lone && rt.model().tab().cur_a == 0.0f && hand::frames_wanted_by(rt.model()).empty(),
           "a blink with nothing else moving never runs the display's frame clock, and still lands");
        rt.send(App::Msg{E{[](App::Model& m) { m.env.blink_timer = false; }}});
        // a cursor the program hid blinks through no frames at all, and is whole again when shown
        rt.send(App::Msg{App::Typed{"z"}});
        for (int i = 0; i < 60; ++i) rt.send(App::Msg{App::Tick{1.0 / 60.0}});
        rt.send(App::Msg{App::Output{std::string{"\x1b[?25l"}}});
        for (int i = 0; i < 60; ++i) rt.send(App::Msg{App::Tick{1.0 / 60.0}});
        rt.send(App::Msg{App::Blink{rt.model().blink_serial}});
        const bool unseen = hand::frames_wanted_by(rt.model()).empty();
        rt.send(App::Msg{App::Output{std::string{"\x1b[?25h"}}});
        rt.send(App::Msg{App::Typed{"z"}});
        ok(unseen && rt.model().cursor_on, "a hidden cursor's blink asks for no frames; shown and typed at, it is lit");
        rt.send(App::Msg{App::Typed{"z"}});
    }
    {
        const int n = static_cast<int>(10000.0f / rt.model().cfg.blink_ms) + 2;
        for (int i = 0; i < n; ++i) { rt.send(App::Msg{App::Blink{rt.model().blink_serial}}); for (int k = 0; k < 40; ++k) rt.tick(); }
        ok(rt.model().blinks_idle >= n - 2 && rt.model().cursor_on && rt.model().tab().cur_a == 1.0f && !rt.host().frames_on(),
           "an idle window stops blinking: the cursor rests solid and no frames are drawn");
        rt.send(App::Msg{App::Typed{"x"}});
        ok(rt.model().blinks_idle == 0, "...and a key wakes the blink");
        for (int i = 0; i < n; ++i) rt.send(App::Msg{App::Blink{rt.model().blink_serial}});
        rt.send(App::Msg{App::Output{"done\r\n"}});
        ok(rt.model().blinks_idle == 0, "...and so does output (a resting window has no blink timer to notice it)");
    }
    {   // kitty's keyboard protocol, end to end: what a program hears for a key
        // (the Wayland backend's events: the press with its characters, then
        // the text it typed, marked as the key's)
        const auto bytes = [&](const auto& ev) -> std::string {
            const auto msg = App::on(rt.model(), ev);
            const auto* kb = msg ? std::get_if<hand::msg::KeyboardMsg>(static_cast<const hand::msg::AnyBase*>(&*msg)) : nullptr;
            const auto* t = kb ? std::get_if<App::Typed>(kb) : nullptr;
            return t ? t->bytes : std::string{};
        };
        const auto key = [](Key k, Mods md, char32_t typed, char32_t lower, KeyLocation at = KeyLocation::standard) {
            KeyEvent e{k, md};
            e.location = at;
            e.text = typed;
            e.unshifted = lower;
            e.base = lower;
            return e;
        };
        const auto text = [](const char* s, Mods md = {}) { return TextEvent{s, true, md}; };
        std::string got = bytes(key(Key::x, {}, 'x', 'x')) + bytes(text("x"));
        ok(got == "x", "legacy: a typed key is its text, once");
        got = bytes(key(Key::b, {.alt = true}, 'b', 'b')) + bytes(text("b", {.alt = true}));
        ok(got == "\x1b" "b", "alt+b is ESC b, once (its text is not typed after it)");
        rt.send(App::Msg{App::Output{"\x1b[>1u"}});   // disambiguate
        ok(rt.model().tab().term->kitty_flags() == 1, "a program pushes kitty flags");
        ok(bytes(key(Key::c, {.ctrl = true}, 0, 'c')) == "\x1b[99;5u", "disambiguate: ctrl+c = CSI 99;5 u");
        ok(bytes(key(Key::escape, {}, 0, 0)) == "\x1b[27u", "disambiguate: Escape = CSI 27 u");
        ok(bytes(key(Key::enter, {}, 0, 0)) == "\r", "disambiguate: Enter stays CR");
        got = bytes(key(Key::n7, {}, '7', '7', KeyLocation::keypad)) + bytes(text("7"));
        ok(got == "7", "disambiguate: the keypad's 7 types 7");
        ok(bytes(key(Key::enter, {}, 0, 0, KeyLocation::keypad)) == "\x1b[57414u", "disambiguate: KP_Enter = CSI 57414 u");
        ok(bytes(key(Key::f13, {}, 0, 0)) == "\x1b[57376u", "F13 = CSI 57376 u");
        rt.send(App::Msg{App::Output{"\x1b[>31u"}});   // every enhancement
        got = bytes(key(Key::a, {.shift = true}, 'A', 'a')) + bytes(text("A", {.shift = true}));
        ok(got == "\x1b[97;2;65u", "report-all + text: shift+a = CSI 97;2;65 u, and its text isn't typed again");
        KeyEvent one = key(Key::n1, {.shift = true, .ctrl = true}, 0, '1');
        one.shifted = '!';
        ok(bytes(one) == "\x1b[49:33;6u", "alternate keys: ctrl+shift+1 = CSI 49:33;6 u");
        ok(bytes(key(Key::shift, {}, 0, 0, KeyLocation::right)) == "\x1b[57447;2u", "report-all: the right Shift = CSI 57447;2 u");
        ok(bytes(KeyUpEvent{Key::a, {}, KeyLocation::standard, 'a', 'A', 'a'}) == "\x1b[97;1:3u", "a release = CSI 97;1:3 u");
        KeyEvent held = key(Key::a, {}, 'a', 'a');
        held.repeat = true;
        ok(bytes(held) == "\x1b[97;1:2;97u", "a repeat = CSI 97;1:2;97 u");
        rt.send(App::Msg{App::Output{"\x1b[<u\x1b[<u"}});
        ok(rt.model().tab().term->kitty_flags() == 0 && bytes(KeyUpEvent{Key::a}).empty(), "popped: legacy again, no releases");
    }
}

}  // namespace hand::cli::checks
