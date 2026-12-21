// hand::cli::checks — the clipboard as programs ask for it: OSC 52 and kitty's
// OSC 5522 (xibe's ctrl+v over ssh reads the image you copied), the paste
// key that grants a read, paste events (mode 5522) and their one-time
// password, the question when nothing grants it, and writes of every type.

#include "suites.hpp"

#include "../../app/detail.hpp"

#include <toe/term/clipboard.hpp>

#include <chrono>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace hand::cli::checks {

using namespace mayag;

namespace {

bool shows_text(Runtime& rt, std::string_view s) {
    const std::function<bool(const Node&)> walk = [&](const Node& n) {
        if (n.kind() == NodeKind::text && n.text().find(s) != std::string_view::npos) return true;
        for (const auto& k : n.children()) if (walk(k)) return true;
        return false;
    };
    for (const auto& o : rt.host().overlays().items()) if (walk(o.content)) return true;
    return walk(rt.tree());
}

}  // namespace

void clipboard(Runtime& rt, Vec2, Check& ok) {
    using A = hand::App;
    using E = mayag::Edit<A::Model>;
    using K = mayag::Key;
    using toe::term::base64;
    const std::string ST = "\x1b\\";
    const hand::Config cfg0 = rt.model().cfg;
    rt.send(A::Msg{A::NewTab{}});
    for (int i = 0; i < 10; ++i) rt.tick();
    // what goes to the program is held while it "starts": the checks read it
    // there (a running one would have it written away within the step)
    rt.send(A::Msg{E{[](A::Model& m) {
        m.tab().starting = true;
        m.tab().launch.reset();
    }}});
    const hand::SessionId sid = rt.model().tab().sid;
    const auto clear = [&] { rt.send(A::Msg{E{[](A::Model& m) { m.tab().input.clear(); m.tab().paste_key_ms = -1; }}}); };
    const auto out = [&](const std::string& s) { rt.send(A::Msg{A::Output{s}}); };
    const auto input = [&] { return rt.model().tab().input; };
    const std::string png = std::string("\x89PNG\r\n\x1a\n", 8) + std::string(6000, '\x07');
    rt.window().set_clipboard_data({{"image/png", png}, {"text/plain", "hello"}});
    const std::string xibe_read = "\x1b]5522;type=read;" + base64("image/png image/jpeg image/webp image/gif text/plain") + ST;

    clear();
    out("\x1b[?5522$p");
    ok(rt.model().tab().term->paste_events() == false && input() == "\x1b[?5522;2$y",
       "DECRQM 5522: hand says it speaks kitty's clipboard (xibe then asks for images)");
    rt.window().drive_frames(true);   // the question eases in: drawn only with frames

    // ── unasked: the question ───────────────────────────────────────────
    clear();
    out("\x1b]52;c;?\a");
    for (int i = 0; i < 20; ++i) rt.tick();
    const auto* ask = rt.model().dialog.ask ? &*rt.model().dialog.ask : nullptr;
    ok(ask && ask->kind == hand::Ask::Kind::clipboard && ask->sid == sid && input().find("]52;") == std::string::npos &&
           shows_text(rt, "wants to read your clipboard") && shows_text(rt, "an image (png) and text"),
       "a read nobody asked for: the window asks, naming what is on the clipboard (not what it says), and nothing is sent yet");
    rt.send(A::Msg{A::Answer::choose(0)});
    ok(input() == "\x1b]52;c;\a", "deny: OSC 52 gets nothing");

    // ── a paste key: the program's own paste, granted ───────────────────
    clear();
    rt.press_key(K::v, Mods{.ctrl = true});
    ok(rt.model().tab().paste_key_ms >= 0, "ctrl+v goes to the program, and hand notes it was a paste key");
    rt.send(A::Msg{E{[](A::Model& m) { m.tab().input.clear(); }}});
    out(xibe_read);
    ok(!rt.model().dialog.ask && input() == toe::term::osc5522_read_reply({{"image/png", png}, {"text/plain", "hello"}}),
       "...so xibe's OSC 5522 read right after it gets the image and the text at once, chunked, no question");
    rt.send(A::Msg{E{[](A::Model& m) { m.tab().input.clear(); }}});
    out("\x1b]52;c;?\a");
    ok(input() == "\x1b]52;c;aGVsbG8=\a", "...and an OSC 52 read (an older program, tmux's) gets the text");

    // ── listing the types never asks ────────────────────────────────────
    clear();
    out("\x1b]5522;type=read:id=x1;" + base64(".") + ST);
    ok(!rt.model().dialog.ask && input() == toe::term::osc5522_list_reply({"image/png", "text/plain"}, "x1"),
       "which types there are: answered unasked (kitty's spec), the id sent back");

    // ── paste events: hand's paste sends the types and a one-time password ──
    clear();
    out("\x1b[?5522h");
    rt.press_key(K::v, Mods{.shift = true, .ctrl = true});
    for (int i = 0; i < 5; ++i) rt.tick();
    const std::string pw = rt.model().tab().paste_pw;
    ok(rt.model().tab().term->paste_events() && pw.size() == 32 &&
           rt.model().tab().input.find(toe::term::osc5522_paste_event({"image/png", "text/plain"}, pw)) != std::string::npos,
       "mode 5522: ctrl+shift+v sends the clipboard's types with a one-time password, not the text");
    clear();
    const std::string with_pw = "\x1b]5522;type=read:pw=" + base64(pw) + ":name=" + base64("Paste event") + ";" + base64("image/png") + ST;
    out(with_pw);
    ok(!rt.model().dialog.ask && input() == toe::term::osc5522_read_reply({{"image/png", png}}), "...its read with that password: granted");
    clear();
    out(with_pw);
    for (int i = 0; i < 5; ++i) rt.tick();
    ok(rt.model().dialog.ask && rt.model().dialog.ask->kind == hand::Ask::Kind::clipboard, "...once: the same password again is asked about");
    rt.send(A::Msg{A::Answer::choose(0)});
    ok(input() == "\x1b]5522;type=read:status=EPERM\x1b\\", "...and denied: EPERM");
    out("\x1b[?5522l");

    // ── always, for this tab ────────────────────────────────────────────
    clear();
    out("\x1b]5522;type=read;" + base64("text/plain") + ST);
    for (int i = 0; i < 5; ++i) rt.tick();
    rt.send(A::Msg{A::Answer::choose(2)});
    const bool first = input() == toe::term::osc5522_read_reply({{"text/plain", "hello"}});
    clear();
    out("\x1b]5522;type=read;" + base64("text/plain") + ST);
    ok(first && !rt.model().dialog.ask && input() == toe::term::osc5522_read_reply({{"text/plain", "hello"}}) && rt.model().tab().clip_trusted,
       "'always, this tab': this read and every later one go through");
    rt.send(A::Msg{E{[](A::Model& m) { m.tab().clip_trusted = false; }}});

    // ── clipboard_read = never ──────────────────────────────────────────
    rt.send(A::Msg{E{[](A::Model& m) { m.cfg.clipboard_read = hand::ClipboardRead::never; }}});
    clear();
    rt.press_key(K::v, Mods{.ctrl = true});
    rt.send(A::Msg{E{[](A::Model& m) { m.tab().input.clear(); }}});
    out(xibe_read);
    ok(!rt.model().dialog.ask && input() == "\x1b]5522;type=read:status=EPERM\x1b\\", "clipboard_read never: refused even after a paste key");
    rt.send(A::Msg{E{[cfg0](A::Model& m) { m.cfg.clipboard_read = cfg0.clipboard_read; }}});

    // ── writes: every type at once ──────────────────────────────────────
    clear();
    const std::string shot = std::string("\x89PNG", 4) + std::string(9000, 'z');
    const std::string b = base64(shot);
    out("\x1b]5522;type=write:id=w" + ST + "\x1b]5522;type=wdata:mime=" + base64("image/png") + ";" + b.substr(0, 5000) + ST);
    out("\x1b]5522;type=wdata:mime=" + base64("image/png") + ";" + b.substr(5000) + ST + "\x1b]5522;type=walias:mime=" +
        base64("image/png") + ";" + base64("image/x-png") + ST + "\x1b]5522;type=wdata:mime=" + base64("text/plain") + ";" + base64("a shot") + ST +
        "\x1b]5522;type=wdata" + ST);
    const auto& items = rt.window().clipboard_items();
    const auto has = [&](std::string_view mime, const std::string& data) {
        for (const auto& it : items) if (it.mime == mime && it.data == data) return true;
        return false;
    };
    ok(input() == "\x1b]5522;type=write:status=DONE:id=w\x1b\\" && has("image/png", shot) && has("image/x-png", shot) && has("text/plain", "a shot") &&
           rt.window().get_clipboard() == "a shot",
       "OSC 5522 write: the image, its alias and its text on the clipboard together; DONE");

    // ── the question goes with its tab ─────────────────────────────────
    clear();
    out("\x1b]52;c;?\a");
    for (int i = 0; i < 5; ++i) rt.tick();
    const bool asked = rt.model().dialog.ask.has_value();
    rt.send(A::Msg{A::Answer::choose(1)});
    ok(asked && input() == "\x1b]52;c;YSBzaG90\a", "allow once: the text, once");

    rt.send(A::Msg{E{[](A::Model& m) { m.tab().input.clear(); m.tab().starting = false; }}});
    rt.send(A::Msg{A::CloseTab{hand::TabIndex{rt.model().active()}, hand::Confirm::given}});
    rt.send(A::Msg{E{[cfg0](A::Model& m) { m.cfg = cfg0; }}});
    for (int i = 0; i < 20; ++i) rt.tick();
    rt.window().drive_frames(false);
}

}  // namespace hand::cli::checks
