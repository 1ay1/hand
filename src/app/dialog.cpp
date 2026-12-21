// hand::App — the dialog: asking before a paste, a tab close or quitting, and
// acting on the answer.
//
//   RequestQuit ──(busy, or close.confirm = always)──▶ Ask{quit}
//   Answer ──▶ Dismiss            nothing happens; the question goes away
//          └─▶ Choose{action}     the action the dialog offered at that index
//   RememberToggle ──▶ the "don't ask again" box

#include "detail.hpp"
#include "fx/fx.hpp"

#include <utility>

namespace hand {

using namespace hand::detail;

namespace {

/// The paste dialog's actions, in the order the view lists them.
enum class PasteAction : std::size_t { cancel = 0, one_line = 1, paste = 2 };

/// Saving quits the app: hand.vibe first (a demo never writes it). Kept
/// tabs (tabs.keep) hand the keeper their screens as they leave: the next
/// window starts from exactly what this one showed.
App::Cmd save_and_quit(Model& m) {
    // a tab closed a moment ago was closed: it ends, it does not outlive the window
    std::vector<App::Cmd> out = end_closed(m);
    m.each_session([&](const Session& se) {
        if (se.pty && se.kept && se.term && se.bytes != se.kept_saved)
            out.push_back(App::Cmd::run(fx::pty_checkpoint, se.pty.share(), se.kept_origin + (se.bytes - se.kept_base), se.term->pack()));
    });
    if (!m.cfg.demo) out.push_back(App::Cmd::run(fx::save_config, m.cfg, m.env.config_path));
    // ...and the tabs and splits as they are now, for the next window
    if (m.env.keeper && m.cfg.tabs_keep && !m.cfg.demo)
        if (std::string blob = window_layout(m); blob != m.layout_saved && blob.find("k:") != std::string::npos)
            out.push_back(App::Cmd::run(fx::save_layout, m.env.keep_address, std::move(blob)));
    out.push_back(App::Cmd::quit());   // in order: checkpoints and hand.vibe, then gone
    return App::Cmd::batch(std::move(out));
}

/// "Don't ask again": the next question of this kind is not asked.
App::Cmd remember(Model& m, Ask::Kind kind) {
    if (kind == Ask::Kind::paste) m.cfg.paste_confirm = PasteConfirm::risky;
    else m.cfg.close_confirm = CloseConfirm::never;
    if (m.cfg.demo) return {};
    return App::Cmd::run(fx::save_config, m.cfg, m.env.config_path);
}

/// A paste as one line: newlines become spaces, nothing runs until enter.
std::string one_line(const std::string& text) {
    std::string one;
    for (const auto& l : split_lines(text)) {
        if (!one.empty() && !l.empty()) one += ' ';
        one += l;
    }
    return one;
}

}  // namespace

App::Cmd App::update(Model& m, RequestQuit) {
    if (m.cfg.close_confirm != CloseConfirm::never && !m.dialog.ask) {
        bool busy = false;
        // a kept tab's program outlives the window (tabs.keep): quitting
        // loses nothing there, so only this window's own shells ask
        m.each_session([&](const Session& s) { busy = busy || (!s.kept && !busy_of(m, s, nullptr).empty()); });
        if (busy || m.cfg.close_confirm == CloseConfirm::always) {
            m.dialog.ask = Ask{.kind = Ask::Kind::quit, .focus = 1};
            return {};
        }
    }
    return save_and_quit(m);
}

App::Cmd App::update(Model& m, RememberToggle) {
    if (m.dialog.ask) m.dialog.ask->remember = !m.dialog.ask->remember;
    return {};
}

App::Cmd App::update(Model& m, DialogFocus f) {
    if (!m.dialog.ask) return {};
    const auto kind = m.dialog.ask->kind;
    const std::size_t n = kind == Ask::Kind::paste || kind == Ask::Kind::clipboard ? 3 : 2;   // the actions it offers
    m.dialog.ask->focus = wrap(m.dialog.ask->focus, f.step, n);
    return {};
}

App::Cmd App::update(Model& m, Answer a) {
    if (!m.dialog.ask) return {};
    const Ask asked = *std::exchange(m.dialog.ask, std::nullopt);
    m.dialog.was = asked;   // what fades out
    const auto* choice = std::get_if<Answer::Choose>(&a.pick);
    const std::size_t action = choice ? choice->action : 0;   // dismissing is cancelling
    const bool yes = action != 0;
    // the tab the question is about, wherever it is now (nullopt: it closed meanwhile)
    const std::optional<std::size_t> at = m.tab_of(asked.sid);
    // "don't ask again": saved before whatever the answer does (a quit saves anyway)
    Cmd saved = yes && asked.remember && asked.kind != Ask::Kind::quit && asked.kind != Ask::Kind::clipboard ? remember(m, asked.kind) : Cmd{};
    if (yes && asked.remember && asked.kind == Ask::Kind::quit) (void)remember(m, asked.kind);
    switch (asked.kind) {
        case Ask::Kind::paste: {
            std::string text = asked.paste;
            if (!yes) return {};
            if (action == std::to_underlying(PasteAction::one_line)) text = one_line(text);
            return Cmd::batch(std::move(saved), update(m, Pasted{std::move(text), Confirm::given}));
        }
        case Ask::Kind::close_tab:
            if (!at) return saved;   // it closed by itself while asked
            if (!yes) return {};
            return Cmd::batch(std::move(saved), asked.pane ? update(m, ClosePane{asked.sid, Confirm::given})
                                                           : update(m, CloseTab{TabIndex{*at}, Confirm::given}));
        case Ask::Kind::quit:
            return yes ? save_and_quit(m) : Cmd{};
        case Ask::Kind::clipboard:
            return clipboard_answer(m, asked, action);
    }
    return {};
}

}  // namespace hand
