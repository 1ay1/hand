// hand::view — the settings tab (ctrl+, / ⌘,): the settings panel as the
// tab's page, edge to edge in the content column (windowed: no card).

#include "view.hpp"

#include <mayag/widget/settings_panel.hpp>

namespace hand::view {

using namespace mayag;
using namespace mayag::dsl;
using namespace hand::detail;

Node settings_page(const Ctx& c, const Model& m) {
    // The panel is ~600 nodes: built once and reused while nothing it reads
    // changed. The key is everything the panel reads; hover inside it is
    // tracked by memo().
    const auto& ui = m.settings.ui;
    const MemoKey key = MemoKey{}
        .add(settings_key(m.cfg)).add(ui.selected).add(ui.query).add(ui.filtering)
        .add(ui.scroll.offset.y).add(ui.menu).add(ui.menu_query).add(ui.menu_hot).add(ui.menu_scroll.offset.y)
        .add(ui.menu_origin).add(m.size.x).add(m.size.y).add(m.cursor_on).add(m.cfg.roundness).add(m.env.config_path).add(static_cast<int>(m.env.keymap));
    return memo(key, [&] {
        SettingsPanelProps p = settings_props(c, m);
        p.windowed = true;
        p.width = m.size.x;
        p.height = m.size.y;
        p.max_width = kSettingsColumn;   // a wide screen: a centred column, controls near their titles
        // the column under the tab strip is m.size tall: a percentage of the strip-plus-body stack
        // would be the window's whole height, and the panel's footer would hang below the window
        return (node(settings_panel(c, "settings", setting_specs(m.cfg, m.env.keymap), ui, p,
                                    [](SettingsOp op) -> App::Msg { return App::Panel{std::move(op)}; }))
                | size(m.size.x, m.size.y) | clip).build();
    });
}

}  // namespace hand::view
