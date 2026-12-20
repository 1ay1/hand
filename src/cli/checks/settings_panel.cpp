// hand::cli::checks — the settings panel: open, navigate, edit, close.

#include "suites.hpp"
#include "../../app/detail.hpp"   // kSettingsColumn

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace hand::cli::checks {

using namespace mayag;

void settings_panel([[maybe_unused]] Runtime& rt, [[maybe_unused]] Vec2 size, Check& ok) {
    // ── the settings panel ──────────────────────────────────────────
    using K = mayag::Key;
    rt.window().resize(size);
    rt.tick();
    // ── links + search first, on a known screen ──────────────────
    rt.send(hand::App::Msg{hand::App::Output{std::string{
        "\x1b[2J\x1b[Hsee https://example.com/docs ok\r\n"
        "\x1b]8;;https://toe.dev\x1b\\osc8 link\x1b]8;;\x1b\\ and needle, needle\r\n"}}});
    rt.tick();
    ok(rt.model().tab().term->link_at(8, 0) == "https://example.com/docs", "a bare URL is detected under the pointer");
    ok(rt.model().tab().term->link_at(1, 1) == "https://toe.dev", "an OSC 8 hyperlink resolves to its target");
    ok(rt.model().tab().term->link_at(0, 0).empty(), "plain text is not a link");
    rt.press_key(K::f, Mods{.shift = true, .ctrl = true});
    ok(rt.model().tab().search_open, "ctrl+shift+f opens search");
    rt.type("needle");
    ok(rt.model().tab().term->search_count() == 2, "typing finds every match in the scrollback");
    rt.tick();
    ok(rt.model().tab().grid && rt.model().tab().grid->matches.size() == 2 && rt.model().tab().grid->current_match >= 0,
       "matches are highlighted, the current one marked");
    const auto cur = rt.model().tab().term->search_current();
    rt.press_key(K::enter);
    ok(rt.model().tab().term->search_current() != cur, "enter steps to the next match");
    rt.press_key(K::escape);
    ok(!rt.model().tab().search_open && rt.model().tab().term->search_count() == 0, "esc closes and clears it");
    const std::size_t tabs0 = rt.model().tab_count();
    const std::size_t shell_tab = rt.model().active();
    rt.press_key(K::comma, Mods{.ctrl = true});
    ok(rt.model().settings.open && rt.model().tab().settings && rt.model().tab_count() == tabs0 + 1,
       "ctrl+, opens settings as a tab, in front");
    ok(rt.node_rect(dsl::node_id("settings.rows")).has_value(), "the mayag settings_panel is on screen");
    {
        const auto rows = rt.node_rect(dsl::node_id("settings"));
        const auto strip = rt.node_rect(dsl::node_id("tabs"));
        ok(rows && strip && rows->top() >= strip->bottom() - 1.0f && std::fabs(rows->width() - rt.model().size.x) < 2.0f,
           "...filling the content column under the tab strip (no card, no scrim)");
        // a wide screen: the panel narrows to a centred column, its controls near their titles
        rt.window().resize(Vec2{2200.0f, size.y});
        rt.tick(); rt.tick();
        const auto wide = rt.node_rect(dsl::node_id("settings.rows"));
        const auto all = rt.node_rect(dsl::node_id("settings"));
        // the column starts a sidebar left of the rows; the rows stop short of its right edge (the scrollbar)
        const float col = wide ? wide->left() - 204.0f : 0.0f;
        const float lm = wide && all ? col - all->left() : 0.0f, rm = all ? all->right() - (col + hand::detail::kSettingsColumn) : 0.0f;
        ok(wide && all && all->width() > 2100.0f && std::fabs(lm - rm) < 4.0f && lm > 400.0f
               && wide->right() <= col + hand::detail::kSettingsColumn && wide->right() > col + hand::detail::kSettingsColumn - 24.0f,
           "...and on a wide window narrows to a centred column");
        rt.window().resize(size);
        rt.tick(); rt.tick();
    }
    {   // the wheel over the rows scrolls them (a notch glides there)
        const auto rows = rt.node_rect(dsl::node_id("settings.rows"));
        const Vec2 at = rows ? Vec2{rows->left() + rows->width() * 0.5f, rows->top() + rows->height() * 0.5f} : size * 0.5f;
        const float y0 = rt.model().settings.ui.scroll.offset.y;
        rt.window().move_to(at);
        rt.tick();
        for (int i = 0; i < 4; ++i) { rt.window().scroll(at, Vec2{0.0f, -48.0f}); rt.tick(); }
        for (int i = 0; i < 60; ++i) rt.tick();
        const float y1 = rt.model().settings.ui.scroll.offset.y;
        std::fprintf(stderr, "settings wheel: offset %.1f -> %.1f\n", static_cast<double>(y0), static_cast<double>(y1));
        ok(std::fabs(y1 - y0) > 40.0f, "the wheel over the settings rows scrolls them");
        for (int i = 0; i < 4; ++i) { rt.window().scroll(at, Vec2{0.0f, 48.0f}); rt.tick(); }
        for (int i = 0; i < 60; ++i) rt.tick();
    }
    rt.type("j");   // vi keys: font.family -> font.size
    ok(rt.model().settings.ui.selected == 1, "j selects the next setting");
    const float before = rt.model().font_size;
    const int cols = rt.model().at(shell_tab).term->cols();
    rt.press_key(K::right, Mods{.shift = true});
    ok(rt.model().cfg.font_size == before + 5.0f && rt.model().font_size == before + 5.0f,
       "shift+right steps font.size ×10, live");
    ok(rt.model().at(shell_tab).term->cols() < cols, "and the shell's grid refits to the bigger cells");
    rt.type("r");
    ok(rt.model().cfg.font_size == hand::Config{}.font_size, "r resets it");
    rt.type("/");
    rt.type("scheme");
    rt.press_key(K::enter);
    ok(rt.model().settings.ui.query == "scheme" && !rt.model().settings.ui.filtering, "/ filters, enter keeps the filter");
    const auto bg0 = rt.model().palette.bg;
    const int scheme0 = rt.model().cfg.scheme;
    rt.press_key(K::enter);   // the scheme row: open its select
    rt.tick();
    ok(rt.model().settings.ui.menu >= 0, "enter opens the scheme dropdown");
    ok(rt.node_rect(dsl::part_id("settings", dsl::kSetMenuPart)).has_value() ||
       rt.node_rect(dsl::node_id("settings.colors.scheme.select")).has_value(), "the menu is on screen");
    rt.press_key(K::down);
    ok(rt.model().palette.bg != bg0, "↓ in the menu previews the next scheme live");
    rt.press_key(K::escape);
    ok(rt.model().settings.ui.menu < 0 && rt.model().palette.bg == bg0 && rt.model().cfg.scheme == scheme0,
       "esc closes the menu and reverts the preview");
    rt.press_key(K::enter);
    rt.type("dracula");
    rt.press_key(K::enter);
    ok(rt.model().palette.bg == 0x282A36, "typing filters every scheme, enter keeps one");
    rt.press_key(K::right);
    ok(rt.model().palette.bg != 0x282A36, "→ steps to the next scheme without the menu");
    rt.press_key(K::escape);   // clears the filter
    rt.press_key(K::escape);   // closes
    ok(!rt.model().settings.open && rt.model().tab_count() == tabs0 && !rt.model().tab().settings,
       "esc clears the filter, then closes the settings tab");
    {
        // one settings tab: ctrl+, from another tab brings it to the front
        rt.press_key(K::comma, Mods{.ctrl = true});
        rt.send(hand::App::Msg{hand::App::SelectTab{hand::TabIndex{shell_tab}}});
        ok(!rt.model().settings.open, "on another tab, the settings let go of the keyboard");
        rt.press_key(K::comma, Mods{.ctrl = true});
        ok(rt.model().settings.open && rt.model().tab().settings && rt.model().tab_count() == tabs0 + 1,
           "ctrl+, again brings the same settings tab to the front (never a second)");
        rt.press_key(K::comma, Mods{.ctrl = true});
        ok(rt.model().tab_count() == tabs0 && !rt.model().settings.open, "...and on it, ctrl+, closes it");
        // the blink fades, not snaps (the real blink timer parked far away while we look)
        rt.window().drive_frames(true);
        const float blink_ms = rt.model().cfg.blink_ms;
        rt.send(hand::App::Msg{hand::msg::Edit{[](hand::App::Model& mm) { mm.cfg.blink_ms = 60000.0f; mm.cursor_on = true; mm.tab().cur_a = 1.0f; }}});
        rt.send(hand::App::Msg{hand::App::Blink{rt.model().blink_serial}});
        rt.tick();
        const float mid = rt.model().tab().cur_a;
        for (int i = 0; i < 30; ++i) rt.tick();
        ok(mid > 0.0f && mid < 1.0f && (rt.model().tab().cur_a == 0.0f || rt.model().tab().cur_a == 1.0f), "the cursor blink fades, not snaps");
        rt.send(hand::App::Msg{hand::msg::Edit{[blink_ms](hand::App::Model& mm) { mm.cfg.blink_ms = blink_ms; }}});
        rt.window().drive_frames(false);
    }
    {
        // ── the dropdown with the mouse ────────────────────────────────────
        rt.press_key(K::comma, Mods{.ctrl = true});
        rt.tick();
        // the terminal-font select: on the first screen of the panel (a click
        // lands where a user's would, so the target must be in view)
        const auto trig = dsl::node_id("settings.font.family.select");
        rt.click(trig);
        ok(rt.model().settings.ui.menu >= 0, "clicking the dropdown opens it");
        rt.click(trig);
        ok(rt.model().settings.ui.menu < 0, "clicking it again closes it");
        rt.click(trig);
        rt.click(dsl::part_id("settings.nav", 0));   // the sidebar: never under the menu
        ok(rt.model().settings.ui.menu < 0 && rt.model().settings.open,
           "clicking elsewhere in the panel closes it (and the panel stays)");
        rt.click(trig);
        ok(rt.model().settings.ui.menu >= 0, "and it opens again after that");
        rt.press_key(K::escape);
        rt.press_key(K::escape);
        if (rt.model().settings.open) rt.press_key(K::escape);
    }
    {
        // ── closing with the pointer: the tab's own × (the page has no second one) ──
        rt.press_key(K::comma, Mods{.ctrl = true});
        rt.tick();
        const bool was_open = rt.model().settings.open;
        ok(!rt.node_rect(dsl::node_id("settings.close")).has_value(), "the settings page has no close button of its own: its tab has one");
        const std::size_t at = rt.model().active();
        rt.window().move_to(rt.host().center_of(dsl::part_id("tabs", at)));   // the × shows on hover
        for (int f = 0; f < 4; ++f) rt.tick();
        rt.click(dsl::part_id("tabs", dsl::tab_part_close + at));
        rt.tick();
        ok(was_open && !rt.model().settings.open && rt.model().tab_count() == tabs0, "the settings tab's × closes it");
        if (rt.model().settings.open) rt.press_key(K::escape);
    }
    // the tab switches above slide in on frames: let them land before the next suite looks at pixels
    rt.window().drive_frames(true);
    for (int i = 0; i < 40 && rt.model().strip.switch_t < 1.0f; ++i) rt.tick();
    rt.window().drive_frames(false);
}

}  // namespace hand::cli::checks
