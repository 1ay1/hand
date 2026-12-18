// hand::cli::checks — colours: the theme maths, bold is bright, and the
// Theme page end to end (pick, drag, hex, rename, undo, delete, hand.vibe).

#include "suites.hpp"
#include "../../app/detail.hpp"

#include <hand/config/theme.hpp>
#include <hand/core/platform.hpp>

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>

namespace hand::cli::checks {

using namespace mayag;
namespace th = hand::theme;

void theme_editor([[maybe_unused]] Runtime& rt, [[maybe_unused]] Vec2 size, Check& ok) {
    using D = hand::App::ThemeAct::Do;
    using A = hand::App::ThemeAct;
    // ── the maths ──
    {
        bool round = true;
        for (const std::uint32_t c : {0xFF0000u, 0x00FF00u, 0x0000FFu, 0x123456u, 0xF5F5F5u, 0x808080u, 0x000000u, 0xFFFFFFu}) {
            const std::uint32_t back = th::rgb_of(th::lch_of(c));
            for (int sh : {16, 8, 0}) round = round && std::abs(static_cast<int>(back >> sh & 255) - static_cast<int>(c >> sh & 255)) <= 1;
        }
        ok(round, "Oklch round-trips sRGB to within one step per channel");
        ok(th::lch_of(0xFFFFFF).l > 0.999f && th::lch_of(0x000000).l < 0.001f && th::lch_of(0x808080).c < 0.002f,
           "white is L 1, black L 0, a grey has no chroma");
        ok(!th::in_gamut({0.5f, 0.35f, 140.0f}) && th::in_gamut(th::lch_of(0x22AA55)), "the gamut test knows sRGB's edge");
        const std::uint32_t clipped = th::rgb_of({0.7f, 0.4f, 150.0f});
        ok(std::fabs(th::lch_of(clipped).l - 0.7f) < 0.02f, "out of gamut: chroma gives way, lightness is kept");
        ok(std::fabs(th::wcag(0x000000, 0xFFFFFF) - 21.0f) < 0.01f && std::fabs(th::wcag(0x777777, 0x777777) - 1.0f) < 1e-4f,
           "WCAG 2: black on white is 21:1");
        ok(std::fabs(th::apca(0x000000, 0xFFFFFF) - 106.04f) < 0.5f && std::fabs(th::apca(0xFFFFFF, 0x000000) + 107.88f) < 0.5f,
           "APCA: black on white Lc 106, white on black Lc -108");
        hand::Palette p;
        p.bg = 0x1E1E2E; p.fg = 0x45475A; p.ansi[4] = 0x202A50;
        const auto f = th::fix_contrast(p);
        ok(th::wcag(f.fg, f.bg) >= 4.5f && th::wcag(f.ansi[4], f.bg) >= 3.0f &&
               std::fabs(th::lch_of(f.ansi[4]).h - th::lch_of(p.ansi[4]).h) < 6.0f,
           "fix contrast lifts text to 4.5:1 and colours to 3:1, hue kept");
        const auto b = th::brights_from_normals(p);
        ok(th::lch_of(b.ansi[9]).l > th::lch_of(p.ansi[1]).l, "brights from normals: a step further from a dark paper");
    }
    // ── bold is bright: the 8 ANSI colours take their twins; named colours stay ──
    {
        const hand::Palette pal = hand::palette_of(hand::reference_config());
        hand::Term t{20, 3, pal};
        (void)t.feed("\x1b[1;31mA\x1b[0;1;38;5;1mB\x1b[0;1;38;2;1;2;3mC\x1b[0;1mD\x1b[0m");
        auto g = t.snapshot();
        const auto& r = g.lines[0].cells;
        ok(r[0].fg == pal.ansi[9] && r[1].fg == pal.ansi[9] && r[2].fg == 0x010203 && r[3].default_fg,
           "bold red is bright red (SGR 31 and 38;5;1); a true colour and the default stay as named");
        t.set_bold_is_bright(false);
        g = t.snapshot();
        ok(g.lines[0].cells[0].fg == pal.ansi[1], "bold is bright off: bold red stays red");
    }
    // ── a program's own colours over the scheme, and the way back to it ──
    {
        const hand::Palette pal = hand::palette_of(hand::reference_config());
        hand::Term t{20, 3, pal};
        ok(!t.overrides().any(), "a fresh terminal draws the scheme as it is");
        (void)t.feed("\x1b]11;#102030\x07\x1b]10;rgb:ff/ee/dd\x07\x1b]12;#00ff00\x07");
        auto o = t.overrides();
        ok(o.bg == 0x102030u && o.fg == 0xFFEEDDu && o.cursor == 0x00FF00u, "OSC 10 / 11 / 12 set the text, paper and cursor the view draws");
        (void)t.feed("\x1b]110\x07\x1b]111\x07\x1b]112\x07");
        ok(!t.overrides().any(), "OSC 110 / 111 / 112 give them back to the scheme");
        (void)t.feed("\x1b[?5h");
        ok(t.overrides().reverse, "DECSCNM (?5) reverses the screen");
        (void)t.feed("\x1b]4;1;#00ff00\x07\x1b" "c\x1b[31mR");
        const auto g = t.snapshot();
        ok(g.lines[0].cells[0].fg == pal.ansi[1] && !t.overrides().any(),
           "a reset (RIS) restores the scheme's colours, not the engine's built-in ones");
        (void)t.feed("\x1b]4;1;#00ff00\x07\x1b]104\x07\x1b[31mS");
        ok(t.snapshot().lines[0].cells[1].fg == pal.ansi[1], "OSC 104 restores the scheme's red");
    }
    // ── a theme written by hand (the README's example) loads ──
    {
        const std::string text = R"(colors {
  scheme "Night Owl Mine"
}
themes {
  "Night Owl Mine" {
    base "Night Owl"
    foreground "#d6deeb"
    background "#011627"
    cursor "#80a4c2"
    cursor_text auto
    selection "#1d3b53"
    selection_text auto
    palette ["#011627" "#ef5350" "#22da6e" "#c5e478" "#82aaff" "#c792ea" "#21c7a8" "#ffffff"
             "#575656" "#ef5350" "#22da6e" "#ffeb95" "#82aaff" "#c792ea" "#7fdbca" "#ffffff"]
  }
}
)";
        const std::string path = (std::filesystem::temp_directory_path() / ("hand-readme-" + std::to_string(hand::self_pid()) + ".vibe")).string();
        { std::FILE* f = std::fopen(path.c_str(), "wb"); if (f) { std::fwrite(text.data(), 1, text.size(), f); std::fclose(f); } }
        hand::Config c;
        const std::string problems = hand::config_load(c, path);
        std::filesystem::remove(path);
        const hand::Palette p = hand::palette_of(c);
        if (!problems.empty()) std::printf("    load problems: %s", problems.c_str());
        ok(problems.empty() && hand::theme_in_use(c) && p.bg == 0x011627 && p.ansi[14] == 0x7FDBCA && p.cursor_text == hand::kNoColor &&
               p.selection_fg == hand::kNoColor && !p.light,
           "the README's hand-written theme loads, and is the scheme in use");
    }
    // ── the Theme page ──
    {
        const auto specs = hand::setting_specs(rt.model().cfg);
        std::size_t at = 0;
        while (at < specs.size() && specs[at].kind != dsl::SettingSpec::Kind::page) ++at;
        ok(at < specs.size() && specs[at].page == "Theme", "the settings have a Theme page");
        if (!rt.model().settings.open) rt.send(hand::App::Msg{hand::App::ToggleSettings{}});
        rt.send(hand::App::Msg{Edit<hand::App::Model>{[at](hand::App::Model& m) { m.settings.ui.selected = static_cast<int>(at); }}});
        rt.tick();
        ok(hand::detail::theme_page(rt.model()) && rt.node_rect(dsl::node_id("theme.plane")).has_value(),
           "it shows: the picker is on screen");
        const std::size_t themes0 = rt.model().cfg.themes.size();
        const std::string base{hand::preset_name(hand::scheme_in_use(rt.model().cfg))};
        const auto red0 = rt.model().palette.ansi[1];
        rt.press_key(Key::right);   // from the paper to the foreground
        ok(rt.model().settings.theme.slot == th::kFg, "→ moves to the next colour");
        rt.send(hand::App::Msg{A{.what = D::pick, .slot = 1}});
        rt.send(hand::App::Msg{A{.what = D::lch, .l = 0.55f, .c = 0.2f, .h = 25.0f, .held = true}});
        rt.send(hand::App::Msg{A{.what = D::lch, .l = 0.6f, .c = 0.2f, .h = 25.0f, .held = true}});
        rt.send(hand::App::Msg{A{.what = D::release}});
        rt.tick();
        const auto& m = rt.model();
        const hand::UserTheme* mine = hand::theme_in_use(m.cfg);
        ok(mine && m.cfg.themes.size() == themes0 + 1 && mine->name == base + " (edited)" && mine->base == base,
           "editing a catalogue scheme makes a theme of your own from it");
        ok(m.palette.ansi[1] != red0 && m.palette.ansi[1] == th::rgb_of({0.6f, 0.2f, 25.0f}), "the drag sets the colour");
        ok(m.settings.theme.undo.size() == 1, "a whole drag is one undo step");
        {   // the terminals are in it: a red cell now draws the new red
            hand::Term& term = *rt.model().tab().term;
            (void)term.feed("\x1b[31mR\x1b[0m");
            const auto g = term.snapshot();
            bool found = false;
            for (const auto& row : g.lines) for (const auto& c : row.cells) found = found || (c.text == "R" && c.fg == m.palette.ansi[1]);
            ok(found, "every terminal draws with the edited colour, live");
        }
        rt.type("#");
        rt.type("12abef");
        ok(rt.model().palette.ansi[1] == 0x12ABEF, "# and six hex digits set the colour as typed");
        rt.press_key(Key::escape);
        ok(rt.model().settings.theme.field == hand::ThemeEditor::Field::none && rt.model().settings.open, "esc leaves the field, not the settings");
        rt.press_key(Key::z, Mods{.ctrl = true});
        ok(rt.model().palette.ansi[1] == th::rgb_of({0.6f, 0.2f, 25.0f}), "ctrl+z undoes the hex");
        rt.press_key(Key::z, Mods{.shift = true, .ctrl = true});
        ok(rt.model().palette.ansi[1] == 0x12ABEF, "ctrl+shift+z redoes it");
        rt.send(hand::App::Msg{A{.what = D::field, .slot = 2}});
        rt.send(hand::App::Msg{A{.what = D::erase}});
        for (std::size_t i = 0; i < 60; ++i) rt.send(hand::App::Msg{A{.what = D::erase}});
        rt.type("Night Owl");
        rt.press_key(Key::enter);
        ok(hand::theme_in_use(rt.model().cfg) && hand::theme_in_use(rt.model().cfg)->name.starts_with("Night Owl"),
           "the name field renames the theme (a catalogue name gets a number)");
        rt.send(hand::App::Msg{A{.what = D::revert_slot, .slot = 1}});
        ok(rt.model().palette.ansi[1] == red0, "reset colour: back to the base scheme's");
        rt.send(hand::App::Msg{A{.what = D::pick, .slot = th::kCursorText}});
        rt.send(hand::App::Msg{A{.what = D::set, .slot = th::kCursorText, .rgb = 0x00FF00}});
        ok(rt.model().palette.cursor_text == 0x00FF00, "cursor text takes a colour of its own");
        rt.send(hand::App::Msg{A{.what = D::follow, .slot = th::kCursorText}});
        ok(rt.model().palette.cursor_text == hand::kNoColor, "and follows the paper again");
        {   // hand.vibe: the theme and its pick survive save and load
            hand::Config a = rt.model().cfg;
            th::slot_put(hand::theme_in_use(a)->pal, th::kSelectionText, 0x000000);   // black: a real colour, not "unset"
            const std::string path = (std::filesystem::temp_directory_path() / ("hand-theme-" + std::to_string(hand::self_pid()) + ".vibe")).string();
            const bool saved = hand::config_save(a, path);
            hand::Config b;
            const std::string problems = hand::config_load(b, path);
            std::filesystem::remove(path);
            if (!problems.empty()) std::printf("    load problems: %s", problems.c_str());
            ok(saved && problems.empty() && b.themes == a.themes && hand::palette_of(b) == hand::palette_of(a),
               "hand.vibe keeps the theme, every colour (black too), and that it is in use");
        }
        const std::size_t n = rt.model().cfg.themes.size();
        rt.send(hand::App::Msg{A{.what = D::duplicate}});
        ok(rt.model().cfg.themes.size() == n + 1 && hand::theme_in_use(rt.model().cfg) == &rt.model().cfg.themes.back(),
           "duplicate: a copy, picked");
        rt.send(hand::App::Msg{A{.what = D::remove}});   // the copy: its base scheme comes back
        ok(hand::theme_in_use(rt.model().cfg) == nullptr && rt.model().cfg.themes.size() == n, "deleting the copy picks its base");
        rt.send(hand::App::Msg{Edit<hand::App::Model>{[](hand::App::Model& m) {   // the renamed one, picked again
            m.cfg.scheme = static_cast<int>(hand::preset_count() + m.cfg.themes.size() - 1);
        }}});
        rt.send(hand::App::Msg{A{.what = D::remove}});
        ok(rt.model().cfg.themes.size() == themes0 && std::string{hand::preset_name(hand::scheme_in_use(rt.model().cfg))} == base &&
               rt.model().palette == hand::preset_palette(hand::scheme_in_use(rt.model().cfg)),
           "delete: the theme goes, its base scheme comes back");
        rt.send(hand::App::Msg{hand::App::ToggleSettings{}});
        rt.tick();
    }
}

}  // namespace hand::cli::checks
