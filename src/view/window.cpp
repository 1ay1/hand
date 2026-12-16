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
    Node win = tabbed_window(c, wp, std::move(strip), std::move(body));
    const float sheen = std::clamp(m.cfg.sheen, 0.0f, 1.0f);
    if (sheen <= 0.0f) return win;
    // window.sheen, the glossy light, in two parts:
    //  * under everything: a soft glow down from the top edge and a wider
    //    pool of light from the top-left, as on a curved sheet of glass. Only
    //    the paper shows it (text and coloured cells sit on top), and the
    //    tab strip, whose paper lets it through on a translucent window
    //  * over everything, at the very edge: a rim of light, brightest along
    //    the top -- what makes a pane read as glass rather than a hole
    // Light on a dark paper, a whisper on a light one (white on white is
    // only a haze). The alphas are small because blending is in linear
    // light, where a little white lifts a dark paper a lot: at sheen 1 the
    // top of One Dark's paper rises ~20 levels, the rim ~30.
    const float k = sheen * (m.palette.light ? 0.5f : 1.0f);
    const auto white = colors::white;
    const float W = m.win.x, H = m.win.y, r = m.cfg.window_radius();
    Node glow = (box() | size(W, std::min(H, std::max(120.0f, H * 0.42f))) | absolute(0.0f, 0.0f)
                 | linear_gradient(white.fade(0.022f * k), white.fade(0.0f))).build();
    Node pool = (box() | size(W, H) | absolute(0.0f, 0.0f)
                 | radial_gradient(white.fade(0.014f * k), white.fade(0.0f), {0.18f, 0.0f}, 0.75f)).build();
    Node rim = (box() | size(W, H) | absolute(0.0f, 0.0f) | radius(r)
                | border(1.0f, white.fade(0.035f * k))
                | inner_shadow(0.0f, white.fade(0.07f * k), {0.0f, 1.0f})).build();   // unnamed: the pointer goes through
    return (z(std::move(pool), std::move(glow), std::move(win), std::move(rim)) | size(W, H)).build();
}

}  // namespace hand
