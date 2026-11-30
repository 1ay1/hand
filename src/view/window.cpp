// hand::view — the window's widget tree: the file pane beside the tabs.
//
//   row
//   ├── the sidebar              the window's, full height, when open: file_pane (ctrl+shift+e)
//   │                            or host_list (ctrl+shift+h); its band level with the strip
//   └── tabbed_window
//       ├── tab_strip            one TermTabInfo per session         (view/tabs.cpp)
//       └── the active tab       a terminal: terminal_view + overlays (view/terminal.cpp)
//                                a file: text_editor               (view/editor.cpp)
//                                the settings: settings_panel      (view/settings_page.cpp)
//                                the hosts: ssh_manager            (view/ssh_overlay.cpp)
//
// Plus what floats over the whole window -- dialog, toasts, host picker,
// search, resize readout (view/overlays.cpp) -- and the settings window
// (view/settings.cpp). Nothing here draws: it turns the model into widget
// props and composes mayag widgets.

#include "view.hpp"

#include <mayag/widget/terminal/window.hpp>
#include <mayag/widget/file_pane.hpp>
#include <mayag/widget/host_list.hpp>
#include <mayag/widget/tab_strip.hpp>

namespace hand {

using namespace mayag;
using namespace mayag::dsl;

Node App::view(const Model& m) {
    const Ctx& c = ctx();
    view::overlays(c, m);
    Node body = m.tab().settings ? view::settings_page(c, m) : m.tab().hosts ? view::hosts_page(c, m)
              : m.tab().review ? view::review_page(c, m)
              : m.tab().file ? view::editor(c, m) : view::terminal(c, m);
    // The tabs switch what is in the content column, so the strip spans it and
    // nothing else; the file pane is the window's, not a tab's, so it runs the
    // window's full height beside them (VS Code, Zed), its title band level
    // with the strip.
    const float side = m.pane.open ? m.pane.width : 0.0f;
    const float full = std::clamp(m.cfg.tab_height, 22.0f, 60.0f);
    TabbedWindowProps wp{.size = Vec2{m.win.x - side, m.win.y}, .strip_full = full, .strip_t = m.strip.t, .bottom = m.cfg.tab_bottom,
                         .switch_t = m.strip.switch_t, .switch_dir = m.strip.switch_dir};
    Node strip = m.strip.t > 0.0f ? view::tabs(c, m, full) : Node{};
    // no strip and no system title bar: the window's buttons, small, in the corner
    if (detail::corner_buttons(m)) corner_controls(c, "corner", detail::corner_props(m));
    Node content = tabbed_window(c, wp, std::move(strip), std::move(body));
    if (!m.pane.open) return content;
    // the sidebar: Files or Hosts, wearing the strip's paper in its band
    const auto paper = tab_strip_paper(c.theme, m.cfg.tab_style);
    const auto resize = [](SidePanelResize r) -> App::Msg { return App::PaneResize{r.begin, r.grow, r.end}; };
    Node pane;
    if (m.pane.view == PaneModel::View::hosts) {
        HostListProps hp = detail::hosts_props(m);
        hp.title_bg = paper.paper;
        hp.title_line = paper.hairline;
        pane = host_list(c, "sidehosts", m.pane.hosts, hp, [](HostListOp op) -> App::Msg { return App::HostsOp{std::move(op)}; }, resize);
    } else {
        FilePaneProps pp = detail::pane_props(m);
        pp.title_bg = paper.paper;
        pp.title_line = paper.hairline;
        pane = file_pane(c, "files", m.pane.ui, pp, [](FilePaneOp op) -> App::Msg { return App::PaneOp{std::move(op)}; }, resize);
    }
    return (m.cfg.files_left ? h(node(std::move(pane)), node(std::move(content))) : h(node(std::move(content)), node(std::move(pane))))
           | size(m.win.x, m.win.y);
}

}  // namespace hand
