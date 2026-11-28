// hand::App — settings: the panel over the terminal, and its edits.

#include "detail.hpp"
#include "fx/fx.hpp"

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

App::Cmd App::update(Model& m, ToggleSettings) {
    const Config start = m.cfg;
    const bool was_browsing = m.settings.ui.menu >= 0;
    m.settings.open = !m.settings.open;
    m.settings.ui.filtering = false;
    if (m.settings.ui.menu >= 0) dsl::settings_ops::close_menu(m.settings.ui, true);
    for (auto& e : std::exchange(m.settings.ui.out, {})) { const Config before = m.cfg; if (setting_apply(m.cfg, e)) apply(m, before); }
    Cmd fonts = Cmd::batch(sync_fonts(m, start, was_browsing), sync_font_previews(m));
    if (!m.settings.open && !m.cfg.demo) return Cmd::batch(std::move(fonts), Cmd::run(fx::save_config, m.cfg, m.env.config_path));   // closing is "done"
    return fonts;
}

App::Cmd App::update(Model& m, Panel p) {
    const Config start = m.cfg;
    const bool was_browsing = m.settings.ui.menu >= 0;
    p.op(m.settings.ui);
    for (auto& e : std::exchange(m.settings.ui.out, {})) {
        const Config before = m.cfg;
        if (setting_apply(m.cfg, e)) apply(m, before);
    }
    // the menu just closed: what it settled on gets its every weight
    const bool settled = was_browsing && m.settings.ui.menu < 0;
    Cmd fonts = Cmd::batch(sync_fonts(m, start, settled), sync_font_previews(m));
    if (std::exchange(m.settings.ui.close, false)) return Cmd::batch(std::move(fonts), update(m, ToggleSettings{}));
    return fonts;
}

// ── fonts: every installed family offered, each loaded when it is needed ──

/// font.family / font.ui moved: that face into its role, off the UI thread
/// (mayag LoadFont). Until it lands the role keeps the face it had. While
/// the typeface menu is open each row tried is applied by its regular alone
/// (usually already loaded as that row's preview: instant); when the menu
/// closes, the chosen family's every weight and slant follows.
App::Cmd App::sync_fonts(Model& m, const Config& before, bool settled) {
    std::vector<Cmd> cmds;
    const bool browsing = m.settings.open && m.settings.ui.menu >= 0;
    const auto load = [&](mayag::FontFamily role, std::string fam) {
        cmds.push_back(mayag::LoadFont<Msg>{role, fam, !browsing, [role](std::string got) -> Msg { return FontIn{role, std::move(got)}; }});
    };
    const auto t = term_font_name(m.cfg), u = ui_font_name(m.cfg);
    if (!t.empty() && (t != term_font_name(before) || settled)) load(kTermRole, t);
    if (!u.empty() && (u != ui_font_name(before) || settled)) load(kUiRole, u);
    return Cmd::batch(std::move(cmds));
}

/// The typeface menu is open: the rows it shows (and one either side) each
/// get a preview role with their family's regular, loaded as they scroll in;
/// a row keeps its slot while it stays on screen. A row is set in its own
/// face once that face is in (FontIn), in the menu's face until then.
App::Cmd App::sync_font_previews(Model& m) {
    const auto& ui = m.settings.ui;
    if (!m.settings.open || ui.menu < 0) return {};
    const auto specs = setting_specs(m.cfg, m.env.keymap);
    const auto& spec = specs[static_cast<std::size_t>(ui.menu)];
    if (spec.section != "font" || (spec.key != "family" && spec.key != "ui")) return {};
    const auto& names = spec.key == "family" ? m.cfg.fonts : m.cfg.ui_fonts;
    auto& slots = m.font_previews;   // what each preview role holds (or is loading)
    if (slots.size() < kPreviewRoles) slots.resize(kPreviewRoles);
    std::vector<bool> keep(kPreviewRoles, false);
    std::vector<std::size_t> missing;
    for (const int o : dsl::settings_ops::menu_visible(ui, specs)) {
        const auto idx = static_cast<std::size_t>(o);
        if (idx >= names.size()) continue;
        const auto have = std::ranges::find_if(slots, [&](const FontPreview& p) { return p.family == names[idx]; });
        if (have != slots.end()) keep[static_cast<std::size_t>(have - slots.begin())] = true;
        else missing.push_back(idx);
    }
    std::vector<Cmd> cmds;
    std::size_t s = 0;
    for (const std::size_t idx : missing) {
        while (s < kPreviewRoles && keep[s]) ++s;
        if (s == kPreviewRoles) break;   // more rows than slots: the rest wait for the next scroll
        keep[s] = true;
        slots[s] = FontPreview{names[idx], false};
        const mayag::FontFamily role = preview_role(s);
        cmds.push_back(mayag::LoadFont<Msg>{role, names[idx], false, [role](std::string got) -> Msg { return FontIn{role, std::move(got)}; }});
    }
    rebuild_previews(m);
    return Cmd::batch(std::move(cmds));
}

/// cfg.previews (what the menus read: slot s shows option `index`) from the
/// slots whose faces are in.
void App::rebuild_previews(Model& m) {
    m.cfg.previews.assign(m.font_previews.size(), Config::Preview{true, static_cast<std::size_t>(-1)});
    for (std::size_t s = 0; s < m.font_previews.size(); ++s) {
        const auto& p = m.font_previews[s];
        if (!p.ready) continue;
        if (const auto it = std::ranges::find(m.cfg.fonts, p.family); it != m.cfg.fonts.end())
            m.cfg.previews[s] = {true, static_cast<std::size_t>(it - m.cfg.fonts.begin())};
        // the same family in both menus shares the slot: the menu that is open reads it
        if (const auto it = std::ranges::find(m.cfg.ui_fonts, p.family); it != m.cfg.ui_fonts.end() && m.settings.ui.menu >= 0) {
            const auto specs = setting_specs(m.cfg, m.env.keymap);
            if (specs[static_cast<std::size_t>(m.settings.ui.menu)].key == "ui")
                m.cfg.previews[s] = {false, static_cast<std::size_t>(it - m.cfg.ui_fonts.begin())};
        }
    }
}

App::Cmd App::update(Model& m, FontIn f) {
    if (f.role == kTermRole) { fit(m); m.tab().grid_key = 0; return {}; }   // the cell is the new face's
    if (f.role == kUiRole) return {};
    for (std::size_t s = 0; s < m.font_previews.size(); ++s)   // a preview, if its slot still wants it
        if (preview_role(s) == f.role && m.font_previews[s].family == f.family) m.font_previews[s].ready = !f.family.empty();
    rebuild_previews(m);
    return {};
}

}  // namespace hand
