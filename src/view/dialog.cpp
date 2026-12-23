// hand::view — the dialog over the window: the paste guard, closing a tab,
// quitting (term_dialog; built while asking, kept while it fades out).

#include "view.hpp"

#include <mayag/widget/term_dialog.hpp>

#include <algorithm>
#include <cctype>

namespace hand::view {

using namespace mayag;
using namespace mayag::dsl;
using namespace hand::detail;

namespace {

/// The paste guard: what is about to be pasted, risky lines flagged.
TermDialogSpec paste_dialog(const Ctx& c, const Model& m, const Ask& a) {
    using T = DialogAction::Tone;
    TermDialogSpec d;
    std::string body = a.paste;
    while (!body.empty() && (body.back() == '\n' || body.back() == '\r')) body.pop_back();
    const auto lines = split_lines(body);
    int flagged = 0;
    for (std::size_t i = 0; i < lines.size(); ++i) {
        const Risk r = risk_of(lines[i]);
        flagged += r.flag ? 1 : 0;
        if (i < 8) d.preview.push_back({lines[i], r.flag, r.note});
    }
    d.preview_more = std::max(static_cast<int>(lines.size()) - 8, 0);
    const std::string proc = fg_process(m.tab());
    d.tag = flagged ? "CAREFUL" : "PASTE";
    d.tone = flagged ? c.theme.danger : c.theme.warning;
    d.title = "Paste " + std::to_string(lines.size()) + (lines.size() == 1 ? " line" : " lines") +
              (proc.empty() ? std::string{"?"} : " into " + proc + "?");
    d.body = flagged ? std::to_string(flagged) + (flagged == 1 ? " line looks" : " lines look") + " dangerous \u2014 read before it runs."
           : m.tab().term->bracketed() ? proc + " will hold it for editing; nothing runs until you press enter."
                                 : "This program did not ask for bracketed paste: each line runs as it lands.";
    d.meta = std::to_string(lines.size()) + "L \u00B7 " + std::to_string(a.paste.size()) + " bytes";
    d.actions = {{"cancel", "esc", T::normal}, {"one line", "\u21E7\u23CE", T::normal},
                 {"paste", "\u23CE", flagged ? T::danger : T::primary}};
    d.remember = m.cfg.paste_confirm == PasteConfirm::multiline ? "only ask for risky pastes" : "";
    return d;
}

/// A program asks to read the clipboard: which program, in which tab (and
/// on which machine), and what kind of thing is on the clipboard -- never
/// the thing itself.
TermDialogSpec clipboard_dialog(const Ctx& c, const Model& m, const Ask& a) {
    using T = DialogAction::Tone;
    TermDialogSpec d;
    const Session* s = m.session(a.sid);
    const std::optional<std::size_t> at = m.tab_of(a.sid);
    std::string who = s ? fg_process(*s) : std::string{};
    const bool known = !(who.empty() || is_shell(who) || who == "ssh" || who == "mosh" || who == "et");
    if (!known) who = "A program";   // over ssh: one there, unnamed
    std::string where;
    if (s != nullptr && s->remote) where = s->remote->alias;
    else if (s != nullptr && !s->place.empty()) where = s->place;
    d.icon = Icon::copy;
    d.tag = where.empty() ? "CLIPBOARD" : "CLIPBOARD \u00B7 " + where;
    d.tone = c.theme.warning;
    d.title = who + (where.empty() ? "" : " on " + where) + " wants to read your clipboard";
    // what it would get, by kind
    std::vector<std::string> kinds;
    const auto add = [&](std::string k) { if (std::ranges::find(kinds, k) == kinds.end()) kinds.push_back(std::move(k)); };
    for (const auto& t : a.clip_types) {
        if (t.starts_with("image/")) add("an image (" + t.substr(6) + ")");
        else if (t == "text/uri-list") add("copied files");
        else if (t == "text/html") add("formatted text");
        else if (t.starts_with("text/")) add("text");
    }
    std::string what;
    for (std::size_t i = 0; i < kinds.size(); ++i) what += (i == 0 ? "" : i + 1 == kinds.size() ? " and " : ", ") + kinds[i];
    d.body = (what.empty() ? std::string{"What you copied"} : "The clipboard holds " + what + ".") +
             " It asked by itself, not after a paste key in its tab.";
    if (at) d.preview.push_back({"tab " + std::to_string(*at + 1) + (known ? "  \u276F " + who : s != nullptr && !s->title.empty() && s->title != "hand" ? "  " + s->title : std::string{}), false, {}});
    if (!a.clip.name.empty()) d.preview.push_back({"it says it is \u201C" + a.clip.name + "\u201D", false, {}});
    d.actions = {{"deny", "esc", T::normal}, {"allow once", "\u23CE", T::primary}, {"always, this tab", "a", T::normal}};
    return d;
}

/// Close a tab / quit: what is still running in it.
TermDialogSpec close_dialog(const Ctx& c, const Model& m, const Ask& a) {
    using T = DialogAction::Tone;
    TermDialogSpec d;
    const bool quit = a.kind == Ask::Kind::quit;
    std::vector<std::size_t> which;
    if (quit) for (std::size_t i = 0; i < m.tab_count(); ++i) which.push_back(i);
    const std::optional<std::size_t> at = m.tab_of(a.sid);   // where that tab is now (it may have moved)
    if (!quit && a.pane) {   // one pane of a split tab
        const Session* s = m.session(a.sid);
        std::string el;
        const std::string what = s ? busy_of(m, *s, &el) : std::string{};
        d.preview.push_back({"pane  " + (what.empty() ? std::string{"(idle)"} : "\u276F " + what), false, el});
        d.tag = "CLOSE";
        d.tone = c.theme.danger;
        d.title = "Close this pane?";
        d.body = what.empty() ? "Nothing is running in it." : "Something is still running \u2014 closing ends it.";
        d.actions = {{"cancel", "esc", T::normal}, {"close pane", "\u23CE", T::danger}};
        d.remember = "don't ask again";
        return d;
    }
    if (!quit && at) which.push_back(*at);
    int busy = 0;
    for (std::size_t i : which) {
        std::string el;
        const std::string what = busy_of(m, m.at(i), &el);
        if (what.empty() && quit) continue;
        busy += what.empty() ? 0 : 1;
        d.preview.push_back({"tab " + std::to_string(i + 1) + "  " + (what.empty() ? std::string{"(idle)"} : "\u276F " + what), false, el});
    }
    d.tag = quit ? "QUIT" : "CLOSE";
    d.tone = c.theme.danger;
    d.title = quit ? "Quit hand?" : "Close tab " + std::to_string(at.value_or(0) + 1) + "?";
    d.body = busy == 0 ? (quit ? "Every tab closes with it." : "Nothing is running in it.")
           : busy == 1 ? "Something is still running \u2014 closing ends it."
                       : std::to_string(busy) + " tabs still have something running \u2014 closing ends them.";
    d.meta = quit ? std::to_string(m.tab_count()) + (m.tab_count() == 1 ? " tab" : " tabs") : "";
    d.actions = {{"cancel", "esc", T::normal}, {quit ? "quit" : "close tab", "\u23CE", T::danger}};
    d.remember = "don't ask again";
    return d;
}

/// ssh's words, trimmed of the prompt's tail (": ", "?").
std::string trimmed(std::string s) {
    while (!s.empty() && (s.back() == ' ' || s.back() == ':' || s.back() == '\n' || s.back() == '\r')) s.pop_back();
    return s;
}

bool says(const std::string& s, std::string_view w) {
    return std::ranges::search(s, w, [](char a, char b) { return std::tolower(static_cast<unsigned char>(a)) == b; }).begin() != s.end();
}

/// ssh asking on a place's behalf (kept::Question): a password, a key's
/// passphrase, a code, a new host key. Over everything, like the dialog;
/// what is typed for a secret is never drawn, only counted.
void question(const Ctx& c, const Model& m, const kept::Question& q) {
    using T = DialogAction::Tone;
    using K = kept::Question::Kind;
    TermDialogSpec d;
    d.icon = Icon::key;
    d.tag = "SSH \u00B7 " + q.place;
    const std::size_t n = m.ssh.questions.size();
    d.meta = n > 1 ? "1 of " + std::to_string(n) : "";
    const std::string text = trimmed(q.text);
    switch (q.kind) {
        case K::secret:
        case K::visible: {
            d.title = says(text, "passphrase") ? "Unlock your key for " + q.place
                    : says(text, "code") || says(text, "otp") || says(text, "token") || says(text, "verification") ? q.place + " wants a code"
                    : says(text, "pin") ? "Your key's PIN, for " + q.place
                                        : "Sign in to " + q.place;
            d.body = text;
            const std::string& typed = m.ssh.draft;
            std::string shown;
            if (q.kind == K::visible) shown = typed;
            else   // one dot a character, not a byte (no more than fit)
                for (std::size_t i = 0, k = 0; i < typed.size() && k < 48; ++i)
                    if ((static_cast<unsigned char>(typed[i]) & 0xC0U) != 0x80U) {
                        shown += "\u2022";
                        ++k;
                    }
            // (a password or a passphrase is given again when the link is made again, from the
            // keeper's memory; a code is good once)
            const bool lasting = (says(text, "password") || says(text, "passphrase")) && !says(text, "code") && !says(text, "otp") && !says(text, "one-time");
            if (q.kind == K::secret && lasting) d.body += " \u00B7 asked once a session";
            d.field = DialogField{.text = std::move(shown),
                                  .placeholder = q.kind != K::secret ? "type the answer"
                                                 : lasting           ? "never shown \u00B7 remembered for this session, never on disk"
                                                                     : "never shown \u00B7 never saved"};
            d.actions = {{"cancel", "esc", T::normal}, {q.kind == K::secret ? "sign in" : "answer", "\u23CE", T::primary}};
            d.focused = 1;
            break;
        }
        case K::confirm: {   // a new host key: its fingerprint, to compare
            d.tone = c.theme.warning;
            d.title = "First time on " + q.place;
            d.body = "ssh has not seen this machine's key before. Compare the fingerprint with the one it shows, then trust it.";
            // the key, whole (it is what is compared), then what else ssh knows;
            // its preamble and its question are what the title and buttons say
            constexpr std::string_view kFp = " key fingerprint is ";
            for (const std::string& l : split_lines(text)) {
                if (l.empty() || says(l, "are you sure") || says(l, "authenticity of host")) continue;
                if (const auto at = l.find(kFp); at != std::string::npos) {
                    std::string fp = l.substr(at + kFp.size());
                    while (!fp.empty() && fp.back() == '.') fp.pop_back();
                    d.preview.insert(d.preview.begin(), {l.substr(0, at) + "  " + fp, false, {}});
                } else {
                    d.preview.push_back({l, false, {}});
                }
            }
            d.actions = {{"cancel", "esc", T::normal}, {"trust and connect", "\u23CE", T::primary}};
            d.focused = 1;
            break;
        }
        case K::notice:   // touch your key: nothing to answer
            d.title = text.empty() ? q.place + " is waiting" : text;
            d.body = "ssh goes on by itself once this is done.";
            d.actions = {{"hide", "esc", T::normal}};
            break;
    }
    d.width = std::min(560.0f, m.area.x - 40.0f);
    d.appear = m.ssh.asked_t;
    c.overlay(Overlay{.content = term_dialog(c, "question", d), .id = part_id("question", part_menu),
                      .placement = Placement::centered, .dismiss = Dismiss::never, .layer = 39, .scrim = 0.35f * d.appear});
}

}  // namespace

void dialog(const Ctx& c, const Model& m) {
    if (const kept::Question* q = asking(m); q != nullptr && !m.dialog.ask) question(c, m, *q);
    if (m.dialog.t <= 0.0f) return;
    const Ask& a = m.dialog.ask ? *m.dialog.ask : m.dialog.was;   // closing: the last question fades out
    TermDialogSpec d = a.kind == Ask::Kind::paste ? paste_dialog(c, m, a) : a.kind == Ask::Kind::clipboard ? clipboard_dialog(c, m, a) : close_dialog(c, m, a);
    d.focused = static_cast<int>(a.focus);
    d.remember_on = a.remember;
    d.width = std::min(600.0f, m.area.x - 40.0f);
    d.appear = m.dialog.t;
    c.overlay(Overlay{.content = term_dialog(c, "ask", d), .id = part_id("ask", part_menu),
                      .placement = Placement::centered, .dismiss = Dismiss::never, .layer = 40,
                      .scrim = 0.45f * m.dialog.t, .passthrough = !m.dialog.ask.has_value()});
}

}  // namespace hand::view
