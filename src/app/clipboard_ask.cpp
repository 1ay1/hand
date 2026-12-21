// hand::App — the clipboard, as a program asks for it: OSC 52 and kitty's
// OSC 5522, here or over ssh (xibe's ctrl+v, vim's "+p, a shell's paste
// helper). toe parses; this decides and answers.
//
// A read goes through at once when it is plainly the user's:
//   * a paste key (ctrl+v, alt+v) went to that tab a moment ago -- the
//     program is answering it (xibe: "read the image you just pasted");
//   * it carries the one-time password of the paste event hand sent it
//     (mode 5522: hand's paste sends the types, the program picks);
//   * the tab is trusted ("always, for this tab"), or the program's own
//     password was (kitty's pw=: an editor's, for its whole run);
//   * clipboard_read = allow.
// Listing the types (a read of ".") never asks (the spec). Anything else is
// asked about, naming the program and what is on the clipboard -- never its
// contents. Writes (OSC 5522: an image, a file and its text) go straight on
// the clipboard from the tab in front, as OSC 52 copies do.

#include "detail.hpp"

#include <toe/term/clipboard.hpp>

#include <algorithm>
#include <cstdio>

namespace hand {

using namespace mayag;
using namespace mayag::dsl;
using namespace hand::detail;

namespace {

constexpr std::int64_t kPasteKeyMs = 8000;   // a paste key to the read it causes (a slow link's round trip too)
constexpr std::int64_t kPastePwMs = 60000;   // a paste event's password, before it lapses

/// What a read is answered with when it may not have the clipboard.
std::string refusal(const ClipAsk& a, std::string_view why) {
    if (a.kitty) return toe::term::osc5522_status("read", why, a.id);
    return toe::term::osc52_reply(a.targets, {}, a.bel);   // OSC 52 has no error: nothing
}

/// The answer, in the dialect asked.
std::string reply(const ClipAsk& a, const ClipboardData& d) {
    if (!a.kitty) {
        for (const auto& it : d.items)
            if (clip_text_type(it.mime)) return toe::term::osc52_reply(a.targets, it.data, a.bel);
        return toe::term::osc52_reply(a.targets, {}, a.bel);
    }
    if (a.list_only()) return toe::term::osc5522_list_reply(d.types, a.id);
    std::vector<std::pair<std::string, std::string>> items;
    for (const auto& it : d.items)
        if (!it.data.empty() || clip_text_type(it.mime)) items.emplace_back(it.mime, it.data);
    if (items.empty()) return toe::term::osc5522_status("read", "ENOSYS", a.id);   // none of those types on it
    return toe::term::osc5522_read_reply(items, a.id);
}

bool granted(const Model& m, Session& se, const ClipAsk& a) {
    if (m.cfg.clipboard_read == ClipboardRead::allow || se.clip_trusted) return true;
    if (!a.pw.empty()) {
        if (a.pw == se.paste_pw && se.paste_pw_ms >= 0 && m.wall_ms - se.paste_pw_ms < kPastePwMs) {
            se.paste_pw.clear();   // one time
            return true;
        }
        if (std::ranges::find(se.clip_pws, a.pw) != se.clip_pws.end()) return true;
    }
    return se.paste_key_ms >= 0 && m.wall_ms - se.paste_key_ms < kPasteKeyMs;
}

/// What a read needs from the window: the types alone, or those types' data.
App::Cmd read_for(SessionId sid, ClipAsk a, bool asking) {
    std::vector<std::string> wanted;
    if (!asking && !a.list_only()) wanted = a.kitty ? a.mimes : std::vector<std::string>{"text/plain"};
    return ReadClipboardData<App::Msg>{std::move(wanted), [sid, a = std::move(a), asking](ClipboardData d) -> App::Msg {
                                           return App::ClipboardGot{.sid = sid, .ask = a, .data = std::move(d), .asking = asking};
                                       }};
}

std::string hex64(std::uint64_t x) {
    char b[17];
    std::snprintf(b, sizeof b, "%016llx", static_cast<unsigned long long>(x));
    return b;
}
std::uint64_t mix(std::uint64_t x) {   // splitmix64
    x += 0x9E3779B97F4A7C15ull;
    x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ull;
    x = (x ^ (x >> 27)) * 0x94D049BB133111EBull;
    return x ^ (x >> 31);
}

}  // namespace

/// What a tab's program asked of the clipboard in one chunk of output.
App::Cmd detail::clipboard_effects(Model& m, Session& se, Effects& fx, bool front) {
    std::vector<App::Cmd> cmds;
    for (ClipPut& p : fx.clip_puts) {
        if (!front) {   // a tab out of sight does not take the clipboard
            se.input += toe::term::osc5522_status("write", "EPERM", p.id);
            continue;
        }
        std::vector<ClipItem> items;
        for (auto& [mime, data] : p.items) items.push_back(ClipItem{mime, data});
        for (const auto& [alias, target] : p.aliases)
            for (const auto& [mime, data] : p.items)
                if (mime == target) { items.push_back(ClipItem{alias, data}); break; }
        cmds.push_back(WriteClipboardData{std::move(items)});
        se.input += toe::term::osc5522_status("write", "DONE", p.id);
    }
    for (ClipAsk& a : fx.clip_asks) {
        if (m.cfg.clipboard_read == ClipboardRead::never && !a.list_only()) { se.input += refusal(a, "EPERM"); continue; }
        if (a.list_only() || granted(m, se, a)) { cmds.push_back(read_for(se.sid, std::move(a), false)); continue; }
        // asked about: one question at a time, and one read waiting for it
        if (m.dialog.ask) { se.input += refusal(a, "EBUSY"); continue; }
        cmds.push_back(read_for(se.sid, std::move(a), true));
    }
    return App::Cmd::batch(std::move(cmds));
}

App::Cmd App::update(Model& m, ClipboardGot g) {
    Session* se = m.session(g.sid);
    if (se == nullptr) return {};   // the tab closed meanwhile
    if (!g.asking) {
        se->input += reply(g.ask, g.data);
        return {};
    }
    if (m.dialog.ask) { se->input += refusal(g.ask, "EBUSY"); return {}; }
    if (g.data.types.empty()) { se->input += reply(g.ask, g.data); return {}; }   // nothing to give: no question
    m.dialog.ask = Ask{.kind = Ask::Kind::clipboard, .sid = g.sid, .focus = 1, .clip = std::move(g.ask), .clip_types = std::move(g.data.types)};
    return {};
}

/// The answer to "may it read the clipboard?": 0 no, 1 this once, 2 always (this tab).
App::Cmd detail::clipboard_answer(Model& m, const Ask& asked, std::size_t action) {
    Session* se = m.session(asked.sid);
    if (se == nullptr) return {};
    if (action == 0) { se->input += refusal(asked.clip, "EPERM"); return {}; }
    if (action == 2) {
        se->clip_trusted = true;
        if (!asked.clip.pw.empty() && asked.clip.pw != se->paste_pw) se->clip_pws.push_back(asked.clip.pw);
    }
    return read_for(asked.sid, asked.clip, false);
}

App::Cmd App::update(Model&, PasteReq) {
    // the text, and which types are there: a program with paste events gets those
    return ReadClipboardData<Msg>{{"text/plain"}, [](ClipboardData d) -> Msg { return PasteGot{std::move(d)}; }};
}

App::Cmd App::update(Model& m, PasteGot g) {
    std::string text;
    for (auto& it : g.data.items)
        if (clip_text_type(it.mime)) { text = std::move(it.data); break; }
    Session& se = m.tab();
    // mode 5522: the types and a one-time password, not the text -- it reads
    // what it wants (xibe: the image) unasked. Not while a question has the keys.
    if (!takes_answer(m) && !m.dialog.ask && (se.pty || se.starting) && se.term && se.term->paste_events() && !g.data.types.empty() &&
        place_down(m, se) == nullptr && !taken_elsewhere(m, se)) {
        se.paste_pw = hex64(mix(m.env.entropy ^ se.sid.get() ^ (++m.clip_serial << 20) ^ static_cast<std::uint64_t>(m.wall_ms))) +
                      hex64(mix(m.env.entropy + m.clip_serial));
        se.paste_pw_ms = m.wall_ms;
        se.term->select_clear();
        se.term->scroll_to_bottom();
        se.input += toe::term::osc5522_paste_event(g.data.types, se.paste_pw);
        return {};
    }
    if (text.empty()) {
        // an image (a screenshot) and no text: say how it gets in, rather than nothing
        const bool picture = std::ranges::any_of(g.data.types, [](const std::string& t) { return t.starts_with("image/"); });
        if (picture) {
            m.toast.card = Toast{.title = "an image is on the clipboard",
                                 .body = "a program that reads it takes it with its own paste key (xibe: ctrl+v)",
                                 .kind = Toast::Kind::info};
            ++m.toast.serial;
        }
        return {};
    }
    return update(m, Pasted{std::move(text)});
}

}  // namespace hand
