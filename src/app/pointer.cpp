// hand::App — the pointer over the terminal: selecting text, reporting the
// mouse to an app that asked for it (xterm modes), hovering links, the
// minimap's reveal.
//
//   SelectBegin ─▶ SelectExtend* ─▶ SelectEnd{keep | discard}
//   ReportPress ─▶ ReportMotion* ─▶ ReportRelease        (mouse reporting on)
//
// input_pointer.cpp decides WHICH of these a gesture is (and encodes the bytes);
// this file only applies them.

#include "detail.hpp"

namespace hand {

// ── the selection ──────────────────────────────────────────────────────────

App::Cmd App::update(Model& m, SelectBegin s) {
    Session& se = m.tab();
    const bool block = s.shape == SelectShape::block;
    se.sel_anchor_edge = -1;
    if (!block && s.clicks <= 1) {
        // A plain press selects nothing (kitty, every text field): it anchors
        // at the cell edge nearest the pointer, and the drag selects the
        // cells between that edge and the pointer's.
        se.term->select_clear();
        se.sel_anchor_row = se.term->view_to_abs(s.row);
        se.sel_anchor_edge = detail::cell_of(s.at.x + m.metrics.cell_w * 0.5f, m.metrics.origin_x, m.metrics.cell_w, se.term->cols() + 1);
    } else {
        se.term->select_begin(s.col, s.row, s.clicks, block);   // alt+drag: a rectangle; 2x a word, 3x a line
    }
    se.selecting = true;
    se.sel_clicks = block ? 0 : std::max(s.clicks, 1);   // (a platform without click counts: 0 is a single click)
    se.sel_down = s.at;
    se.sel_pos = s.at;
    se.sel_edge = 0.0f;
    return {};
}

App::Cmd App::update(Model& m, SelectExtend s) {
    Session& se = m.tab();
    if (s.how == Extend::shift_click) {
        se.sel_anchor_edge = -1;
        se.term->select_extend(s.col, s.row);
        se.selecting = true;
    } else {
        detail::drag_selection(se, s.col, s.row);
    }
    se.sel_pos = s.at;
    se.sel_edge = s.edge;
    if (!s.report.empty()) {   // passive: the app hears the drag too
        se.mouse_cell_col = s.report_col;
        se.mouse_cell_row = s.report_row;
        if (se.pty) se.input += s.report;
    }
    return {};
}

App::Cmd App::update(Model& m, SelectOutput s) {
    Session& se = m.tab();
    se.term->select_abs(s.first, 0, s.last, se.term->cols() - 1, 1);
    se.selecting = false;
    return {};
}

App::Cmd App::update(Model& m, SelectEnd s) {
    m.tab().passive_press = false;
    if (!s.report.empty() && m.tab().pty) m.tab().input += s.report;   // a passive app hears the release too
    if (s.ending == SelectEnding::discard) {   // a click, not a selection
        m.tab().term->select_clear();
        m.tab().sel_clicks = 0;
    } else if (m.cfg.copy_on_select) {
        return update(m, Copy{});
    }
    m.tab().selecting = false;
    m.tab().sel_edge = 0.0f;
    return {};
}

App::Cmd App::update(Model& m, SelectClear) {
    m.tab().term->select_clear();
    return {};
}

// ── mouse reporting ────────────────────────────────────────────────────────

App::Cmd App::update(Model& m, ReportPress r) {
    Session& se = m.tab();
    if (se.pty) se.input += r.bytes;
    if (r.select) {   // passive: hand's selection runs the drag, the app heard the press (and hears the drag)
        se.passive_press = !r.bytes.empty();
        se.mouse_cell_col = se.mouse_cell_row = -1;
        return update(m, *r.select);
    }
    if (r.paste) {                               // passive: hand pastes, the app heard the press (marked handled)
        if (r.button >= 0) se.mouse_button = r.button;
        return update(m, PasteReq{});
    }
    se.mouse_button = r.button;
    return {};
}

App::Cmd App::update(Model& m, ReportMotion r) {
    Session& se = m.tab();
    if (r.take) {   // the passive app took the mouse mid-press: the drag is its, not a selection
        se.term->select_clear();
        se.selecting = false;
        se.sel_clicks = 0;
        se.sel_edge = 0.0f;
        se.passive_press = false;
        se.mouse_button = 0;
    }
    se.mouse_cell_col = r.col;
    se.mouse_cell_row = r.row;
    if (se.pty && !r.bytes.empty()) se.input += r.bytes;
    return {};
}

App::Cmd App::update(Model& m, ReportRelease r) {
    Session& se = m.tab();
    se.mouse_button = -1;
    se.passive_press = false;
    if (se.pty && !r.bytes.empty()) se.input += r.bytes;
    return {};
}

/// The wheel, to the app that owns the mouse (reports) or the alternate
/// screen (arrow keys): the view stays where it is (snapping live on a wheel
/// tick is what made scrolling jump to the bottom). Fractional rows add up
/// to whole notches; turning back starts afresh.
App::Cmd App::update(Model& m, ReportWheel r) {
    Session& se = m.tab();
    if (r.rows * se.wheel_acc < 0.0f) se.wheel_acc = 0.0f;
    se.wheel_acc += r.rows;
    const int n = static_cast<int>(std::trunc(se.wheel_acc));
    if (n == 0 || !se.term) return {};
    se.wheel_acc -= static_cast<float>(n);
    std::string out;
    for (int i = 0; i < std::min(std::abs(n), 10); ++i)
        out += r.keys ? se.term->encode_key(n > 0 ? mayag::Key::up : mayag::Key::down, {})
                      : se.term->encode_mouse(n > 0 ? 64 : 65, r.col, r.row, true, false, r.mods);
    if (se.pty || se.starting) se.input += out;
    return {};
}

// ── hovering ───────────────────────────────────────────────────────────────

App::Cmd App::update(Model& m, HoverLink h) {
    m.ctrl_held = h.armed;
    const bool none = h.url.empty();
    m.tab().hover_url = std::move(h.url);
    (void)m.tab().term->hover(none ? -1 : h.col, none ? -1 : h.row);
    return {};
}

App::Cmd App::update(Model& m, MinimapHover h) {
    m.minimap.open = h.open;
    m.minimap.hover_y = h.y.value_or(-1.0f);
    return {};
}

App::Cmd App::update(Model& m, PointerLeft) {
    m.minimap.open = false;
    m.minimap.hover_y = -1.0f;
    m.tab().hover_url.clear();
    return {};
}

}  // namespace hand
