// hand::cli::checks — hand.vibe: every row survives save and load.

#include "suites.hpp"
#include "../../app/detail.hpp"

#include <hand/core/platform.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace hand::cli::checks {

using namespace mayag;

void config_roundtrip([[maybe_unused]] Runtime& rt, [[maybe_unused]] Vec2 size, Check& ok) {
    // ── hand.vibe: every row survives save + load ──────────────────────────
    using SE = dsl::SettingEdit;
    hand::Config a;
    a.url_launcher = "firefox";
    a.font_features = "ss01 cv05=2 -calt";
    a.font_fallback = "Symbols Nerd Font Mono, Noto Sans CJK JP";
    a.window_geometry = hand::WindowGeometry{-1460, 72, 1280.5f, 740.25f};
    const auto n = hand::setting_specs(a).size();
    for (std::size_t i = 0; i < n; ++i) (void)hand::setting_apply(a, {SE::Op::step, i, 0.0f, 2});
    const std::string path = (std::filesystem::temp_directory_path() / ("hand-test-" + std::to_string(hand::self_pid()) + ".vibe")).string();
    const bool saved = hand::config_save(a, path);
    hand::Config b;
    const std::string problems = hand::config_load(b, path);
    const bool geometry_roundtrip = b.window_geometry == a.window_geometry;
    if (b.window_geometry) b.window_geometry->x = -1660;
    const bool replaced = hand::config_save(b, path);
    hand::Config replaced_config;
    const std::string replace_problems = hand::config_load(replaced_config, path);
    std::remove(path.c_str());
    const auto sa = hand::setting_specs(a), sb = hand::setting_specs(b);
    std::string diff;
    for (std::size_t i = 0; i < n; ++i)
        if (std::fabs(sa[i].value - sb[i].value) > 1e-3f) diff += " " + sa[i].section + "." + sa[i].key;
    if (!problems.empty()) std::printf("    load problems: %s", problems.c_str());
    if (!diff.empty()) std::printf("    differs after reload:%s\n", diff.c_str());
    ok(saved && problems.empty() && diff.empty() && b.url_launcher == "firefox" && b.font_features == a.font_features &&
           b.font_fallback == a.font_fallback && geometry_roundtrip,
       "hand.vibe round-trips every setting and the hidden window geometry");
    ok(replaced && replace_problems.empty() && replaced_config.window_geometry == b.window_geometry,
       "hand.vibe replaces an existing file and keeps the remembered window bounds");
    hand::Config reset = b;
    (void)hand::setting_apply(reset, {SE::Op::reset_all, 0, 0.0f, 0});
    ok(reset.window_geometry == b.window_geometry, "resetting settings preserves the remembered window bounds");
    {   // font.ui: saved by NAME, matched to this machine's faces at start, and
        // the theme's face is that face's role (every label inherits it)
        hand::Config u;
        u.ui_fonts = {"Inter", "Geist", "Noto Sans"};
        u.ui_font = 2;
        const bool s2 = hand::config_save(u, path);
        hand::Config v;
        (void)hand::config_load(v, path);
        std::remove(path.c_str());
        v.ui_fonts = {"Noto Sans", "Inter"};   // another machine, another order
        const std::string pr = hand::resolve_font_family(v);
        ok(s2 && pr.empty() && v.ui_font == 0 && hand::ui_family_of(v) == hand::kUiRole && hand::ui_font_name(v) == "Noto Sans",
           "font.ui is kept by name and found on another machine's list");
        hand::Config w;
        ok(hand::ui_family_of(w) == mayag::FontFamily::ui, "no UI faces found: the chrome uses the stack's own UI chain");
        const auto& m = rt.model();
        ok(hand::App::theme(m).font_family == hand::ui_family_of(m.cfg) && hand::App::theme(m).font_size == m.ui_font_size,
           "the theme carries font.ui and font.ui_size to every widget");
    }
    std::printf("    fonts: %zu terminal families, %zu interface families offered\n", rt.model().cfg.fonts.size(),
                rt.model().cfg.ui_fonts.size());
    if (rt.model().fonts && rt.model().cfg.fonts.size() > 1) {   // every installed family offered, each loaded when needed
        const auto& cfg = rt.model().cfg;
        ok(cfg.ui_fonts.size() >= cfg.fonts.size(), "the interface menu offers every family installed");
        // choosing another terminal face: it is loaded (off the UI thread in a
        // window; inline here) into the terminal's role, and the cell re-measured
        const std::string want = cfg.fonts.back();
        const auto specs = hand::setting_specs(cfg);
        std::size_t row = 0;
        while (row < specs.size() && !(specs[row].section == "font" && specs[row].key == "family")) ++row;
        rt.send(hand::App::Msg{hand::App::Panel{mayag::dsl::SettingsOp{[row, n = cfg.fonts.size()](mayag::dsl::SettingsPanelState& s) {
            s.out.push_back({mayag::dsl::SettingEdit::Op::set, row, static_cast<float>(n - 1), 0});
        }}}});
        for (int i = 0; i < 4; ++i) rt.tick();
        ok(rt.model().fonts->family_name(hand::kTermRole) == want, "font.family loads the chosen family into the terminal's role");
        // the open menu's rows on screen get their faces; nothing else is loaded
        rt.send(hand::App::Msg{hand::App::ToggleSettings{}});   // the settings tab, in front
        rt.send(hand::App::Msg{hand::App::Panel{mayag::dsl::SettingsOp{[row, sp = std::make_shared<std::vector<mayag::dsl::SettingSpec>>(specs)](mayag::dsl::SettingsPanelState& s) {
            mayag::dsl::settings_ops::open_menu(s, *sp, row);
        }}}});
        for (int i = 0; i < 4; ++i) rt.tick();
        std::size_t ready = 0;
        for (const auto& p : rt.model().font_previews) ready += p.ready ? 1 : 0;
        ok(ready > 0 && ready <= hand::kPreviewRoles, "the typeface menu's rows on screen are set in their own faces");
        rt.send(hand::App::Msg{hand::App::ToggleSettings{}});
        rt.tick();
    }
    {   // two sizes: the terminal and the interface
        using E = mayag::Edit<hand::App::Model>;
        const float t0 = rt.model().font_size, u0 = rt.model().ui_font_size;
        rt.press_key(mayag::Key::equal, mayag::Mods{.ctrl = true});
        ok(rt.model().font_size > t0 && hand::App::theme(rt.model()).font_size == u0,
           "ctrl+= zooms the terminal; the interface stays");
        rt.send(hand::App::Msg{E{[](hand::App::Model& mm) { mm.cfg.ui_follows = true; }}});
        ok(hand::App::theme(rt.model()).font_size > u0, "Scale interface with terminal: the interface zooms with it");
        rt.send(hand::App::Msg{E{[](hand::App::Model& mm) { mm.cfg.ui_follows = false; }}});
        rt.press_key(mayag::Key::equal, mayag::Mods{.shift = true, .ctrl = true});
        ok(rt.model().ui_font_size > u0 && hand::App::theme(rt.model()).font_size == rt.model().ui_font_size,
           "ctrl+shift+= zooms the interface on its own");
        rt.press_key(mayag::Key::n0, mayag::Mods{.ctrl = true});
        rt.press_key(mayag::Key::n0, mayag::Mods{.shift = true, .ctrl = true});
        ok(rt.model().font_size == t0 && rt.model().ui_font_size == u0, "ctrl+0 / ctrl+shift+0 put each back");
    }
    // a broken or partial file is reported, never fatal
    const std::string bad = path + ".bad";
    { std::FILE* f = std::fopen(bad.c_str(), "w"); std::fputs("font { size 15.5  nope 3 }\ncolors { scheme \"Nord\" bold_is_bright yes }\nwindow { x -10 y 5 width 80 height 700 }\n", f); std::fclose(f); }
    hand::Config c;
    const std::string p2 = hand::config_load(c, bad);
    std::remove(bad.c_str());
    ok(c.font_size == 15.5f && hand::palette_of(c).bg == 0x2E3440 && p2.find("font.nope") != std::string::npos &&
       p2.find("bold_is_bright") != std::string::npos && p2.find("window.width") != std::string::npos && !c.window_geometry,
       "good config values apply; unknown, malformed, and unsafe geometry are reported");
    { std::FILE* f = std::fopen(bad.c_str(), "w"); std::fputs("font { size ", f); std::fclose(f); }
    hand::Config e;
    const std::string p3 = hand::config_load(e, bad);
    std::remove(bad.c_str());
    ok(!p3.empty() && e.font_size == hand::Config{}.font_size, "a syntax error keeps the defaults");
    {   // a hand.vibe from when hand had a file pane and an editor: those sections are skipped, not reported (ssh is back)
        std::FILE* f = std::fopen(bad.c_str(), "w");
        std::fputs("font { size 14.5 }\nfiles { left yes width 280 }\neditor { wrap yes }\nssh { multiplex false }\n", f);
        std::fclose(f);
    }
    hand::Config o;
    const std::string p4 = hand::config_load(o, bad);
    std::remove(bad.c_str());
    if (!p4.empty()) std::printf("    load problems: %s", p4.c_str());
    ok(p4.empty() && o.font_size == 14.5f && !o.ssh_multiplex, "an older hand.vibe's files / editor sections load without complaint; its ssh one applies");
}

}  // namespace hand::cli::checks
