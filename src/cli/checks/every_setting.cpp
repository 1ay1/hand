// hand::cli::checks — every setting, stepped through the panel, takes effect.

#include "suites.hpp"
#include "../../app/detail.hpp"   // mm_reserve, mm_open

#include <algorithm>
#include <cmath>
#include <string>

namespace hand::cli::checks {

using namespace mayag;

void every_setting([[maybe_unused]] Runtime& rt, [[maybe_unused]] Vec2 size, Check& ok) {
    // ── EVERY setting: step it through the panel, check it took effect ──
    using K = mayag::Key;
    using SE = dsl::SettingEdit;
    const auto specs = hand::setting_specs(rt.model().cfg);
    {   // the hints name the key that works on each keyboard, from one table
        bool clean = true, both = false;
        const auto mac = hand::setting_specs(rt.model().cfg, mayag::Keymap::mac), pc = hand::setting_specs(rt.model().cfg, mayag::Keymap::pc);
        for (std::size_t i = 0; i < mac.size(); ++i) {
            clean = clean && mac[i].hint.find('{') == std::string::npos && pc[i].hint.find('{') == std::string::npos;
            if (mac[i].section == "font" && mac[i].key == "size")
                both = mac[i].hint.find("\u2318 +/-") != std::string::npos && pc[i].hint.find("ctrl +/-") != std::string::npos;
        }
        ok(clean && both, "settings hints name each keyboard's key (\u2318 +/- on the Mac, ctrl +/- on the PC), from one table");
    }
    int changed = 0, total = 0;
    std::string stuck;
    for (std::size_t i = 0; i < specs.size(); ++i) {
        const auto& s = specs[i];
        if (s.kind == dsl::SettingSpec::Kind::cycle && s.options.size() < 2) continue;   // one font
        if (s.kind == dsl::SettingSpec::Kind::page) continue;   // the Theme page: no value of its own (checks::theme_editor)
        ++total;
        const hand::Config before = rt.model().cfg;
        const bool at_top = s.kind == dsl::SettingSpec::Kind::number && s.value >= s.hi;
        const int delta = (s.kind == dsl::SettingSpec::Kind::choice || s.kind == dsl::SettingSpec::Kind::cycle) ? 1 : at_top ? -3 : 3;
        rt.send(hand::App::Msg{hand::App::Panel{dsl::SettingsOp{[i, delta](dsl::SettingsPanelState& x) {
            x.out.push_back({SE::Op::step, i, 0.0f, delta});
        }}}});
        rt.tick();
        if (s.section == "font" && s.key == "antialias")
            ok(rt.model().cfg.font_antialias == 1 && rt.model().fonts->config().lcd == mayag::typo::LcdMode::rgb,
               "font.antialias reaches the glyph rasteriser (lcd-rgb: subpixel coverage)");
        const auto after = hand::setting_specs(rt.model().cfg)[i];
        if (after.value != hand::setting_specs(before)[i].value) ++changed;
        else stuck += " " + s.section + "." + s.key;
    }
    if (!stuck.empty()) std::printf("    did not change:%s\n", stuck.c_str());
    ok(changed == total, "every setting changes through the panel and reads back as modified");
    const auto& mm = rt.model();
    const hand::Config d{};
    ok(mm.cfg.font_look == 1 && mm.fonts->config().smoothing == 0.0f && !mm.fonts->config().cg_flattening,
       "font.look reaches the glyph rasteriser (freetype: no stem growth, exact curves)");
    ok(mm.font_size == mm.cfg.font_size && mm.font_size != d.font_size, "font.size reaches the grid");
    ok(mm.metrics.cell_h == std::round(mm.font_size * mm.cfg.line_height * mm.dpi) / mm.dpi, "font.line_height sets the row height");
    {   // font.cell_width widens the column from the face's own advance, on whole device pixels
        hand::Config one = mm.cfg;
        one.cell_width = 1.0f;
        const float base = mayag::dsl::term_cell_metrics(mayag::typo::StackMeasurer{*mm.fonts}, mm.font_size, one.line_height,
                                                         hand::detail::family_of(one), mm.dpi).cell_w;
        const float want = std::max(1.0f, std::round(base * mm.dpi * mm.cfg.cell_width)) / mm.dpi;
        ok(mm.cfg.cell_width != d.cell_width && std::fabs(mm.metrics.cell_w - want) <= 1.0f / mm.dpi + 1e-4f &&
               std::fabs(mm.metrics.cell_w * mm.dpi - std::round(mm.metrics.cell_w * mm.dpi)) < 1e-3f,
           "font.cell_width sets the column width, on whole device pixels");
    }
    {   // window.padding moves the grid, and the grid sits centred: past the
        // padding (and the mark gutter, left only -- the marks are drawn
        // there), the space left of column 0 equals the space right of the
        // last column, within the pixel a half-cell rounds by; and no space
        // is wasted: less than one cell left over each way
        const float gutter = mm.cfg.shell_marks ? 10.0f : 0.0f;
        const float strip = hand::detail::mm_reserve(mm.cfg);
        const float pad = mm.cfg.padding;
        const float left = mm.metrics.origin_x - gutter;
        const float right = mm.size.x - strip - (mm.metrics.origin_x + static_cast<float>(mm.metrics.fit_cols) * mm.metrics.cell_w);
        const float top = mm.metrics.origin_y;
        const float bottom = mm.size.y - (mm.metrics.origin_y + static_cast<float>(mm.metrics.fit_rows) * mm.metrics.cell_h);
        ok(left >= pad && mm.cfg.padding != d.padding, "window.padding moves the grid");
        ok(std::fabs(left - right) <= 1.0f, "the grid sits centred: the same space left and right");
        const float band = hand::detail::corner_band(mm);   // the corner buttons' band reads as top margin
        ok(top >= pad && (std::fabs(top + band - bottom) <= 1.0f || (top <= pad + 0.5f && bottom <= top + band)),
           "the grid sits centred: the same space above and below");
        ok(left + right - 2.0f * pad < mm.metrics.cell_w && top + bottom - 2.0f * pad < mm.metrics.cell_h,
           "no space wasted: under a cell left over each way");
    }
    {   // stepped once, scrollback.minimap_open is "always" (and the loop turned
        // the minimap off): on again, through the panel, the grid gives up the
        // map's whole open width -- it never covers text -- and stays centred
        const auto sp = hand::setting_specs(rt.model().cfg);
        std::size_t on = sp.size();
        for (std::size_t k = 0; k < sp.size(); ++k) if (sp[k].section == "scrollback" && sp[k].key == "minimap") on = k;
        rt.send(hand::App::Msg{hand::App::Panel{dsl::SettingsOp{[on](dsl::SettingsPanelState& x) {
            x.out.push_back({SE::Op::set, on, 1.0f, 0});
        }}}});
        for (int f = 0; f < 4; ++f) rt.tick();
        const auto& m2 = rt.model();
        const float gutter = m2.cfg.shell_marks ? 10.0f : 0.0f;
        const float strip = hand::detail::mm_reserve(m2.cfg);
        const float left = m2.metrics.origin_x - gutter;
        const float right = m2.size.x - strip - (m2.metrics.origin_x + static_cast<float>(m2.metrics.fit_cols) * m2.metrics.cell_w);
        ok(m2.cfg.minimap && m2.cfg.minimap_open == 1 && strip == hand::detail::mm_open(m2.cfg) && strip > hand::detail::mm_rest(m2.cfg) &&
               std::fabs(left - right) <= 1.0f && right >= 0.0f,
           "scrollback.minimap_open always: the grid makes room for the whole map");
    }
    ok(mm.palette.bg != hand::palette_of(d).bg, "colors.scheme recolours the terminal");
    ok(mm.tab().grid && mm.tab().grid->cursor_shape != dsl::TermCursorShape::block, "cursor.style reaches the cursor");
    ok(!mm.cfg.cursor_blink && !mm.cfg.visual_bell && mm.cfg.copy_on_select && !mm.cfg.links_need_ctrl,
       "the toggles flip");
    // reset all: back to every default
    rt.send(hand::App::Msg{hand::App::Panel{dsl::SettingsOp{[](dsl::SettingsPanelState& x) {
        x.out.push_back({SE::Op::reset_all, 0, 0.0f, 0});
    }}}});
    rt.tick();
    std::size_t mods = 0;
    for (const auto& s : hand::setting_specs(rt.model().cfg)) mods += s.modified;
    ok(mods == 0 && rt.model().font_size == d.font_size && rt.model().palette.bg == hand::palette_of(d).bg,
       "reset all restores every default, live");
    {   // the suites after this one draw in the scripted runs' reference look: set it back, through the panel
        const auto cur = hand::setting_specs(rt.model().cfg);
        const auto ref = hand::setting_specs(hand::reference_config(rt.model().cfg));
        rt.send(hand::App::Msg{hand::App::Panel{dsl::SettingsOp{[cur, ref](dsl::SettingsPanelState& x) {
            for (std::size_t i = 0; i < ref.size() && i < cur.size(); ++i)
                if (ref[i].value != cur[i].value) x.out.push_back({SE::Op::set, i, ref[i].value, 0});
        }}}});
        rt.tick();
    }
    (void)K::escape;
}

}  // namespace hand::cli::checks
