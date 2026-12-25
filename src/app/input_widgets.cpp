// hand::App — the window and its widgets into messages: resize, focus, and
// the gestures mayag resolved on a node (Clicked / Pressed / Dragged /
// Released / Left on the tab strip, the dialog, the selection chip, search).

#include "detail.hpp"

#include <hand/core/shell.hpp>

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

std::optional<App::Msg> App::on(const Model&, const ResizeEvent& r) {
    return Resized{r.size, r.dpi_scale, r.screen_position};
}

std::optional<App::Msg> App::on(const Model& m, const FocusEvent& f) {
    return Focused{f.focused, m.tab().term->encode_focus(f.focused)};
}

std::optional<App::Msg> App::on(const Model& m, const Left& l) {
    if (m.menu.open && l.node == part_id("menu", part_menu)) return MenuClose{};
    if (m.settings.open)
        if (auto op = settings_panel_left(m.settings.ui, "settings", l.node)) return Panel{std::move(*op)};
    return std::nullopt;
}

/// The tabs page: the pointer on a row is on that tab, as the arrow keys would be --
/// its screen is the one beside the list.
std::optional<App::Msg> App::on(const Model& m, const Entered& e) {
    if (!m.tab().tabs_page || m.menu.open || m.dialog.ask.has_value()) return std::nullopt;
    const auto rows = tab_rows(m);
    for (std::size_t i = 0, n = rows.size(); i < n; ++i)
        if (e.node == part_id("tabsp", i))
            return static_cast<int>(i) == m.ssh.tabs_page.sel ? std::nullopt : std::optional<Msg>{TabsNav{.to = static_cast<int>(i), .hover = true}};
    return std::nullopt;
}

/// The tab strip: press selects (instantly, like a browser), drag reorders.
std::optional<App::Msg> App::on(const Model& m, const Pressed& p) {
    // no system title bar: the strip's empty space is the title bar. Decided on
    // the PRESS -- a window drag swallows the release, so no click follows it.
    if (!m.cfg.decorations && p.node == node_id("tabs") && p.button == MouseButton::left)
        return WindowAct{p.count >= 2 ? WindowAction::Kind::toggle_maximize : WindowAction::Kind::move};
    for (std::size_t i = 0; i < m.tab_count(); ++i)
        if (p.node == part_id("tabs", i) && p.button == MouseButton::left)
            return TabPress{TabIndex{i}};
    if (m.split() && p.button == MouseButton::left)   // a divider between panes: drag it
        for (std::size_t k = 0, n = window_panes(m).dividers.size(); k < n; ++k)
            if (p.node == part_id("panes", k)) return DividerPress{k};
    return std::nullopt;
}

std::optional<App::Msg> App::on(const Model& m, const Dragged& d) {
    // the window's own buttons (no system title bar) are part of its title
    // area: a click presses them, a drag past a few px moves the window. The
    // move takes the press (no click follows), so this fires once.
    if (!m.cfg.decorations && d.travel.v.length() > 3.0f)
        for (const char* bar : {"tabs", "corner"})
            for (std::size_t k = 0; k < 3; ++k)
                if (d.node == part_id(bar, tab_part_window + k)) return WindowAct{WindowAction::Kind::move};
    if (m.pane_drag) return DividerDrag{d.travel};
    if (m.strip.drag_tab < 0) return std::nullopt;
    return TabDrag{d.travel};
}

std::optional<App::Msg> App::on(const Model& m, const Released&) {
    if (m.pane_drag) return DividerRelease{};
    if (m.strip.drag_tab < 0) return std::nullopt;
    return TabRelease{};
}

/// The tab strip's buttons, and the search bar's (mayag term_search parts).
std::optional<App::Msg> App::on(const Model& m, const Clicked& c) {
    if (takes_answer(m)) {   // ssh's question: cancel, or send
        if (c.node == part_id("question", 0)) return QuestionAct{.what = QuestionAct::Do::cancel};
        if (c.node == part_id("question", 1)) return QuestionAct{.what = QuestionAct::Do::answer};
    }
    if (c.node == part_id("toasts", toast_part_action) && m.toast.card && m.toast.card->action == "undo") return UndoClose{};
    if (c.node == part_id("toasts", toast_part_action) && m.toast.card && m.toast.card->action == "bring back" && !m.away.empty())
        return BringBack{m.away.back().serial};
    if (c.node == part_id("toasts", toast_part_action) && m.toast.card && !m.ssh.offer.empty() && m.toast.card->action == "keep on " + m.ssh.offer)
        if (const Host* h = m.ssh.book.find(m.ssh.offer)) return ConnectHost{*h};
    if (c.node == part_id("toasts", toast_part_action) && m.toast.card && !m.ssh.offer_install.empty() &&
        m.toast.card->action == "install on " + m.ssh.offer_install)
        return InstallHand{m.ssh.offer_install};
    if (c.node == part_id("toasts", toast_part_action) && m.toast.card && m.toast.card->action == "bring here") return BringOpen{m.ssh.open_offer};
    if (c.node == part_id("toasts", toast_part_action) && m.toast.card && m.toast.card->action == "take them back") return TakeBack{};
    if (c.node == part_id("toasts", 0) && m.toast.card) return ToastExpired{m.toast.serial};
    if (m.tab().tabs_page) {   // the tabs page: a row goes to its tab, or has it here; a machine's head has all of its, or updates its hand
        const auto rows = tab_rows(m);
        if (c.node == part_id("tabsprev", 0)) return TabsNav{.go = true};   // the preview's button: the selected row's enter
        for (std::size_t i = 0, n = rows.size(); i < n; ++i) {
            if (c.node == part_id("tabsx", i)) return TabsAct{.what = TabsAct::Do::end, .row = static_cast<int>(i)};
            if (c.node == part_id("tabsm", i) || (c.node == part_id("tabsp", i) && (c.mods.ctrl || c.mods.super))) return TabsAct{.what = TabsAct::Do::mark, .row = static_cast<int>(i)};
            if (c.node == part_id("tabsp", i)) return TabsNav{.to = static_cast<int>(i), .go = true};
            if (c.node == part_id("tabsall", i)) return TabsNav{.to = static_cast<int>(i), .all = true};
            if (c.node == part_id("tabswin", i)) return TabsNav{.to = static_cast<int>(i), .window = true};
            if (c.node == part_id("tabsend", i)) return TabsAct{.what = TabsAct::Do::end, .row = static_cast<int>(i), .all = true};
            if (c.node == part_id("tabsun", i)) return UnlinkPlace{rows[i].machine};
            if (c.node == part_id("tabsup", i)) return InstallHand{rows[i].machine};
        }
    }
    if (m.menu.open)   // the right-click menu: its entries (a rule or a tip is no entry)
        for (std::size_t i = 0, n = menu_actions(m).size(); i < n; ++i)
            if (c.node == part_id("menu", i)) return MenuPick{i};
    if (m.arrange.open)   // arrange mode's toolbar
        for (std::size_t i = 0, n = arrange_actions(m).size(); i < n; ++i)
            if (c.node == part_id("arrange", i)) return ArrangePick{i};
    for (std::size_t i = 0; i < m.tab_count(); ++i) {
        if (c.node == part_id("tabs", tab_part_close + i)) return CloseTab{TabIndex{i}};
        if (c.node == part_id("tabs", i) && c.button == MouseButton::middle) return CloseTab{TabIndex{i}};
        if (c.node == part_id("tabs", i) && c.count == 2) return NewTab{};   // double-click a tab: a new one beside it
    }
    // the window's own buttons (no system title bar)
    for (const char* bar : {"tabs", "corner"}) {
        if (c.node == part_id(bar, tab_part_window + 0)) return WindowAct{WindowAction::Kind::minimize};
        if (c.node == part_id(bar, tab_part_window + 1)) return WindowAct{WindowAction::Kind::toggle_maximize};
        if (c.node == part_id(bar, tab_part_window + 2)) return RequestQuit{};
    }
    if (c.node == part_id("tabs", part_inc) || (c.node == node_id("tabs") && c.count == 2 && m.cfg.decorations)) return NewTab{};
    if (c.node == part_id("tabs", part_menu)) return ToggleHosts{};   // the ⌄ beside +: somewhere else
    // a dropped ssh tab's card
    if (c.node == node_id("ssh.reconnect")) return Reconnect{};
    if (c.node == node_id("place.reconnect")) return RetryPlace{};
    if (c.node == node_id("place.take")) return TakeBack{m.tab().sid};
    if (c.node == node_id("ssh.close")) {
        if (m.split()) return ClosePane{m.tab().sid, Confirm::given};
        return CloseTab{TabIndex{m.active()}, Confirm::given};
    }
    if (m.dialog.ask.has_value()) {
        for (std::size_t i = 0; i < 3; ++i) if (c.node == part_id("ask", i)) return Answer::choose(i);
        if (c.node == part_id("ask", 100)) return RememberToggle{};
    }
    if (c.node == node_id("sel.copy")) return Copy{};
    if (c.node == node_id("sel.find")) return SearchToggle{};
    if (c.node == node_id("sel.open")) return OpenUrl{m.tab().term->selection_text()};   // a link: the system's opener
    if (c.node == node_id("sel.clear")) return SelectClear{};
    if (!m.tab().search_open) return std::nullopt;
    if (c.node == part_id("search", 5)) return SearchStep{Step::backward};
    if (c.node == part_id("search", 6)) return SearchStep{Step::forward};
    if (c.node == part_id("search", 9)) return SearchToggle{};
    return std::nullopt;
}

}  // namespace hand
