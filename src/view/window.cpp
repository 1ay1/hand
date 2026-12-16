// hand::view — the window's widget tree.
//
//   tabbed_window
//   ├── tab_strip            one TermTabInfo per session         (view/tabs.cpp)
//   └── the active tab       a terminal: terminal_view + overlays (view/terminal.cpp)
//                            the settings: settings_panel      (view/settings_page.cpp)
//
// Plus what floats over the whole window -- dialog, toasts, search, resize
// readout (view/overlays.cpp). Nothing here draws: it turns the model into
// widget props and composes mayag widgets.

#include "view.hpp"

#include <mayag/widget/terminal/window.hpp>
#include <mayag/widget/tab_strip.hpp>

namespace hand {

using namespace mayag;
using namespace mayag::dsl;

Node App::view(const Model& m) {
    const Ctx& c = ctx();
    view::overlays(c, m);
    Node body = m.tab().settings ? view::settings_page(c, m) : view::terminal(c, m);
    const float full = std::clamp(m.cfg.tab_height, 22.0f, 60.0f);
    TabbedWindowProps wp{.size = m.win, .strip_full = full, .strip_t = m.strip.t, .bottom = m.cfg.tab_bottom,
                         .switch_t = m.strip.switch_t, .switch_dir = m.strip.switch_dir};
    Node strip = m.strip.t > 0.0f ? view::tabs(c, m, full) : Node{};
    // no strip and no system title bar: the window's buttons, small, in the
    // top-left corner, over a band that keeps the first row clear of them
    if (const float band = detail::corner_band(m); band > 0.0f) body = (v(std::move(body)) | pad(band, 0.0f, 0.0f, 0.0f)).build();
    if (detail::corner_buttons(m)) corner_controls(c, "corner", detail::corner_props(m));
    return tabbed_window(c, wp, std::move(strip), std::move(body));
}

}  // namespace hand
