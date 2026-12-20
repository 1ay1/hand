// hand::App — the pointer over the terminal into messages: the wheel, and
// press / move / release, which become a selection, mouse reports for an app
// that asked for them (xterm 1000/1002/1003), link hovers, or the minimap.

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

namespace {
/// Has a press travelled far enough to be a drag? A full cell (8 px at
/// least): less is a hand's wobble during a click, never a selection.
bool past_click_slop(const App::Model& m, mayag::Vec2 down, mayag::Vec2 now) {
    const float dx = now.x - down.x, dy = now.y - down.y;
    const float slop = std::max(8.0f, m.metrics.cell_w);
    return dx * dx + dy * dy >= slop * slop;
}
}  // namespace

using namespace mayag;
using namespace mayag::dsl;
using namespace hand::detail;

std::optional<App::Msg> App::on(const Model& m, const ScrollEvent& s_win) {
    const Session& se = m.tab();
    if (in_strip(m, s_win.position)) return std::nullopt;   // the tab strip's
    if (m.split()) {   // over another pane: it takes the focus (and the next tick of the wheel)
        if (const auto p = pane_at(m, s_win.position); p && *p != se.sid) return FocusPane{*p};
    }
    ScrollEvent s = s_win;
    s.position.y -= term_top(m);   // terminal coordinates from here on
    s.position.x -= term_left(m);
    if (m.settings.open || se.page()) return std::nullopt;   // the page's scroll_view takes it
    const float ch = std::max(m.metrics.cell_h, 1.0f);
    // A trackpad moves the content with the finger, a row per row of travel;
    // a notched wheel moves `wheel_lines` rows a notch, as it always has.
    float rows = s.delta.y / ch * (s.precise ? 1.0f : m.cfg.scroll_lines);
    if (rows == 0.0f) return std::nullopt;
    // Passive tracking (2029: zero's bar): the program gets clicks, the wheel
    // stays ours -- hand's own scrollback, smooth by the pixel, as with no app.
    const bool takes_wheel = se.term->mouse_reporting() && !se.term->mouse_passive();
    if ((takes_wheel && !s.mods.shift) || se.term->alt_screen()) {
        // To the program, in whole notches: a wheel's own (rounded, as
        // ever), a trackpad's pixels summed until they make one.
        if (!s.precise && std::fabs(rows) >= 0.5f) rows = std::round(rows);
        const bool keys = !(takes_wheel && !s.mods.shift);   // less/man on the alt screen: wheel = arrows
        return ReportWheel{rows, cell_of(s.position.x, m.metrics.origin_x, m.metrics.cell_w, se.term->cols()),
                           cell_of(s.position.y, m.metrics.origin_y, m.metrics.cell_h, se.term->rows()), s.mods, keys};
    }
    // fractional: by the pixel. A trackpad lands there this frame (its own
    // motion is already smooth; easing it again lags the finger), a wheel glides.
    return ScrollBy{rows, s.precise};
}

std::optional<App::Msg> App::on(const Model& m, const MouseDown& e_win) {
    const Session& se = m.tab();
    if (m.menu.open) return std::nullopt;   // a press in the menu: its item's (Clicked); outside it: Left closes it
    // a right-click on a tab: what it can do
    if (e_win.button == MouseButton::right && e_win.control != 0)
        for (std::size_t i = 0; i < m.tab_count(); ++i)
            if (e_win.control == part_id("tabs", i)) return MenuOpen{MenuModel::Kind::tab, m.at(i).sid, e_win.position};
    if (in_strip(m, e_win.position) || in_corner(m, e_win.position)) return std::nullopt;   // the tab strip's / the buttons'
    if (se.page() || m.settings.open) return std::nullopt;
    // arrange mode's toolbar is buttons (Clicked), not the terminal under it
    if (m.arrange.open && e_win.control != 0) {
        if (e_win.control == node_id("arrange.bar")) return std::nullopt;
        for (std::size_t k = 0, n = arrange_actions(m).size(); k < n; ++k)
            if (e_win.control == part_id("arrange", k)) return std::nullopt;
    }
    // a pane's grip: pick the pane up
    if (e_win.button == MouseButton::left && e_win.control != 0 && m.split())
        for (const auto& b : window_panes(m).panes)
            if (e_win.control == grip_id(b.sid)) return PaneGrab{b.sid, e_win.position};
    const auto under = [&]() -> SessionId {
        if (const auto p = m.split() ? pane_at(m, e_win.position) : std::nullopt) return *p;
        return se.sid;
    };
    // a right-click (shift+right-click when the program takes the mouse): the pane's menu
    if (e_win.button == MouseButton::right && (m.arrange.open || !se.term->mouse_reporting() || e_win.mods.shift)
        && !(m.split() && divider_at(m, e_win.position)))
        return MenuOpen{MenuModel::Kind::pane, under(), e_win.position};
    // arrange mode: a press anywhere in a pane picks it up (a click just focuses it)
    if (m.arrange.open) {
        if (e_win.button == MouseButton::left && !(m.split() && divider_at(m, e_win.position))) return PaneGrab{under(), e_win.position};
        if (!(m.split() && divider_at(m, e_win.position))) return std::nullopt;
    }
    if (m.split()) {
        if (divider_at(m, e_win.position)) return std::nullopt;   // the divider's own (a drag: Pressed / Dragged)
        // a press in another pane focuses it -- and is not a click into it
        if (const auto p = pane_at(m, e_win.position); p && *p != se.sid) return FocusPane{*p};
    }
    MouseDown e = e_win;
    e.position.y -= term_top(m);   // terminal coordinates from here on
    e.position.x -= term_left(m);
    if (m.settings.open || se.page()) return std::nullopt;   // a page tab: its widgets' own handlers
    if (minimap_on(m) && e.position.x > m.size.x - std::max(m.minimap.width, mm_rest(m.cfg))) return std::nullopt;   // the minimap's
    const int col = cell_of(e.position.x, m.metrics.origin_x, m.metrics.cell_w, se.term->cols());
    const int row = cell_of(e.position.y, m.metrics.origin_y, m.metrics.cell_h, se.term->rows());
    const int btn = e.button == MouseButton::left ? 0 : e.button == MouseButton::middle ? 1 : e.button == MouseButton::right ? 2 : -1;
    if (btn < 0) return std::nullopt;
    if (se.term->mouse_reporting() && !e.mods.shift && !(se.term->mouse_passive() && e.mods.primary())) {   // passive: ⌘/ctrl-click is a link's
        auto bytes = se.term->encode_mouse(btn, col, row, true, false, e.mods);
        // passive (2029): the app hears the press, and a left drag is still
        // hand's own selection (reported as handled when it ends)
        if (btn == 1 && se.term->mouse_passive() && !se.term->alt_screen()) {   // ...and a middle click is still hand's paste
            const int live = row - se.term->scroll_offset();
            std::string live_bytes = live >= 0 ? se.term->encode_mouse(btn, col, live, true, false, e.mods, true) : std::string{};
            if (!live_bytes.empty()) return ReportPress{btn, std::move(live_bytes), std::nullopt, true};
            return PasteReq{};
        }
        if (btn == 0 && se.term->mouse_passive() && !se.term->alt_screen()) {
            const int vr = view_row(m, e.position.y);
            // the app's rows are the live screen's, also while scrolled back;
            // a press up in history is hand's alone
            const int live = row - se.term->scroll_offset();
            std::string live_bytes = live >= 0 ? se.term->encode_mouse(btn, col, live, true, false, e.mods) : std::string{};
            // The app asked for clicks (zero: its tabs, its bar, double-click
            // to rename): a click of any count is ITS. Hand's selection only
            // arms, character-wise, and shows once the press is dragged --
            // the intent to select. Up in history the app can't hear it, and
            // a double / triple click there selects a word / line as ever.
            const int clicks = live >= 0 ? 1 : e.click_count;
            return ReportPress{btn, std::move(live_bytes),
                               SelectBegin{col, vr, clicks, e.position, e.mods.alt ? SelectShape::block : SelectShape::linear}};
        }
        return ReportPress{btn, std::move(bytes)};
    }
    if (btn == 1) return PasteReq{};   // middle click pastes, as everywhere on Linux
    if (btn == 0 && e.click_count == 1 && (e.mods.primary() || !m.cfg.links_need_ctrl)) {   // ⌘-click on the Mac, ctrl+click on the PC
        if (auto url = se.term->link_at(col, row); !url.empty()) return OpenUrl{std::move(url)};
    }
    if (btn == 0) {
        const int vr = view_row(m, e.position.y);
        // the selection toolbar is a control, not text
        if (const auto hit = e_win.control; hit != 0 &&
            (hit == node_id("sel") || hit == node_id("sel.copy") || hit == node_id("sel.find") || hit == node_id("sel.open") ||
             hit == node_id("sel.clear")))
            return std::nullopt;
        // shift+click: extend what is selected to here
        if (e.mods.shift && se.term->has_selection() && e.click_count == 1)
            return SelectExtend{col, vr, e.position, 0.0f, Extend::shift_click};
        // a click in the gutter on a prompt, or a fourth click: the whole command's output
        const bool gutter = m.cfg.shell_marks && e.position.x < m.metrics.origin_x;
        if (gutter || e.click_count >= 4) {
            const std::int64_t abs = se.term->view_to_abs(vr);
            for (const auto& c : se.term->commands()) {
                if (!c.ran || c.prompt_row < 0) continue;
                // a finished command ends at its D mark -- even one whose output
                // shared its prompt's row (end == prompt): taking that for still
                // running made its block reach the bottom and swallow every
                // later click
                const std::int64_t end = c.finished && c.end_row >= 0 ? std::max(c.end_row, c.output_row + 1) : se.term->total_rows();
                const bool hit = gutter ? abs == c.prompt_row : abs >= c.prompt_row && abs < end;
                if (!hit || c.output_row < 0 || end - 1 < c.output_row) continue;
                return SelectOutput{c.output_row, end - 1};
            }
            if (gutter) return std::nullopt;
        }
        return SelectBegin{col, vr, e.click_count, e.position,
                           e.mods.alt ? SelectShape::block : SelectShape::linear};   // alt+drag: a rectangle
    }
    return std::nullopt;
}

std::optional<App::Msg> App::on(const Model& m, const MouseMove& e_win) {
    const Session& se = m.tab();
    if (m.arrange.hold) return PaneGrabAt{e_win.position};   // a pane in hand: over a pane it docks, over the strip it is a tab
    if (m.strip.drag_tab >= 0) return TabDragAt{e_win.position};   // a tab in hand: off the strip it tears, over a pane it docks
    if (in_strip(m, e_win.position) && se.mouse_button < 0 && !se.selecting) return std::nullopt;   // the tab strip's
    if (m.pane_drag) return std::nullopt;   // a divider being dragged: its gesture's
    MouseMove e = e_win;
    e.position.y -= term_top(m);   // terminal coordinates from here on
    e.position.x -= term_left(m);
    // in the focused pane (a split tab's other panes are not its)
    const bool in_pane = e.position.x >= 0.0f && e.position.y >= 0.0f && e.position.x < m.size.x && e.position.y < m.size.y;
    if (m.settings.open || se.page()) return std::nullopt;   // no links, minimap or reporting over a page
    if (!minimap_on(m) && (m.minimap.open || m.minimap.hover_y >= 0.0f))
        return MinimapHover{false, std::nullopt};
    if (minimap_on(m) && se.mouse_button < 0 && !se.selecting) {
        const bool adjacent = in_pane && !in_corner(m, e_win.position)   // the buttons beside it are theirs
                           && e.position.x > m.size.x - (m.minimap.open ? mm_open(m.cfg) + 8.0f : mm_rest(m.cfg) + 4.0f);
        const bool over = adjacent && e.position.x > m.size.x - std::max(m.minimap.width, mm_rest(m.cfg));
        const float y = over ? e.position.y : -1.0f;
        if (adjacent != m.minimap.open || y != m.minimap.hover_y) return MinimapHover{adjacent, y >= 0.0f ? std::optional<float>{y} : std::nullopt};
        if (adjacent) return std::nullopt;
    }
    // The app wants the mouse: motion is the app's, reported once per CELL
    // (a TUI redraws per report; per pixel floods the pty). Any-motion mode
    // (1003: htop, lazygit, a TUI with hover) gets buttonless motion -- with
    // button 3, "no button" -- the others only drags.
    // A passive app (zero) that grabs the mouse in full mid-press (dragging a
    // tab) takes the gesture: hand's selection goes, the drag is reported.
    if (se.passive_press && se.selecting && se.term->mouse_reporting() && !se.term->mouse_passive()) {
        const int col = cell_of(e.position.x, m.metrics.origin_x, m.metrics.cell_w, se.term->cols());
        const int row = cell_of(e.position.y, m.metrics.origin_y, m.metrics.cell_h, se.term->rows());
        return ReportMotion{col, row, se.term->encode_mouse(0, col, row, true, true, e.mods), true};
    }
    if (se.term->mouse_reporting() && !se.selecting && !e.mods.shift) {
        const int col = cell_of(e.position.x, m.metrics.origin_x, m.metrics.cell_w, se.term->cols());
        // passive (2029): the app's rows are the live screen's; over history the pointer is hand's
        const int row = cell_of(e.position.y, m.metrics.origin_y, m.metrics.cell_h, se.term->rows()) -
                        (se.term->mouse_passive() ? se.term->scroll_offset() : 0);
        const bool inside = e.position.x >= 0.0f && e.position.y >= 0.0f && e.position.x < m.size.x && e.position.y < m.size.y && row >= 0;
        if (se.mouse_button >= 0 || (se.term->mouse_any_motion() && inside)) {
            if (col == se.mouse_cell_col && row == se.mouse_cell_row) return std::nullopt;
            auto bytes = se.term->encode_mouse(se.mouse_button >= 0 ? se.mouse_button : 3, col, row, true, true, e.mods);
            return ReportMotion{col, row, std::move(bytes)};
        }
    }
    if (!se.selecting && se.mouse_button < 0) {
        if (!in_pane) {   // over another pane or a divider: nothing of this one is hovered
            if (se.hover_url.empty()) return std::nullopt;
            return HoverLink{0, 0, false, {}};
        }
        // links read as clickable while the accelerator is held (⌘ / ctrl), or
        // always when they need none
        const bool armed = e.mods.primary() || !m.cfg.links_need_ctrl;
        const int col = cell_of(e.position.x, m.metrics.origin_x, m.metrics.cell_w, se.term->cols());
        const int row = cell_of(e.position.y, m.metrics.origin_y, m.metrics.cell_h, se.term->rows());
        std::string url = armed ? se.term->link_at(col, row) : std::string{};
        if (url == se.hover_url && armed == m.ctrl_held) return std::nullopt;
        return HoverLink{col, row, armed, std::move(url)};
    }
    const int col = cell_of(e.position.x + m.metrics.cell_w * 0.5f, m.metrics.origin_x, m.metrics.cell_w, se.term->cols() + 1);
    if (se.mouse_button >= 0) return std::nullopt;   // a held button with reporting off (shift): nothing to send
    // Passive tracking (2029): the app heard the press, so it hears the drag
    // (button-event motion, once per cell) -- zero drags its tabs with it.
    // Marked handled once the drag is hand's selection.
    const bool drags_app = se.passive_press && se.term->mouse_passive();
    const int rcol = drags_app ? cell_of(e.position.x, m.metrics.origin_x, m.metrics.cell_w, se.term->cols()) : -1;
    const int rrow = drags_app ? cell_of(e.position.y, m.metrics.origin_y, m.metrics.cell_h, se.term->rows()) - se.term->scroll_offset() : -1;
    const bool new_cell = drags_app && rrow >= 0 && (rcol != se.mouse_cell_col || rrow != se.mouse_cell_row);
    // A click is not a drag until the pointer has really travelled: a hand on
    // a trackpad wobbles a few pixels in a tap, and across a cell edge that
    // selected one character (SEL 1L 1ch after a plain click). Word and line
    // clicks (2x, 3x) select at once, and a drag already under way goes on.
    if (se.sel_clicks == 1 && !past_click_slop(m, se.sel_down, e.position) && !se.term->selection_info().chars) {
        if (!new_cell) return std::nullopt;
        return ReportMotion{rcol, rrow, se.term->encode_mouse(0, rcol, rrow, true, true, e.mods)};
    }
    SelectExtend x{col, view_row(m, e.position.y), e.position, se.term->alt_screen() ? 0.0f : edge_speed(m, e.position.y)};
    if (new_cell) {
        x.report = se.term->encode_mouse(0, rcol, rrow, true, true, e.mods, true);
        x.report_col = rcol;
        x.report_row = rrow;
    }
    return x;
}

std::optional<App::Msg> App::on(const Model&, const DropEvent& d) {
    if (d.paths.empty()) return std::nullopt;
    return Dropped{d.paths};
}

std::optional<App::Msg> App::on(const Model& m, const MouseUp& e_win) {
    const Session& se = m.tab();
    if (m.arrange.hold) return PaneDrop{};
    if (in_strip(m, e_win.position) && se.mouse_button < 0 && !se.selecting) return std::nullopt;   // the tab strip's
    MouseUp e = e_win;
    e.position.y -= term_top(m);   // terminal coordinates from here on
    e.position.x -= term_left(m);
    if (se.page()) return std::nullopt;
    if (se.mouse_button >= 0) {
        const int col = cell_of(e.position.x, m.metrics.origin_x, m.metrics.cell_w, se.term->cols());
        const bool passive = se.term->mouse_passive();
        const int row = cell_of(e.position.y, m.metrics.origin_y, m.metrics.cell_h, se.term->rows()) - (passive ? se.term->scroll_offset() : 0);
        // passive: a middle click was hand's paste -- its release says so
        auto bytes = row >= 0 ? se.term->encode_mouse(se.mouse_button, col, row, false, false, e.mods, passive && se.mouse_button == 1) : std::string{};
        return ReportRelease{std::move(bytes)};
    }
    if (se.selecting) {
        // a click that selected no text -- it never left its cell, jittered by a
        // pixel, or landed on blank space -- selects nothing: no highlight, no
        // toolbar, no copy
        const auto si = se.term->selection_info();
        const bool still = !past_click_slop(m, se.sel_down, e.position);
        const bool discard = !si.any || si.chars == 0 || (se.sel_clicks == 1 && (still || (si.r0 == si.r1 && si.c0 == si.c1)));
        // a passive app heard the press: it hears the release, marked handled
        // when hand made a selection of it (so zero doesn't take it as a click)
        std::string report;
        if (se.passive_press && se.term->mouse_reporting()) {   // (also when it took the mouse in full since)
            const int col = cell_of(e.position.x, m.metrics.origin_x, m.metrics.cell_w, se.term->cols());
            const int row = cell_of(e.position.y, m.metrics.origin_y, m.metrics.cell_h, se.term->rows()) - (se.term->mouse_passive() ? se.term->scroll_offset() : 0);
            if (row >= 0) report = se.term->encode_mouse(0, col, row, false, false, e.mods, !discard);
        }
        return SelectEnd{discard ? SelectEnding::discard : SelectEnding::keep, std::move(report)};
    }
    return std::nullopt;
}

/// Overlay dismissals arrive as Left on the overlay's id.

}  // namespace hand
