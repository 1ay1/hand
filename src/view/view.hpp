#pragma once
// hand::view — the widget tree, one function per branch. Internal.

#include "../app/detail.hpp"

#include <mayag/mayag.hpp>
#include <mayag/widget/tab_strip.hpp>

namespace hand::view {

/// What tab `i` says on the strip: its title, folder or machine, glyph, rings.
[[nodiscard]] mayag::dsl::TermTabInfo tab_info(const Model& m, std::size_t i);

/// The tab strip: every session as a TermTabInfo, in the configured style.
[[nodiscard]] mayag::Node tabs(const mayag::Ctx& c, const Model& m, float height);
/// The terminal: the grid, the cursor's motion, and what sits over the cells.
[[nodiscard]] mayag::Node terminal(const mayag::Ctx& c, const Model& m);
/// A session's screen as it is now (cached like the terminal's own): the tabs page's preview of a tab of this window.
[[nodiscard]] const mayag::dsl::TermGrid& screen_grid(const Model& m, const Session& se);
/// The front tab: its terminal, or its panes (a split tab) and the dividers between them.
[[nodiscard]] mayag::Node panes(const mayag::Ctx& c, const Model& m);
/// What floats over the whole window: dialog, toasts, search, HUD. Posted
/// as overlays.
void overlays(const mayag::Ctx& c, const Model& m);
/// The pieces overlays() composes, each in its own file (they are the heavy
/// widgets, so they compile in parallel).
mayag::Node settings_page(const mayag::Ctx& c, const Model& m);   ///< settings_page.cpp: the settings tab
mayag::Node hosts_page(const mayag::Ctx& c, const Model& m);      ///< hosts_page.cpp: the hosts tab (ctrl+shift+h)
mayag::Node tabs_page(const mayag::Ctx& c, const Model& m);       ///< tabs_page.cpp: the tabs tab (ctrl+shift+l)
void dialog(const mayag::Ctx& c, const Model& m);             ///< dialog.cpp
/// settings_page's Theme page (theme_editor.cpp).
[[nodiscard]] mayag::Node theme_editor(const mayag::Ctx& c, const Model& m);
/// A terminal theme from a palette and the config (term_theme is this over m.palette).
[[nodiscard]] mayag::dsl::TermTheme term_theme_of(const Palette& p, const Config& cfg);
/// The settings panel's props.
[[nodiscard]] mayag::dsl::SettingsPanelProps settings_props(const mayag::Ctx& c, const Model& m);

/// The palette as theme colours.
[[nodiscard]] inline mayag::Color<mayag::Srgb> rgb(std::uint32_t v) { return mayag::dsl::rgb_of(v); }

}  // namespace hand::view
