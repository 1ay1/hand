// hand::App — the keyboard into messages: chords, text, the input method.
//
// The order of the checks is the order of who owns the keyboard: the hosts
// tab, the settings tab, the dialog, copy mode, hints, search -- and only
// then the shell. A key that a layer above takes
// never reaches the one below; one it does not want falls through.

#include "detail.hpp"

#include <hand/core/shell.hpp>

#include <mayag/widget/ssh.hpp>
#include <mayag/widget/ssh_manager.hpp>
#include <mayag/widget/term_dialog.hpp>
#include <mayag/widget/toast.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>

namespace hand {

using namespace mayag;
using namespace mayag::dsl;
using namespace hand::detail;

/// The Theme page's keys: its open field first, then the palette under the
/// arrows, undo, and delete for "back to the base scheme's".
static std::optional<App::Msg> theme_key(const Model& m, Key key, Mods md) {
    using D = App::ThemeAct::Do;
    using A = App::ThemeAct;
    const auto& ed = m.settings.theme;
    if (ed.field != ThemeEditor::Field::none) {
        if (key == Key::escape) return A{.what = D::field, .slot = 0};
        if (key == Key::enter) return A{.what = D::commit};
        if (key == Key::backspace) return A{.what = D::erase};
        if (!md.ctrl && !md.super && !md.alt) return App::Swallow{};
        return std::nullopt;
    }
    // the chips in reading order: the scheme's six, then normal and bright
    static constexpr int kOrder[] = {17, 16, 18, 19, 20, 21, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15};
    const int at = static_cast<int>(std::ranges::find(kOrder, ed.slot) - std::begin(kOrder));
    const auto go = [](int i) { return App::Msg{A{.what = D::pick, .slot = kOrder[std::clamp(i, 0, 21)]}}; };
    if ((md.ctrl || md.super) && key == Key::z) return A{.what = md.shift ? D::redo : D::undo};
    if ((md.ctrl || md.super) && key == Key::y) return A{.what = D::redo};
    // a scheme from another terminal, pasted; this one copied out (as hand.vibe writes it)
    if ((md.ctrl || md.super) && !md.alt && key == Key::v) return A{.what = D::paste};
    if ((md.ctrl || md.super) && !md.alt && key == Key::c) return A{.what = D::copy};
    // the picker from the keyboard: shift+arrows hue and value, alt+arrows saturation;
    // a run of nudges is one undo step (held), ended by any other act
    const bool lr = key == Key::left || key == Key::right, ud = key == Key::up || key == Key::down;
    const float sign = key == Key::right || key == Key::up ? 1.0f : -1.0f;
    if (md.shift && !md.ctrl && !md.super && !md.alt && (lr || ud)) {
        A a{.what = D::hsv, .h = ed.h, .s = ed.s, .v = ed.v, .held = true};
        if (lr) a.h += sign * 2.0f; else a.v += sign * 0.01f;
        return a;
    }
    if (md.alt && !md.ctrl && !md.super && !md.shift && (lr || ud))
        return A{.what = D::hsv, .h = ed.h, .s = ed.s + sign * 0.01f, .v = ed.v, .held = true};
    // a new scheme: ctrl+r (⌘R), held down to roll through them
    if ((md.ctrl || md.super) && !md.alt && key == Key::r) return A{.what = md.shift ? D::from_colour : D::randomize};
    if (md.ctrl || md.super || md.alt) return std::nullopt;
    switch (key) {
        case Key::left: return go(at - 1);
        case Key::right: return go(at + 1);
        case Key::down: return go(at < 6 ? 6 : at + 8 > 21 ? at : at + 8);
        case Key::up: return go(at < 6 ? at : at < 14 ? 0 : at - 8);
        case Key::del: case Key::backspace: return A{.what = D::revert_slot};
        case Key::enter: return A{.what = D::field, .slot = 1};
        default: return std::nullopt;
    }
}

/// The Mac's ⌘ shortcuts, as the chord hand already binds for the same
/// action -- one implementation each. ⌘ never reaches the shell (it has no
/// encoding), so a ⌘ key that maps to nothing is simply consumed.
static std::optional<KeyEvent> mac_chord(const KeyEvent& k);

/// The window's own chords -- tabs (new, close, switch, move), settings, the
/// hosts, zoom. A page that takes the keyboard (the hosts) lets these
/// through and keeps the rest.
static bool window_chord(const App::Model& m, const KeyEvent& k_in) {
    const auto mac = mac_chord(k_in);
    const KeyEvent k = mac && mac->key != Key::unknown ? *mac : k_in;
    const Mods md = k.mods;
    const bool cs = md.ctrl && md.shift && !md.alt && !md.super;
    if (cs && (k.key == Key::t || k.key == Key::w || k.key == Key::r || k.key == Key::d || k.key == Key::h || k.key == Key::l || k.key == Key::tab || k.key == Key::left ||
               k.key == Key::right || k.key == Key::page_up || k.key == Key::page_down))
        return true;
    if (md.ctrl && !md.alt && !md.super && (k.key == Key::tab || k.key == Key::page_up || k.key == Key::page_down)) return true;
    if (md.ctrl && !md.shift && !md.alt && k.key == Key::comma) return true;                                      // settings
    if (md.ctrl && !md.alt && (k.key == Key::equal || k.key == Key::minus || k.key == Key::n0)) return true;   // zoom
    if (md.alt && !md.ctrl && !md.shift && !md.super && k.key >= Key::n1 && k.key <= Key::n9 && m.tab_count() > 1) return true;
    if (k.key == Key::alt && m.tab_count() > 1) return true;   // hold alt: the tab numbers
    return false;
}

static std::optional<KeyEvent> mac_chord(const KeyEvent& k) {
    const Mods md = k.mods;
    if (!md.mac() || !md.super || md.ctrl) return std::nullopt;   // the PC's Super is the desktop's, never ours
    const auto as = [&](Key key, Mods mods) { mods.keymap = md.keymap; return KeyEvent{key, mods, k.repeat}; };
    const Mods cs{.shift = true, .ctrl = true}, c{.ctrl = true};
    // ⌘⌥ arrows: the pane that way (as ctrl+alt+arrow)
    if (md.alt && (k.key == Key::left || k.key == Key::right || k.key == Key::up || k.key == Key::down))
        return as(k.key, {.ctrl = true, .alt = true});
    switch (k.key) {
        case Key::d: return as(md.shift ? Key::o : Key::e, cs);  // split: beside (⌘D) / below (⌘⇧D), as iTerm
        case Key::enter:
            if (md.shift) return as(Key::enter, cs);              // ⌘⇧↩: zoom the pane
            break;
        case Key::c: return as(Key::c, cs);                       // copy
        case Key::v: return as(Key::v, cs);                       // paste
        case Key::t: return as(Key::t, cs);                       // new tab
        case Key::w: return as(Key::w, cs);                       // close tab
        case Key::f: return as(Key::f, cs);                       // find
        case Key::l:
            if (md.shift) return as(Key::l, cs);                  // ⌘⇧L: the tabs page
            break;
        case Key::g: return as(md.shift ? Key::up : Key::enter, {});   // find next / previous (in the find bar)
        case Key::comma: return as(Key::comma, c);                // settings
        case Key::equal: case Key::minus: case Key::n0:
            return as(k.key, {.shift = md.shift, .ctrl = true});  // zoom (⇧: the interface)
        case Key::bracket_left: case Key::bracket_right:
            if (md.shift) return as(Key::tab, k.key == Key::bracket_left ? cs : c);   // ⌘⇧[ / ]: previous / next tab
            return as(k.key == Key::bracket_left ? Key::z : Key::x, cs);              // ⌘[ / ]: previous / next prompt
        case Key::up: case Key::down: return as(k.key == Key::up ? Key::z : Key::x, cs);   // ⌘↑/↓: jump prompts (Terminal.app)
        case Key::home: case Key::end: return as(k.key, {.shift = true});            // top / bottom of history
        case Key::page_up: case Key::page_down: return as(k.key, {.shift = true});
        // ⌘⇧A arrange, ⌘⇧J join the last tab in, ⌘⇧B break the pane out (as ctrl+shift+a / j / b)
        case Key::a: case Key::j: case Key::b:
            if (md.shift) return as(k.key, cs);
            break;
        default: break;
    }
    const auto v = static_cast<int>(k.key);
    if (v >= static_cast<int>(Key::n1) && v <= static_cast<int>(Key::n9))   // ⌘1..9: tab n; ⌘⇧1..9: the pane to tab n
        return as(k.key, {.shift = md.shift, .alt = true});
    return KeyEvent{Key::unknown, md, k.repeat};   // consumed: ⌘ is never typed into the shell
}

/// Arrange mode's keys: the panes and tabs move, nothing reaches a shell.
///
///   ←↑↓→ / hjkl      the pane that way          ⇧: swap with it   ctrl/alt: resize
///   1..9              the pane to tab n            ⇧: tab n in beside it
///   0 / b             the pane out to a tab of its own
///   m                 the last tab you used, in beside this pane
///   v / s             a new pane beside / below   x: close the pane
///   r / ⇧r            rotate the panes            = even   f: turn the split   z: zoom
///   tab / ⇧tab       the next / previous tab
///   esc / enter       done
static std::optional<App::Msg> arrange_key(const Model& m, const KeyEvent& k) {
    using M = App::Msg;
    const Mods md = k.mods;
    const Session& se = m.tab();
    switch (k.key) {
        case Key::ctrl: case Key::shift: case Key::alt: case Key::super: return std::nullopt;
        case Key::escape: case Key::enter: return M{App::ToggleArrange{}};
        case Key::tab: return M{App::StepTab{md.shift ? Step::backward : Step::forward}};
        default: break;
    }
    const std::optional<Dir> dir = k.key == Key::left || k.key == Key::h ? std::optional{Dir::left}
                                 : k.key == Key::right || k.key == Key::l ? std::optional{Dir::right}
                                 : k.key == Key::up || k.key == Key::k ? std::optional{Dir::up}
                                 : k.key == Key::down || k.key == Key::j ? std::optional{Dir::down} : std::nullopt;
    if (dir) {
        if (md.ctrl || md.alt) return M{App::ResizePane{*dir}};
        if (md.shift) return M{App::SwapPane{*dir}};
        return M{App::FocusDir{*dir}};
    }
    const auto v = static_cast<int>(k.key);
    if (v >= static_cast<int>(Key::n1) && v <= static_cast<int>(Key::n9)) {
        const auto i = static_cast<std::size_t>(v - static_cast<int>(Key::n1));
        if (md.shift) return M{App::BringTab{TabIndex{i}}};
        return M{App::SendPane{se.sid, TabIndex{i}}};
    }
    switch (k.key) {
        case Key::n0: case Key::b: return M{App::BreakPane{se.sid}};
        case Key::m: {
            const auto t = m.tab_of(m.strip.prev);
            if (t && *t != m.active()) return M{App::BringTab{TabIndex{*t}}};
            if (m.tab_count() > 1) return M{App::BringTab{TabIndex{wrap(m.active(), Step::forward, m.tab_count())}}};
            return M{App::Swallow{}};
        }
        case Key::v: return M{App::SplitPane{true}};
        case Key::s: return M{App::SplitPane{false}};
        case Key::x: return m.split() ? M{App::ClosePane{se.sid}} : M{App::CloseTab{TabIndex{m.active()}}};
        case Key::r: return M{App::RotatePanes{md.shift ? Step::backward : Step::forward}};
        case Key::equal: return M{App::EqualizePanes{}};
        case Key::f: return M{App::FlipSplit{}};
        case Key::z: return m.split() ? M{App::ZoomPane{}} : M{App::Swallow{}};
        default: return M{App::Swallow{}};
    }
}

std::optional<App::Msg> App::on(const Model& m, const KeyEvent& k_in) {
    const Session& se = m.tab();
    // ssh asks on a place's behalf: the question has the keyboard (over the
    // hosts page too -- it is often what asked); the window's chords pass
    if (takes_answer(m)) {
        using D = QuestionAct::Do;
        const Key kk = k_in.key;
        const Mods md0 = k_in.mods;
        if (kk == Key::escape) return QuestionAct{.what = D::cancel};
        if (kk == Key::enter) return QuestionAct{.what = D::answer};
        if (kk == Key::backspace) return QuestionAct{.what = (md0.ctrl || md0.alt || md0.super) ? D::clear : D::erase};
        if (kk == Key::u && md0.ctrl && !md0.shift) return QuestionAct{.what = D::clear};
        // a paste (ctrl+shift+v, ctrl+v, ⌘V, shift+insert): a password manager's
        if ((kk == Key::v && (md0.ctrl || md0.super) && !md0.alt) || (kk == Key::insert && md0.shift && !md0.ctrl)) return PasteReq{};
        if (kk == Key::ctrl || kk == Key::shift || kk == Key::alt || kk == Key::super) return std::nullopt;
        if (!window_chord(m, k_in)) return Swallow{};
    }
    // the hosts tab: a page that reads keys as pressed (⌘S saves a draft,
    // ⌥⏎ connects here) -- the window's own chords pass, nothing reaches a shell
    if (m.ssh.manager.open && !m.dialog.ask && !window_chord(m, k_in)) {
        const Key kk = k_in.key;
        if (kk == Key::ctrl || kk == Key::shift || kk == Key::alt || kk == Key::super) return std::nullopt;
        if (auto op = ssh_manager_key(m.ssh.manager.ui, host_rows(m), unix_now(m), kk, k_in.mods)) return Manager{std::move(*op)};
        return Swallow{};
    }
    // the tabs tab: arrows, enter, esc -- the window's own chords pass, nothing reaches a shell
    if (se.tabs_page && !m.dialog.ask && !window_chord(m, k_in)) {
        const Key kk = k_in.key;
        const Mods md0 = k_in.mods;
        if (kk == Key::ctrl || kk == Key::shift || kk == Key::alt || kk == Key::super) return std::nullopt;
        const auto& pg = m.ssh.tabs_page;
        const int page = pg.scroll.viewport.y > 0.0f ? std::max(static_cast<int>(pg.scroll.viewport.y / tabs_sizes(theme(m)).row) - 2, 1) : 10;
        const bool plain = !md0.ctrl && !md0.alt && !md0.super;
        // tab marks a row and moves on (shift: unmarks, and back), as fzf does; ctrl+a: all of them
        if (kk == Key::tab && plain) return TabsAct{.what = TabsAct::Do::mark, .mark = md0.shift ? -1 : 1};
        if (kk == Key::a && md0.ctrl && !md0.shift && !md0.alt) return TabsAct{.what = TabsAct::Do::mark, .mark = 2};
        // del ends it, shift+del all of its machine's (asked twice); ctrl+b: to the background; alt+enter: a window of its own
        if (kk == Key::del && !md0.ctrl && !md0.alt) return TabsAct{.what = TabsAct::Do::end, .all = md0.shift};
        if (kk == Key::b && md0.ctrl && !md0.shift && !md0.alt) return TabsAct{.what = TabsAct::Do::away};
        if (kk == Key::enter && md0.alt && !md0.ctrl) return TabsAct{.what = TabsAct::Do::window};
        if (kk == Key::enter && (md0.ctrl || md0.super) && !pg.marks.empty()) return TabsAct{.what = TabsAct::Do::window};
        if (kk == Key::up || (kk == Key::p && md0.ctrl)) return TabsNav{.by = -1};
        if (kk == Key::down || (kk == Key::n && md0.ctrl)) return TabsNav{.by = 1};
        if (kk == Key::page_up) return TabsNav{.by = -page};
        if (kk == Key::page_down) return TabsNav{.by = page};
        if (kk == Key::home) return TabsNav{.to = 0};
        if (kk == Key::end) return TabsNav{.by = 1 << 20};
        if (kk == Key::enter) return (md0.ctrl || md0.super) ? TabsNav{.window = true} : md0.shift ? TabsNav{.all = true} : TabsNav{.go = true};
        if (kk == Key::backspace) return (md0.ctrl || md0.alt || md0.super) ? TabsNav{.clear = true} : TabsNav{.erase = true};
        if (kk == Key::u && md0.ctrl && !md0.shift) return TabsNav{.clear = true};
        if (kk == Key::escape) {
            if (!pg.armed.empty()) return TabsAct{.what = TabsAct::Do::disarm};
            if (!pg.marks.empty()) return TabsAct{.what = TabsAct::Do::mark, .mark = -2};
            if (!m.ssh.tabs_page.filter.empty()) return TabsNav{.clear = true};
            return ToggleTabs{};   // on it: done
        }
        if (md0.ctrl || md0.super || md0.alt) return Swallow{};
        return std::nullopt;   // a letter: its text narrows the list (TextEvent)
    }
    if (k_in.mods.super && !k_in.mods.ctrl && !k_in.mods.alt && !m.settings.open && !m.dialog.ask) {
        // ⌘K: clear screen and history (Terminal.app, iTerm), and the shell redraws its prompt
        if (k_in.key == Key::k)
            return ClearScrollback{};
        if (k_in.key == Key::g && !se.search_open) return std::nullopt;   // nothing to step through
        if (k_in.key >= Key::n1 && k_in.key <= Key::n9 && m.tab_count() < 2) return std::nullopt;
    }
    // the Theme page hears its own ⌘ keys (⌘Z, ⌘R, ⌘V) before they are mapped onto the PC's chords
    if (m.settings.open && !m.dialog.ask && theme_page(m) && k_in.mods.super && !k_in.mods.ctrl && k_in.key != Key::comma)
        if (auto a = theme_key(m, k_in.key, k_in.mods)) return std::move(*a);
    const auto mac = mac_chord(k_in);
    if (mac && mac->key == Key::unknown) return std::nullopt;
    const KeyEvent k = mac.value_or(k_in);
    const Mods md = k.mods;
    if (md.ctrl && !md.shift && !md.alt && k.key == Key::comma) return ToggleSettings{};
    // the settings, like the hosts: the window's own chords pass first, so
    // ctrl+tab always steps hand's tabs (the panel read it as its next section)
    const bool chord = window_chord(m, k_in);
    if (m.settings.open && !m.dialog.ask && !chord && theme_page(m))
        if (auto a = theme_key(m, k.key, md)) return std::move(*a);
    if (m.settings.open && !m.dialog.ask && !chord) {
        if (auto op = settings_panel_key(m.settings.ui, setting_specs(m.cfg), k.key, md)) return Panel{std::move(*op)};
        // a tab like any other: the window's chords (tabs, zoom) still work; nothing reaches a shell
        if (!md.ctrl && !md.super && !md.alt) return Swallow{};
    }
    const bool cs = md.ctrl && md.shift && !md.alt;
    // ctrl+shift+h: the hosts, from any tab (on the hosts tab: done with it)
    if (cs && k.key == Key::h && !m.dialog.ask) return ToggleHosts{};
    // ctrl+shift+l: every tab that runs, from any tab (on the tabs tab: done with it)
    if (cs && k.key == Key::l && !m.dialog.ask) return ToggleTabs{};
    if (m.dialog.ask.has_value()) {   // the dialog has the keyboard
        const bool paste = m.dialog.ask->kind == Ask::Kind::paste;
        if (k.key == Key::escape) return Answer::dismiss();
        if (k.key == Key::enter) return Answer::choose(paste && md.shift ? 1 : m.dialog.ask->focus);   // shift+enter: one line
        if (k.key == Key::tab || k.key == Key::right || k.key == Key::left) {
            return DialogFocus{(k.key == Key::left || (k.key == Key::tab && md.shift)) ? Step::backward : Step::forward};
        }
        if (k.key == Key::space) return RememberToggle{};
        if (m.dialog.ask->kind == Ask::Kind::clipboard && k.key == Key::a && !md.ctrl && !md.alt && !md.super) return Answer::choose(2);   // always, this tab
        return Swallow{};
    }
    if (cs && k.key == Key::m)   // copy mode: vim keys through the scrollback
        return ToggleCopyMode{};
    if (m.menu.open && k.key == Key::escape) return MenuClose{};
    // ── arrange mode, and moving shells between tabs and places ────────────────
    if (cs && k.key == Key::a && (m.arrange.open || !se.page())) return ToggleArrange{};
    if (m.arrange.open && !se.page()) return arrange_key(m, k);
    if (!se.page() && !se.copy) {
        if (cs && k.key == Key::j) {   // join: the last tab you used comes in beside this pane
            const auto t = m.tab_of(m.strip.prev);
            if (t && *t != m.active()) return BringTab{TabIndex{*t}};
            if (m.tab_count() > 1) return BringTab{TabIndex{wrap(m.active(), Step::forward, m.tab_count())}};
        }
        if (cs && k.key == Key::b && m.split()) return BreakPane{se.sid};   // break: the pane out to a tab of its own
        // alt+shift+1..9: the pane to tab n (it joins beside that tab's focused pane)
        if (md.alt && md.shift && !md.ctrl && k.key >= Key::n1 && k.key <= Key::n9 && m.tab_count() > 1)
            return SendPane{se.sid, TabIndex{static_cast<std::size_t>(static_cast<int>(k.key) - static_cast<int>(Key::n1))}};
    }
    if (se.copy) {
        if (k.key == Key::ctrl || k.key == Key::shift || k.key == Key::alt) return std::nullopt;
        if (md.ctrl && (k.key == Key::v || k.key == Key::u || k.key == Key::d)) return CopyKey{k.key, md, {}};
        switch (k.key) {   // named keys; letters arrive as text
            case Key::escape: case Key::enter: case Key::left: case Key::right: case Key::up: case Key::down:
            case Key::home: case Key::end: case Key::page_up: case Key::page_down:
                return CopyKey{k.key, md, {}};
            default: return Swallow{};   // nothing reaches the shell in copy mode
        }
    }
    // the accelerator alone (⌘ on the Mac, ctrl on the PC) arms links
    if ((k.mods.mac() ? k.key == Key::super : k.key == Key::ctrl) && !m.ctrl_held) return ModifierDown{Modifier::ctrl};
    // ── tabs: kitty/foot-style chords, plus the browser ones ──────────────
    if (k.key == Key::alt && m.tab_count() > 1 && !m.strip.show_numbers) return ModifierDown{Modifier::alt};
    if (cs && k.key == Key::t) return NewTab{};
    if (cs && k.key == Key::r) return UndoClose{};   // the tab just closed, back as it was
    if (cs && k.key == Key::d && !se.page()) return PutAway{se.sid};   // the focused pane (else the tab) away, still running
    if (cs && k.key == Key::w) {   // the focused pane of a split tab, else the tab
        if (m.split()) return ClosePane{se.sid};
        return CloseTab{TabIndex{m.active()}};
    }
    // ── panes: Terminator's split chords, iTerm's on the Mac (mac_chord) ──
    if (cs && k.key == Key::e) return SplitPane{true};    // beside
    if (cs && k.key == Key::o) return SplitPane{false};   // below
    if (cs && k.key == Key::enter && m.split()) return ZoomPane{};
    {
        const std::optional<Dir> dir = k.key == Key::left ? std::optional{Dir::left} : k.key == Key::right ? std::optional{Dir::right}
                                     : k.key == Key::up ? std::optional{Dir::up} : k.key == Key::down ? std::optional{Dir::down} : std::nullopt;
        // ctrl+alt+arrows: the pane that way; with shift, or ⌘⌃ arrows on the Mac: move the divider
        const bool mac_resize = md.super && md.ctrl && !md.alt && !md.shift;
        if (dir && m.split() && ((md.ctrl && md.alt && !md.super) || mac_resize)) {
            if (md.shift || mac_resize) return ResizePane{*dir};
            return FocusDir{*dir};
        }
    }
    if (md.ctrl && k.key == Key::tab) return StepTab{md.shift ? Step::backward : Step::forward};
    if (cs && (k.key == Key::page_down || k.key == Key::page_up)) return MoveTab{k.key == Key::page_down ? Step::forward : Step::backward};
    if (md.ctrl && !md.shift && (k.key == Key::page_down || k.key == Key::page_up)) return StepTab{k.key == Key::page_down ? Step::forward : Step::backward};
    if (cs && (k.key == Key::right || k.key == Key::left)) return StepTab{k.key == Key::right ? Step::forward : Step::backward};
    if (md.alt && !md.ctrl && !md.shift && k.key >= Key::n1 && k.key <= Key::n9) {
        const auto i = static_cast<std::size_t>(static_cast<int>(k.key) - static_cast<int>(Key::n1));
        if (m.tab_count() > 1) return SelectTab{TabIndex{k.key == Key::n9 ? m.tab_count() - 1 : std::min(i, m.tab_count() - 1)}};
    }
    if (md.ctrl && !md.alt && (k.key == Key::equal || k.key == Key::minus || k.key == Key::n0))
        return FontZoom{k.key == Key::equal ? Zoom::in : k.key == Key::minus ? Zoom::out : Zoom::reset, md.shift};
    if (se.page()) return Swallow{};   // the settings tab: the rest are the terminal's (hints, search, prompts)
    if (place_down(m, se) != nullptr) {   // kept on a machine out of reach: enter tries now, nothing is typed into the void
        if (k.key == Key::enter || k.key == Key::r) return RetryPlace{};
        if (!md.ctrl && !md.super && !md.alt) return Swallow{};
    }
    if (taken_elsewhere(m, se)) {   // another computer's window has it: enter takes it back, nothing typed goes astray
        if (k.key == Key::enter) return TakeBack{se.sid};
        if (!md.ctrl && !md.super && !md.alt) return Swallow{};
    }
    if (se.link.dropped) {   // a dropped ssh tab: enter reconnects, esc / q closes, nothing reaches a pty
        if (k.key == Key::enter || k.key == Key::r) return Reconnect{};
        if (k.key == Key::escape || k.key == Key::q) {
            if (m.split()) return ClosePane{se.sid, Confirm::given};
            return CloseTab{TabIndex{m.active()}, Confirm::given};
        }
        if (!md.ctrl && !md.super && !md.alt) return Swallow{};
    }
    if (se.hint) {
        if (k.key == Key::escape || (cs && k.key == Key::space))
            return CloseHints{};
        if (k.key == Key::backspace)
            return HintBackspace{};
        return std::nullopt;   // letters arrive as text
    }
    if (cs && k.key == Key::space)
        return OpenHints{};
    if (cs && (k.key == Key::z || k.key == Key::x))   // foot's prompt-prev / prompt-next
        return JumpPrompt{k.key == Key::z ? Step::backward : Step::forward};
    if (cs && k.key == Key::g) return CopyOutput{};
    if (cs && k.key == Key::f) return SearchToggle{};
    if (se.search_open) {
        if (k.key == Key::escape) return SearchToggle{};
        if (k.key == Key::enter || k.key == Key::f3) return SearchStep{md.shift ? Step::backward : Step::forward};
        if (k.key == Key::up) return SearchStep{Step::backward};
        if (k.key == Key::down) return SearchStep{Step::forward};
        return SearchKey{k.key, k.mods};
    }
    // foot's bindings
    if (cs && k.key == Key::c) return Copy{};
    if ((cs && k.key == Key::v) || (md.shift && !md.ctrl && k.key == Key::insert)) return PasteReq{};
    if (md.shift && !md.ctrl && (k.key == Key::page_up || k.key == Key::page_down) && !se.term->alt_screen()) {
        return ScrollBy{static_cast<float>((k.key == Key::page_up ? 1 : -1) * std::max(se.term->rows() - 2, 1))};
    }
    if (cs && (k.key == Key::up || k.key == Key::down) && !se.term->alt_screen()) {
        return ScrollBy{k.key == Key::up ? 1.0f : -1.0f};
    }
    if (md.shift && !md.ctrl && (k.key == Key::home || k.key == Key::end) && !se.term->alt_screen()) {
        if (k.key == Key::home) return ScrollTop{};
        return ScrollLive{};
    }
    // ctrl+v / alt+v / super+v to the program: its own paste, which may read
    // the clipboard (OSC 52 / 5522) a moment later -- the user's, so granted
    const bool paste_key = k.key == Key::v && !md.shift && (md.ctrl || md.alt || md.super);
    if (paste_key) {
        std::string bytes = se.term->encode_key(k);
        if (bytes.empty()) return std::nullopt;
        return Typed{std::move(bytes), true};
    }
    return send(se.term->encode_key(k));
}

std::optional<App::Msg> App::on(const Model& m, const ComposeEvent& c) {
    // the input method is composing (こん…, ´ before its e): shown at the
    // cursor, sent to the shell only when committed (a TextEvent)
    if (m.settings.open || m.ssh.manager.open || m.tab().tabs_page || c.text == m.preedit) return std::nullopt;
    return Compose{c.text};
}

std::optional<App::Msg> App::on(const Model& m, const ComposeEndEvent&) {
    if (m.preedit.empty()) return std::nullopt;
    return ComposeEnd{};
}

std::optional<App::Msg> App::on(const Model& m, const TextEvent& t) {
    const Session& se = m.tab();
    if (takes_answer(m)) return QuestionAct{.what = QuestionAct::Do::type, .text = t.text};
    if (m.dialog.ask.has_value()) return Swallow{};
    if (m.arrange.open && !se.page()) return Swallow{};   // arrange mode: its keys came as KeyEvents
    if (se.copy && !m.settings.open) return CopyKey{Key::unknown, {}, t.text};
    if (se.hint) {
        std::string typed = se.hint->typed;
        bool upper = false;
        for (char ch : t.text) {
            if (ch >= 'A' && ch <= 'Z') { upper = true; ch = static_cast<char>(ch - 'A' + 'a'); }
            typed.push_back(ch);
        }
        for (std::size_t i = 0; i < se.hint->labels.size(); ++i)
            if (se.hint->labels[i] == typed) return HintPick{i, upper ? HintUse::insert : HintUse::act};
        return HintTyped{std::move(typed)};
    }
    if (m.settings.open && theme_page(m)) {   // the Theme page: its field, or # to type a hex
        if (m.settings.theme.field != ThemeEditor::Field::none) return App::ThemeAct{.what = App::ThemeAct::Do::type, .text = t.text};
        if (t.text == "#") return App::ThemeAct{.what = App::ThemeAct::Do::field, .slot = 1};
    }
    if (m.settings.open) {
        if (auto op = settings_panel_text(m.settings.ui, setting_specs(m.cfg), t.text)) return Panel{std::move(*op)};
        return Swallow{};
    }
    if (m.ssh.manager.open) {   // the hosts tab: its filter, its editor's fields
        if (auto op = ssh_manager_text(m.ssh.manager.ui, host_rows(m), unix_now(m), t.text)) return Manager{std::move(*op)};
        return Swallow{};
    }
    if (m.tab().tabs_page) {   // the tabs tab: what is typed narrows it
        if (t.mods.ctrl || t.mods.super || t.mods.alt || t.text.empty() || static_cast<unsigned char>(t.text[0]) < 0x20 || t.text[0] == 0x7f) return Swallow{};
        return TabsNav{.type = t.text};
    }
    if (lent_free(m, se)) return TakeBack{se.sid};   // the other computer let go: any key carries on here
    // open elsewhere, and typed in here: the tab follows the keyboard you are at (tabs.type_takes)
    if (m.cfg.tabs_type_takes && taken_elsewhere(m, se) && place_down(m, se) == nullptr && !se.search_open && !t.mods.ctrl && !t.mods.super && !t.mods.alt &&
        !t.text.empty() && static_cast<unsigned char>(t.text[0]) >= 0x20 && t.text[0] != 0x7f)
        return TakeBack{se.sid, se.term->encode_text(t.text, {})};
    if (se.link.dropped || place_down(m, se) != nullptr || taken_elsewhere(m, se)) return Swallow{};
    if (se.search_open)
        return SearchText{t.text};
    // a key's own text: its KeyEvent already sent it (alt+b as ESC b, or
    // every key as an escape code under kitty's report-all)
    if (t.from_key && (t.mods.alt || (se.term->kitty_flags() & 0x08) != 0)) return Swallow{};
    return send(se.term->encode_text(t.text, {}));
}

/// A key let go: the program hears it when it asked for releases (kitty's
/// keyboard protocol), and only while the terminal has the keyboard.
std::optional<App::Msg> App::on(const Model& m, const KeyUpEvent& k) {
    const Session& se = m.tab();
    if (!se.term || se.page() || se.copy || se.hint || se.search_open || se.link.dropped || place_down(m, se) != nullptr || taken_elsewhere(m, se) ||
        m.settings.open ||
        m.dialog.ask.has_value() || m.arrange.open)
        return std::nullopt;
    return send(se.term->encode_key_up(k));
}

}  // namespace hand
