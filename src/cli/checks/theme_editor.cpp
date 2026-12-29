// hand::cli::checks — colours: the theme maths, bold is bright, and the
// Theme page end to end (pick, drag, hex, rename, undo, delete, hand.vibe).

#include "suites.hpp"
#include "../../app/detail.hpp"

#include <hand/config/schemes_gen.hpp>
#include <hand/config/theme.hpp>
#include <hand/core/platform.hpp>

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <set>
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
        const std::uint32_t clipped = th::rgb_of(th::Lch{0.7f, 0.4f, 150.0f});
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
    // ── a program's grounds are what it named: black and bright black are the scheme's, never rewritten ──
    {
        hand::Palette pal = hand::palette_of(hand::reference_config());
        pal.bg = 0x21252B; pal.fg = 0xABB2BF; pal.ansi[0] = 0xA9A19F; pal.ansi[8] = 0x7F848E;
        hand::Term t{20, 3, pal};
        (void)t.feed("\x1b[40mA\x1b[48;5;0mB\x1b[100mC\x1b[48;5;8mD\x1b[0;90mE\x1b[0;48;2;0;0;0mF\x1b[0m");
        const auto g = t.snapshot();
        const auto& r = g.lines[0].cells;
        ok(!r[0].default_bg && r[0].bg == pal.ansi[0] && r[1].bg == pal.ansi[0] && r[2].bg == pal.ansi[8] && r[3].bg == pal.ansi[8] &&
               r[4].fg == pal.ansi[8] && r[5].bg == 0,
           "SGR 40 / 48;5;0 draw the scheme's black, SGR 100 / 48;5;8 its bright black, an exact #000 as named");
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
    // ── a scheme pasted from another terminal ──
    {
        const auto is = [](const std::optional<th::Imported>& x, std::uint32_t bg, std::uint32_t fg, std::uint32_t red, std::uint32_t bright_blue) {
            return x && x->pal.bg == bg && x->pal.fg == fg && x->pal.ansi[1] == red && x->pal.ansi[12] == bright_blue;
        };
        const auto kitty = th::parse_scheme("## name: Tokyo Night\n# a comment #ffffff\nforeground #c0caf5\nbackground #1a1b26\n"
                                            "selection_background #283457\nselection_foreground none\ncursor #c0caf5\nurl_color #73daca\n"
                                            "color0 #15161e\ncolor1 #f7768e\ncolor2 #9ece6a\ncolor3 #e0af68\ncolor4 #7aa2f7\ncolor5 #bb9af7\n"
                                            "color6 #7dcfff\ncolor7 #a9b1d6\ncolor8 #414868\ncolor12 #7aa2f7\n");
        ok(is(kitty, 0x1a1b26, 0xc0caf5, 0xf7768e, 0x7aa2f7) && kitty->name == "Tokyo Night" && kitty->format == "kitty" &&
               kitty->pal.selection == 0x283457 && kitty->pal.selection_fg == hand::kNoColor && kitty->pal.ansi[9] == 0xf7768e,
           "kitty: colours, its name, a missing bright from its normal");
        const auto ghostty = th::parse_scheme("palette = 0=#45475a\npalette = 1=#f38ba8\npalette = 2=#a6e3a1\npalette = 3=#f9e2af\n"
                                              "palette = 4=#89b4fa\npalette = 5=#f5c2e7\npalette = 6=#94e2d5\npalette = 7=#bac2de\n"
                                              "palette = 12=#89b4fa\nbackground = 1e1e2e\nforeground = cdd6f4\ncursor-color = f5e0dc\n"
                                              "selection-background = 585b70\n");
        ok(is(ghostty, 0x1e1e2e, 0xcdd6f4, 0xf38ba8, 0x89b4fa) && ghostty->pal.cursor == 0xf5e0dc && ghostty->format == "Ghostty",
           "Ghostty: palette = N=#.., bare hex");
        const auto alacritty = th::parse_scheme("[colors.primary]\nbackground = '#24273a'\nforeground = '#cad3f5'\n"
                                                "[colors.hints.start]\nforeground = '#000000'\nbackground = '#eed49f'\n"
                                                "[colors.normal]\nblack = '#494d64'\nred = '#ed8796'\ngreen = '#a6da95'\nyellow = '#eed49f'\n"
                                                "blue = '#8aadf4'\nmagenta = '#f5bde6'\ncyan = '#8bd5ca'\nwhite = '#b8c0e0'\n"
                                                "[colors.bright]\nblue = '#8aadf4'\n[colors.dim]\nred = '#111111'\n"
                                                "[colors.cursor]\ntext = '#24273a'\ncursor = '#f4dbd6'\n");
        ok(is(alacritty, 0x24273a, 0xcad3f5, 0xed8796, 0x8aadf4) && alacritty->pal.cursor == 0xf4dbd6 && alacritty->pal.cursor_text == 0x24273a,
           "Alacritty TOML: sections; hints and dim colours left alone");
        const auto yaml = th::parse_scheme("colors:\n  primary:\n    background: '0x002b36'\n    foreground: '0x839496'\n"
                                           "  normal:\n    black: '0x073642'\n    red: '0xdc322f'\n    green: '0x859900'\n    yellow: '0xb58900'\n"
                                           "    blue: '0x268bd2'\n    magenta: '0xd33682'\n    cyan: '0x2aa198'\n    white: '0xeee8d5'\n"
                                           "  bright:\n    blue: '0x839496'\n");
        ok(is(yaml, 0x002b36, 0x839496, 0xdc322f, 0x839496), "Alacritty YAML: nested mappings, 0x colours");
        const auto wt = th::parse_scheme("{\n  \"name\": \"Campbell\",\n  \"background\": \"#0C0C0C\",\n  \"foreground\": \"#CCCCCC\",\n"
                                         "  \"black\": \"#0C0C0C\",\n  \"red\": \"#C50F1F\",\n  \"green\": \"#13A10E\",\n  \"yellow\": \"#C19C00\",\n"
                                         "  \"blue\": \"#0037DA\",\n  \"purple\": \"#881798\",\n  \"cyan\": \"#3A96DD\",\n  \"white\": \"#CCCCCC\",\n"
                                         "  \"brightBlack\": \"#767676\",\n  \"brightBlue\": \"#3B78FF\",\n  \"cursorColor\": \"#FFFFFF\",\n"
                                         "  \"selectionBackground\": \"#FFFFFF\"\n}\n");
        ok(is(wt, 0x0C0C0C, 0xCCCCCC, 0xC50F1F, 0x3B78FF) && wt->name == "Campbell" && wt->pal.ansi[5] == 0x881798 && wt->format == "Windows Terminal",
           "Windows Terminal JSON: purple is magenta, its name");
        const auto xres = th::parse_scheme("! Xresources\n*.foreground: #c5c8c6\n*.background: #1d1f21\n*.cursorColor: #c5c8c6\n"
                                           "*.color0: #1d1f21\n*.color1: #cc6666\n*.color2: #b5bd68\n*.color3: #f0c674\nURxvt*color4: #81a2be\n"
                                           "*.color5: #b294bb\n*.color6: #8abeb7\n*.color7: #c5c8c6\n*.color12: #81a2be\n");
        ok(is(xres, 0x1d1f21, 0xc5c8c6, 0xcc6666, 0x81a2be) && xres->format == "Xresources", "Xresources: *.colorN and class*colorN");
        std::string b16 = "scheme: \"Ocean\"\n";
        static constexpr const char* kBases[16] = {"2b303b", "343d46", "4f5b66", "65737e", "a7adba", "c0c5ce", "dfe1e8", "eff1f5",
                                                   "bf616a", "d08770", "ebcb8b", "a3be8c", "96b5b4", "8fa1b3", "b48ead", "ab7967"};
        for (int i = 0; i < 16; ++i) { char l[40]; std::snprintf(l, sizeof l, "base%02X: \"%s\"\n", i, kBases[i]); b16 += l; }
        const auto base16 = th::parse_scheme(b16);
        ok(is(base16, 0x2b303b, 0xc0c5ce, 0xbf616a, 0x8fa1b3) && base16->name == "Ocean" && base16->format == "base16" &&
               base16->pal.ansi[2] == 0xa3be8c && base16->pal.selection == 0x4f5b66,
           "base16: the bases on base16-shell's slots");
        std::string plist = "<?xml version=\"1.0\"?>\n<plist version=\"1.0\">\n<dict>\n";
        const auto entry = [&](const char* key, double r, double g, double b) {
            char e[400];
            std::snprintf(e, sizeof e, "\t<key>%s</key>\n\t<dict>\n\t\t<key>Alpha Component</key>\n\t\t<real>1</real>\n\t\t<key>Blue Component</key>\n"
                          "\t\t<real>%.6f</real>\n\t\t<key>Green Component</key>\n\t\t<real>%.6f</real>\n\t\t<key>Red Component</key>\n\t\t<real>%.6f</real>\n\t</dict>\n",
                          key, b, g, r);
            plist += e;
        };
        for (int i = 0; i < 16; ++i) { char k[24]; std::snprintf(k, sizeof k, "Ansi %d Color", i); entry(k, i == 1 ? 1.0 : 0.1, 0.2, i == 12 ? 1.0 : 0.3); }
        entry("Background Color", 0.0, 0.0, 0.0);
        entry("Foreground Color", 1.0, 1.0, 1.0);
        entry("Selected Text Color", 1.0, 0.0, 0.0);
        plist += "</dict>\n</plist>\n";
        const auto iterm = th::parse_scheme(plist);
        ok(is(iterm, 0x000000, 0xFFFFFF, 0xFF334D, 0x1A33FF) && iterm->pal.selection_fg == 0xFF0000 && iterm->format == "iTerm2",
           "iTerm2 .itermcolors: each colour a dict of components");
        ok(!th::parse_scheme("hello world\nls -la\n") && !th::parse_scheme("background #000000\nforeground #ffffff\n"),
           "no scheme: prose, or too few colours, is not imported");
        // out and back: Copy's text reads back as the same palette
        hand::Palette p = hand::preset_palette(static_cast<std::size_t>(hand::preset_find("Dracula")));
        p.cursor_text = 0x123456;
        const auto back = th::parse_scheme(th::to_vibe("My \"Dracula\"", "Dracula", p));
        ok(back && back->pal == p && back->format == "hand.vibe" && back->name == "My \"Dracula\"",
           "Copy's hand.vibe block pastes back to the same colours and name");
    }
    // ── light or dark: what nvim / helix ask (CSI ? 996 n) and are told (mode 2031) ──
    {
        hand::Palette dark = hand::palette_of(hand::reference_config());
        dark.bg = 0x101418; dark.fg = 0xE0E0E0;
        hand::Palette light = dark;
        light.bg = 0xFAF8F0; light.fg = 0x303030;
        hand::Term t{20, 3, dark};
        ok(t.feed("\x1b[?996n").reply == "\x1b[?997;1n", "996 on a dark scheme: dark");
        ok(t.set_palette(light).empty(), "no notice for a program that did not ask");
        ok(t.feed("\x1b[?996n").reply == "\x1b[?997;2n", "996 on a light scheme: light");
        (void)t.feed("\x1b[?2031h");
        ok(t.set_palette(dark) == "\x1b[?997;1n", "2031: going dark is announced");
        ok(t.set_palette(dark).empty(), "2031: the same scheme again is no news");
        hand::Palette dusk = dark;
        dusk.bg = 0x1A1B26;
        ok(t.set_palette(dusk) == "\x1b[?997;1n", "2031: another dark scheme is announced (programs re-read the colours)");
        ok(t.set_palette(light) == "\x1b[?997;2n", "2031: going light is announced");
    }
    // ── a theme written by hand (the README's example) loads ──
    const auto load_text = [](const std::string& text, hand::Config& c) {
        const std::string path = (std::filesystem::temp_directory_path() / ("hand-themes-" + std::to_string(hand::self_pid()) + ".vibe")).string();
        { std::FILE* f = std::fopen(path.c_str(), "wb"); if (f) { std::fwrite(text.data(), 1, text.size(), f); std::fclose(f); } }
        const std::string problems = hand::config_load(c, path);
        std::filesystem::remove(path);
        return problems;
    };
    {
        hand::Config c;
        const std::string problems = load_text(R"(colors {
  scheme "Night Owl Mine"
}
themes {
  "Night Owl Mine" {
    base "Night Owl"
    background "#011627"
    selection "#1d3b53"
    bright_cyan "#7fdbca"
  }
}
)", c);
        const hand::Palette p = hand::palette_of(c);
        const hand::Palette owl = hand::preset_palette(static_cast<std::size_t>(hand::preset_find("Night Owl")));
        if (!problems.empty()) std::printf("    load problems: %s", problems.c_str());
        ok(problems.empty() && hand::theme_in_use(c) && p.bg == 0x011627 && p.ansi[14] == 0x7FDBCA && p.selection == 0x1D3B53 &&
               p.ansi[1] == owl.ansi[1] && p.fg == owl.fg && !p.light,
           "the README's theme loads: its own colours over Night Owl's, by name");
    }
    // ── a theme is its base plus what you changed ──
    {
        // a copy an older hand saved whole: Aztec Sunset with the black and bright black that hand moved toward
        // the paper (presets::stale), and one red of its own
        const int az = hand::preset_find("Aztec Sunset");
        std::uint32_t was0 = 0, was8 = 0;
        for (const auto& st : hand::presets::stale) {
            if (st.preset != az) continue;
            if (st.slot == 0) was0 = st.was;
            if (st.slot == 8) was8 = st.was;
        }
        char pal_line[320];
        std::snprintf(pal_line, sizeof pal_line,
                      "    palette [\"#%06x\" \"#ff0000\" \"#67c894\" \"#e9bd59\" \"#72c6c2\" \"#e778a8\" \"#65d5d0\" \"#ffe6c7\"\n"
                      "             \"#%06x\" \"#ff986d\" \"#86d7a8\" \"#ffd071\" \"#8bd8d2\" \"#f194bd\" \"#89e2dc\" \"#fff4df\"]\n",
                      static_cast<unsigned>(was0), static_cast<unsigned>(was8));
        hand::Config c;
        const std::string problems = load_text(std::string{"themes {\n  \"Old copy\" {\n    base \"Aztec Sunset\"\n    foreground \"#ffe6c7\"\n"
                                                           "    background \"#1b0c18\"\n"} + pal_line + "  }\n}\n", c);
        const hand::Palette aztec = hand::preset_palette(static_cast<std::size_t>(az));
        const hand::UserTheme* t = c.themes.empty() ? nullptr : &c.themes[0];
        ok(was0 != 0 && was8 != 0 && problems.empty() && t && t->pal.ansi[0] == aztec.ansi[0] && t->pal.ansi[8] == aztec.ansi[8] &&
               t->pal.ansi[1] == 0xFF0000,
           "an old full copy: the black and bright black an older hand shipped follow the catalogue again, your red stays");
        ok(aztec.ansi[0] == 0xA9A19F && aztec.ansi[8] == 0xC0B4B0,
           "the catalogue is upstream's: Aztec Sunset's black and bright black exactly as its author set them");
        // saved again: only what differs from the base
        const std::string path = (std::filesystem::temp_directory_path() / ("hand-diff-" + std::to_string(hand::self_pid()) + ".vibe")).string();
        const bool saved = hand::config_save(c, path);
        std::string text;
        { std::FILE* f = std::fopen(path.c_str(), "rb"); if (f) { char b[4096]; std::size_t n; while ((n = std::fread(b, 1, sizeof b, f)) > 0) text.append(b, n); std::fclose(f); } }
        hand::Config back;
        (void)hand::config_load(back, path);
        std::filesystem::remove(path);
        const auto at = text.find("\"Old copy\"");
        const std::string block = at == std::string::npos ? std::string{} : text.substr(at, text.find('}', at) - at);
        ok(saved && block.find("red \"#ff0000\"") != std::string::npos && block.find("palette") == std::string::npos &&
               block.find("black") == std::string::npos && block.find("background") == std::string::npos,
           "saved: the base and your red, nothing else (the rest follows the catalogue)");
        ok(!back.themes.empty() && back.themes[0].pal == c.themes[0].pal, "and it loads back the same");
    }
    {
        // a whole copy Randomize made (no catalogue colour to match): every colour as saved
        hand::Config c;
        const std::string problems = load_text(R"(themes {
  "Rolled" {
    base "Aztec Sunset"
    foreground "#e4eced"
    background "#0c1415"
    palette ["#212c2d" "#ff7f7a" "#5bba58" "#dfbb07" "#64a2ff" "#e27cd2" "#00b6c6" "#b5c0c1"
             "#707d7e" "#ffa6a0" "#66d463" "#f9d100" "#8bb9ff" "#ff8ded" "#00cfe1" "#edf3f3"]
  }
  "Keyed" {
    base "Aztec Sunset"
    bright_black "#707d7e"
  }
}
)", c);
        const bool two = problems.empty() && c.themes.size() == 2;
        ok(two && c.themes[0].pal.ansi[8] == 0x707D7E && c.themes[0].pal.ansi[0] == 0x212C2D && c.themes[0].pal.ansi[1] == 0xFF7F7A,
           "a whole copy of colours of its own loads as saved");
        ok(two && c.themes[1].pal.ansi[8] == 0x707D7E, "a bright_black set by key is the user's: left as set");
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
        ok(hand::detail::theme_page(rt.model()) && rt.node_rect(dsl::node_id("theme.area")).has_value(),
           "it shows: the picker is on screen");
        const std::size_t themes0 = rt.model().cfg.themes.size();
        const std::string base{hand::preset_name(hand::scheme_in_use(rt.model().cfg))};
        const auto red0 = rt.model().palette.ansi[1];
        rt.press_key(Key::right);   // from the paper to the foreground
        ok(rt.model().settings.theme.slot == th::kFg, "→ moves to the next colour");
        rt.send(hand::App::Msg{A{.what = D::pick, .slot = 1}});
        rt.send(hand::App::Msg{A{.what = D::hsv, .h = 25.0f, .s = 0.8f, .v = 0.7f, .held = true}});
        rt.send(hand::App::Msg{A{.what = D::hsv, .h = 25.0f, .s = 0.8f, .v = 0.75f, .held = true}});
        rt.send(hand::App::Msg{A{.what = D::release}});
        rt.tick();
        const std::uint32_t dragged = th::rgb_of(th::Hsv{25.0f, 0.8f, 0.75f});
        const auto& m = rt.model();
        const hand::UserTheme* mine = hand::theme_in_use(m.cfg);
        ok(mine && m.cfg.themes.size() == themes0 + 1 && mine->name == base + " (edited)" && mine->base == base,
           "editing a catalogue scheme makes a theme of your own from it");
        ok(m.palette.ansi[1] != red0 && m.palette.ansi[1] == dragged && rt.node_rect(dsl::node_id("theme.area")).has_value(),
           "a drag on the square sets the colour");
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
        ok(rt.model().palette.ansi[1] == dragged, "ctrl+z undoes the hex");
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
        {   // the picker from the keyboard: hue, value, saturation; the run is one undo step
            rt.send(hand::App::Msg{A{.what = D::pick, .slot = 4}});
            const auto& ed = rt.model().settings.theme;
            const float h0 = ed.h, v0 = ed.v, s0 = ed.s;
            const std::size_t u0 = ed.undo.size();
            const auto blue0 = rt.model().palette.ansi[4];
            for (int i = 0; i < 3; ++i) rt.press_key(Key::right, Mods{.shift = true});
            rt.press_key(Key::down, Mods{.shift = true});
            rt.press_key(Key::left, Mods{.alt = true});
            ok(std::abs(ed.h - std::fmod(h0 + 6.0f, 360.0f)) < 0.01f && std::abs(ed.v - (v0 - 0.01f)) < 0.001f &&
                   std::abs(ed.s - std::max(s0 - 0.01f, 0.0f)) < 0.001f && rt.model().palette.ansi[4] != blue0 && ed.slot == 4,
               "shift+arrows turn the hue and value, alt+arrows the saturation");
            ok(ed.undo.size() == u0 + 1, "a run of nudges is one undo step");
            rt.press_key(Key::z, Mods{.ctrl = true});
            ok(rt.model().palette.ansi[4] == blue0, "and one ctrl+z takes it back");
        }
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
        {   // a scheme pasted in becomes a theme of one's own, in use
            const int s0 = rt.model().cfg.scheme;
            const hand::Palette nord = hand::preset_palette(static_cast<std::size_t>(hand::preset_find("Nord")));
            rt.send(hand::App::Msg{A{.what = D::import, .text = th::to_vibe("Pasted", "", nord)}});
            const hand::UserTheme* t = hand::theme_in_use(rt.model().cfg);
            ok(t && t->name == "Pasted" && rt.model().palette == nord && rt.model().toast.card.has_value(),
               "paste a scheme: it becomes a theme of your own, in use, and says what it read");
            rt.send(hand::App::Msg{A{.what = D::import, .text = "not a scheme"}});
            ok(hand::theme_in_use(rt.model().cfg) == t && rt.model().toast.card && rt.model().toast.card->kind == mayag::dsl::Toast::Kind::error,
               "and text that is no scheme changes nothing, and says so");
            rt.send(hand::App::Msg{A{.what = D::remove}});
            {   // a new scheme in a click: readable, on the side asked, a theme of its own, named, undoable
                const auto readable = [](const hand::Palette& g) {
                    bool ok_ = th::wcag(g.fg, g.bg) >= 4.5f && th::wcag(g.ansi[8], g.bg) >= 1.7f && th::wcag(g.ansi[0], g.bg) >= 1.12f;
                    for (int i : {1, 2, 3, 4, 5, 6, 9, 10, 11, 12, 13, 14}) ok_ = ok_ && th::wcag(g.ansi[i], g.bg) >= 2.99f;
                    return ok_;
                };
                const std::size_t n0 = rt.model().cfg.themes.size();
                rt.send(hand::App::Msg{A{.what = D::randomize, .slot = 0}});
                const hand::UserTheme* rolled = hand::theme_in_use(rt.model().cfg);
                const hand::Palette first = rt.model().palette;
                ok(rolled && !first.light && readable(first) && rolled->name == rt.model().settings.theme.generated && rt.model().cfg.themes.size() == n0 + 1,
                   "Randomize: a readable dark scheme, a theme of its own with a name of its own");
                rt.press_key(Key::r, Mods{.ctrl = true});
                const hand::UserTheme* t2 = hand::theme_in_use(rt.model().cfg);
                ok(t2 && !(rt.model().palette == first) && !rt.model().palette.light && rt.model().cfg.themes.size() == n0 + 1 &&
                       t2->name == rt.model().settings.theme.generated,
                   "ctrl+r again: another, in the same theme (renamed with it)");
                rt.press_key(Key::z, Mods{.ctrl = true});
                ok(rt.model().palette == first, "ctrl+z: the one before");
                rt.send(hand::App::Msg{A{.what = D::randomize, .slot = 1}});
                ok(rt.model().palette.light && readable(rt.model().palette), "light: a readable light scheme");
                rt.send(hand::App::Msg{A{.what = D::pick, .slot = 4}});
                const float blue_h = th::lch_of(rt.model().palette.ansi[4]).h;
                rt.send(hand::App::Msg{A{.what = D::from_colour}});
                const float paper_h = th::lch_of(rt.model().palette.bg).h;
                const float dh = std::abs(std::fmod(paper_h - blue_h + 540.0f, 360.0f) - 180.0f);
                ok(dh < 25.0f && readable(rt.model().palette), "from this colour: the paper takes its hue");
                int bad = 0, named = 0, total = 0, close = 0;
                std::set<std::string> names;
                for (const bool lit : {false, true})
                    for (int mood = 0; mood < static_cast<int>(th::mood_count(lit)); ++mood)
                        for (std::uint64_t seed = 1; seed <= 60; ++seed, ++total) {
                            const auto g = th::generate(seed * 0x9E3779B97F4A7C15ull, lit, std::nullopt, mood);
                            names.insert(g.name);
                            {   // the six stay apart: no two read as one colour
                                float gap = 9.0f;
                                for (int i = 1; i <= 6; ++i)
                                    for (int j = i + 1; j <= 6; ++j) {
                                        const th::Lch a = th::lch_of(g.pal.ansi[i]), b = th::lch_of(g.pal.ansi[j]);
                                        const float ax = a.c * std::cos(a.h * 0.0174533f), ay = a.c * std::sin(a.h * 0.0174533f);
                                        const float bx = b.c * std::cos(b.h * 0.0174533f), by = b.c * std::sin(b.h * 0.0174533f);
                                        gap = std::min(gap, std::hypot(a.l - b.l, ax - bx, ay - by));
                                    }
                                if (gap < 0.035f && ++close <= 3) std::printf("    (%s: two of the six %.3f apart)\n", g.name.c_str(), gap);
                            }
                            const float k0 = th::wcag(g.pal.ansi[0], g.pal.bg), k8 = th::wcag(g.pal.ansi[8], g.pal.bg);
                            if (!readable(g.pal) || g.pal.light != lit || g.name.empty() || (!lit && (k0 > 1.5f || k8 < 2.4f || k8 > 3.3f))) {
                                if (++bad <= 3) std::printf("    (%s, %s, seed %llu: fg %.2f, black %.2f, bright black %.2f)\n", g.name.c_str(), lit ? "light" : "dark",
                                                            static_cast<unsigned long long>(seed), th::wcag(g.pal.fg, g.pal.bg), k0, k8);
                            }
                            if (hand::preset_find(g.name) >= 0) ++named;
                        }
                ok(bad == 0, std::to_string(total) + " generated schemes, every mood, every one readable, on its side; dark: black a step off the paper, bright black dim text");
                ok(named == 0, "...and none named like a catalogue scheme");
                ok(close == 0, "...the six never two of a colour");
                ok(names.size() * 2 > static_cast<std::size_t>(total), "...and named " + std::to_string(names.size()) + " ways");
                {
                    std::string some;
                    for (const bool lit : {false, true})
                        for (int mood = 0; mood < static_cast<int>(th::mood_count(lit)); ++mood)
                            some += (some.empty() ? "" : ", ") + th::generate(11, lit, std::nullopt, mood).name;
                    std::printf("    (%s)\n", some.c_str());
                }
                {   // the moods differ: papers from near-black to coloured, the six from pastel to neon
                    float paper_lo = 1.0f, wash_hi = 0.0f, chroma_lo = 1.0f, chroma_hi = 0.0f;
                    for (int mood = 0; mood < static_cast<int>(th::mood_count(false)); ++mood) {
                        const auto g = th::generate(7, false, std::nullopt, mood);
                        paper_lo = std::min(paper_lo, th::lch_of(g.pal.bg).l);
                        wash_hi = std::max(wash_hi, th::lch_of(g.pal.bg).c);
                        float c = 0.0f;
                        for (int i = 1; i <= 6; ++i) c += th::lch_of(g.pal.ansi[i]).c / 6.0f;
                        chroma_lo = std::min(chroma_lo, c);
                        chroma_hi = std::max(chroma_hi, c);
                    }
                    ok(paper_lo < 0.08f && wash_hi > 0.05f && chroma_lo < 0.08f && chroma_hi > 2.0f * chroma_lo,
                       "moods: a near-black paper and a coloured one, pastel colours and neon ones");
                    std::printf("    (darkest paper L %.3f, most tinted C %.3f, six's chroma %.3f .. %.3f)\n", paper_lo, wash_hi, chroma_lo, chroma_hi);
                }
                {   // one's own theme (a paste, an edited scheme) is never written over: a roll makes another
                    const auto kept_themes = rt.model().cfg.themes;
                    const int scheme0 = rt.model().cfg.scheme;
                    rt.send(hand::App::Msg{A{.what = D::import, .text = th::to_vibe("Mine", "", nord)}});
                    const std::size_t n1 = rt.model().cfg.themes.size();
                    rt.send(hand::App::Msg{A{.what = D::randomize, .slot = 0}});
                    const auto& ts = rt.model().cfg.themes;
                    const auto own = std::ranges::find_if(ts, [](const hand::UserTheme& u) { return u.name == "Mine"; });
                    const hand::UserTheme* now = hand::theme_in_use(rt.model().cfg);
                    ok(own != ts.end() && own->pal == nord && ts.size() == n1 + 1 && now && now->name != "Mine",
                       "Randomize on a theme of your own leaves it as it was, and makes a new one");
                    rt.send(hand::App::Msg{Edit<hand::App::Model>{[kept_themes, scheme0](hand::App::Model& m) { m.cfg.themes = kept_themes; m.cfg.scheme = scheme0; }}});
                }
                rt.send(hand::App::Msg{A{.what = D::remove}});
            }
            // (no base: the default scheme came back) the suite's scheme again, through apply
            rt.send(hand::App::Msg{Edit<hand::App::Model>{[s0](hand::App::Model& m) { m.cfg.scheme = s0; }}});
            rt.send(hand::App::Msg{hand::App::Desktop{hand::Appearance::dark}});
            rt.send(hand::App::Msg{hand::App::Desktop{hand::Appearance::unknown}});
            ok(rt.model().palette == hand::palette_of(rt.model().cfg), "(the suite's scheme back)");
        }
        rt.send(hand::App::Msg{hand::App::ToggleSettings{}});
        rt.tick();
    }
    desktop_pair(rt, ok);
}

}  // namespace hand::cli::checks
