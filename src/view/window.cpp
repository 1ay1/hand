// hand::view — the window's widget tree.
//
//   tabbed_window
//   ├── tab_strip            one TermTabInfo per session         (view/tabs.cpp)
//   └── the active tab       a terminal: terminal_view + overlays (view/terminal.cpp)
//                            the settings: settings_panel      (view/settings_page.cpp)
//                            the hosts: ssh_manager            (view/hosts_page.cpp)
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
    Node body = m.tab().settings ? view::settings_page(c, m) : m.tab().hosts ? view::hosts_page(c, m) : m.tab().tabs_page ? view::tabs_page(c, m) : view::panes(c, m);
    const float full = std::clamp(m.cfg.tab_height, Config::kTabHeightMin, Config::kTabHeightMax);
    TabbedWindowProps wp{.size = m.win, .strip_full = full, .strip_t = m.strip.t, .bottom = m.cfg.tab_bottom,
                         .switch_t = m.strip.switch_t, .switch_dir = m.strip.switch_dir};
    Node strip = m.strip.t > 0.0f ? view::tabs(c, m, full) : Node{};
    // no strip and no system title bar: the window's buttons, small, over the
    // top-left corner of what is there -- they take no room, and are faint
    // until the pointer is on them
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
    // What the GPU pays for is pixels SHADED, not pixels lit: a full-window
    // layer is ~0.3-0.5 ms of an M1's GPU at 1920x1200 whatever it draws,
    // and these were four of them -- more than the whole terminal under
    // them, every frame. So each one is clipped (a clip is a scissor: no
    // fragment runs outside it) to where it can show.
    const auto clipped = [](Node n, float x, float y, float w, float h) {
        return (z(std::move(n)) | size(w, h) | absolute(x, y) | clip).build();
    };
    // Both ramps are fewer steps of 8 bits than they are pixels long: dithered
    // by one such step of this paper, or the light would come down in bands.
    const float soft = dither_step(c.theme.background, m.cfg.opacity);
    Node glow = (box() | size(W, std::min(H, std::max(120.0f, H * 0.42f))) | absolute(0.0f, 0.0f)
                 | linear_gradient(white.fade(0.022f * k), white.fade(0.0f)) | dither(soft)).build();
    // the pool's ellipse: centre (0.18, 0), radius 0.75 of the window -- none of it right of 0.93 or below 0.75
    Node pool = clipped((box() | size(W, H) | absolute(0.0f, 0.0f)
                         | radial_gradient(white.fade(0.014f * k), white.fade(0.0f), {0.18f, 0.0f}, 0.75f) | dither(soft)).build(),
                        0.0f, 0.0f, std::ceil(W * 0.93f), std::ceil(H * 0.75f));
    // the rim lights only the edge: the same window-sized box, seen through four strips along it
    // (each past the corner radius, so a rounded corner's curve is inside one)
    const auto rim_at = [&](float x, float y) {
        return (box() | size(W, H) | absolute(-x, -y) | radius(r)
                | border(1.0f, white.fade(0.035f * k))
                | inner_shadow(0.0f, white.fade(0.07f * k), {0.0f, 1.0f})).build();   // unnamed: the pointer goes through
    };
    const float e = std::min(std::ceil(r) + 2.0f, std::floor(std::min(W, H) * 0.5f));
    Node rim = (z(clipped(rim_at(0.0f, 0.0f), 0.0f, 0.0f, W, e), clipped(rim_at(0.0f, H - e), 0.0f, H - e, W, e),
                  clipped(rim_at(0.0f, e), 0.0f, e, e, H - 2.0f * e), clipped(rim_at(W - e, e), W - e, e, e, H - 2.0f * e))
                | size(W, H) | absolute(0.0f, 0.0f)).build();
    return (z(std::move(pool), std::move(glow), std::move(win), std::move(rim)) | size(W, H)).build();
}

}  // namespace hand
