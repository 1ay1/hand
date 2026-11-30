// hand::App — the window and its widgets into messages: resize, focus, and
// the gestures mayag resolved on a node (Clicked / Pressed / Dragged /
// Released / Left on the tab strip, the dialog, the selection chip, search).

#include "detail.hpp"

#include <hand/core/shell.hpp>

#include <mayag/widget/ssh.hpp>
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
    return Resized{r.size};
}

std::optional<App::Msg> App::on(const Model& m, const FocusEvent& f) {
    return Focused{f.focused, m.tab().term->encode_focus(f.focused)};
}

std::optional<App::Msg> App::on(const Model& m, const Left& l) {
    if (m.pane.open && m.pane.ui.menu && file_pane_menu_left("files", l.node))   // a click outside: the menu goes
        return PaneOp{FilePaneOp{[](FilePaneState& s) { s.menu.reset(); }}};
    if (m.pane.open && m.pane.hosts.menu && host_list_menu_left("sidehosts", l.node))
        return HostsOp{HostListOp{[](HostListState& s) { s.menu.reset(); }}};
    if (m.ssh.picker.open && l.node == part_id("hosts", part_menu)) return PickerClose{};
    if (m.quick.open && l.node == part_id("quick", part_menu)) return QuickOpen{};   // a click outside: close
    if (m.search_all.open && l.node == part_id("search_all", part_menu)) return SearchAll{};
    if (m.tab().file)
        if (auto op = text_editor_clicked(m.tab().file->st, "doc", l.node)) return EditorOp{std::move(*op)};
    if (m.settings.open)
        if (auto op = settings_panel_left(m.settings.ui, "settings", l.node)) return Panel{std::move(*op)};
    return std::nullopt;
}

/// The tab strip: press selects (instantly, like a browser), drag reorders.
std::optional<App::Msg> App::on(const Model& m, const Pressed& p) {
    // no system title bar: the strip's empty space is the title bar. Decided on
    // the PRESS -- a window drag swallows the release, so no click follows it.
    if (!m.cfg.decorations && p.node == node_id("tabs") && p.button == MouseButton::left)
        return WindowAct{p.count >= 2 ? WindowAction::Kind::toggle_maximize : WindowAction::Kind::move};
    // ...and so is the file pane's title band, level with it
    if (!m.cfg.decorations && (p.node == node_id("files.titlebar") || p.node == node_id("sidehosts.titlebar")) && p.button == MouseButton::left)
        return WindowAct{p.count >= 2 ? WindowAction::Kind::toggle_maximize : WindowAction::Kind::move};
    for (std::size_t i = 0; i < m.tab_count(); ++i)
        if (p.node == part_id("tabs", i) && p.button == MouseButton::left)
            return TabPress{TabIndex{i}};
    return std::nullopt;
}

std::optional<App::Msg> App::on(const Model& m, const Dragged& d) {
    if (m.strip.drag_tab < 0) return std::nullopt;
    return TabDrag{d.travel};
}

std::optional<App::Msg> App::on(const Model& m, const Released&) {
    if (m.strip.drag_tab < 0) return std::nullopt;
    return TabRelease{};
}

/// The tab strip's buttons, and the search bar's (mayag term_search parts).
std::optional<App::Msg> App::on(const Model& m, const Clicked& c) {
    if (m.pane.open && m.pane.ui.menu)   // the pane's menu: an overlay, outside the rows' handlers
        if (auto op = file_pane_menu_clicked(m.pane.ui, pane_props(m), "files", c.node)) return PaneOp{std::move(*op)};
    if (m.pane.open && m.pane.hosts.menu)
        if (auto op = host_list_menu_clicked(m.pane.hosts, hosts_props(m), "sidehosts", c.node)) return HostsOp{std::move(*op)};
    // the toast's [undo]: the pane's last change, taken back; the card itself waves it away
    if (c.node == part_id("toasts", toast_part_action) && m.toast.card && m.toast.card->action == "undo")
        return PaneOp{FilePaneOp{[](FilePaneState& s) { s.out.push_back({FilePaneAction::Kind::undo, {}}); }}};
    if (c.node == part_id("toasts", 0) && m.toast.card) return ToastExpired{m.toast.serial};
    if (m.ssh.picker.open) {
        if (c.node == part_id("hosts", part_inc)) return ConnectTyped{};
        const auto ranked = picker_rank(m);
        for (std::size_t k = 0; k < ranked.size(); ++k)
            if (c.node == part_id("hosts", k)) return ConnectHost{m.ssh.book.hosts[static_cast<std::size_t>(ranked[k])]};
    }
    if (c.node == node_id("ssh.reconnect")) return Reconnect{};
    if (m.quick.open) {   // ⌘P's rows (an overlay: outside every widget's handlers)
        const std::size_t n = std::min<std::size_t>(quick_open_ranked(m).size(), 200);
        for (std::size_t k = 0; k < n; ++k)
            if (c.node == part_id("quick", k)) return QuickPick{static_cast<int>(k)};
    }
    if (m.search_all.open)
        for (std::size_t k = 0; k < m.search_all.hits.size(); ++k)
            if (c.node == part_id("search_all", k)) return SearchAllPick{static_cast<int>(k)};
    if (m.tab().file)
        if (auto op = text_editor_clicked(m.tab().file->st, "doc", c.node)) return EditorOp{std::move(*op)};
    if (c.node == node_id("ssh.close")) return CloseTab{TabIndex{m.active()}, Confirm::given};
    for (std::size_t i = 0; i < m.tab_count(); ++i) {
        if (c.node == part_id("tabs", tab_part_close + i)) return CloseTab{TabIndex{i}};
        if (c.node == part_id("tabs", i) && c.button == MouseButton::middle) return CloseTab{TabIndex{i}};
        if (c.node == part_id("tabs", i) && c.count == 2) return NewTab{};   // double-click a tab: a new one beside it
    }
    // the window's own buttons (no system title bar)
    for (const char* bar : {"tabs", "corner", "files", "sidehosts"}) {
        if (c.node == part_id(bar, tab_part_window + 0)) return WindowAct{WindowAction::Kind::minimize};
        if (c.node == part_id(bar, tab_part_window + 1)) return WindowAct{WindowAction::Kind::toggle_maximize};
        if (c.node == part_id(bar, tab_part_window + 2)) return RequestQuit{};
    }
    if (c.node == part_id("tabs", part_inc) || (c.node == node_id("tabs") && c.count == 2 && m.cfg.decorations)) return NewTab{};
    if (c.node == part_id("tabs", part_menu)) return OpenHosts{};   // the ⌄ beside + : connect somewhere
    if (m.dialog.ask.has_value()) {
        for (std::size_t i = 0; i < 3; ++i) if (c.node == part_id("ask", i)) return Answer::choose(i);
        if (c.node == part_id("ask", 100)) return RememberToggle{};
    }
    if (m.tab().review)   // the review tab's file rows
        if (const auto t = m.tabs.find(m.tab().review_of))
            for (std::size_t k = 0; k < m.at(*t).agent.files.size(); ++k)
                if (c.node == part_id("review", k)) return ReviewPick{static_cast<int>(k)};
    if (c.node == node_id("sel.copy")) return Copy{};
    if (c.node == node_id("sel.find")) return SearchToggle{};
    if (c.node == node_id("sel.open")) {
        std::string t = m.tab().term->selection_text();
        if (t.find("://") != std::string::npos || t.rfind("www.", 0) == 0) return OpenUrl{std::move(t)};
        return OpenRef{std::move(t)};   // a path: an editor tab (a folder: the file pane)
    }
    if (c.node == node_id("sel.clear")) return SelectClear{};
    if (!m.tab().search_open) return std::nullopt;
    if (c.node == part_id("search", 5)) return SearchStep{Step::backward};
    if (c.node == part_id("search", 6)) return SearchStep{Step::forward};
    if (c.node == part_id("search", 9)) return SearchToggle{};
    return std::nullopt;
}

}  // namespace hand
