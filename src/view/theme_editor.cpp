// hand::view — the settings' Theme page: every colour of the scheme in use,
// live. A sample terminal in the colours as they are, the palette as chips,
// an Oklch picker (a lightness x chroma plane at the hue, and hue / chroma /
// lightness strips), the hex, the contrast where it is read (WCAG 2 and
// APCA), and the tools. Editing a catalogue scheme makes a theme of your
// own from it (App::update(ThemeAct)).

#include "view.hpp"

#include <hand/config/theme.hpp>

#include <mayag/widget/color_picker.hpp>
#include <mayag/widget/terminal_view.hpp>

#include <array>
#include <cmath>
#include <cstdio>

namespace hand::view {

using namespace mayag;
using namespace mayag::dsl;
using namespace hand::detail;
namespace th = hand::theme;
using D = App::ThemeAct::Do;

namespace {

App::Msg act(D what, int slot = -1) { return App::ThemeAct{.what = what, .slot = slot}; }

std::string hex6(std::uint32_t v) {
    char b[8];
    std::snprintf(b, sizeof b, "#%06X", v & 0xFFFFFFu);
    return b;
}

/// The sample terminal: a prompt, ls, a diff, a build, the 16 colours and
/// the text styles -- the things a scheme has to get right -- drawn by the
/// terminal's own widget in the palette being edited.
TermGrid sample(const Palette& p, bool bold_bright, int cols) {
    TermGrid g;
    g.cols = cols;
    TermRowView row;
    const auto flush = [&] {
        while (static_cast<int>(row.cells.size()) < cols) row.cells.emplace_back();
        row.cells.resize(static_cast<std::size_t>(cols));
        g.lines.push_back(std::move(row));
        row = {};
    };
    // ansi < 0: the default colour; bg < 0: the paper
    const auto put = [&](std::string_view text, int ansi = -1, std::uint16_t flags = 0, int bg = -1, bool ul = false) {
        int fi = ansi;
        if ((flags & term_attr::bold) && bold_bright && fi >= 0 && fi < 8) fi += 8;
        for (std::size_t i = 0; i < text.size();) {
            std::size_t n = 1;
            const auto c = static_cast<unsigned char>(text[i]);
            if (c >= 0xF0) n = 4; else if (c >= 0xE0) n = 3; else if (c >= 0xC0) n = 2;
            TermCell cell;
            cell.text = std::string{text.substr(i, n)};
            if (fi >= 0) { cell.fg = p.ansi[fi]; cell.default_fg = false; }
            if (bg >= 0) { cell.bg = p.ansi[bg]; cell.default_bg = false; }
            cell.flags = static_cast<std::uint16_t>(flags | term_attr::exact);
            if (ul) cell.ul_style = TermUnderline::single;
            row.cells.push_back(std::move(cell));
            i += n;
        }
    };
    const auto prompt = [&](std::string_view cmd) {
        put("~/src/hand", 4, term_attr::bold); put(" main", 5); put(" \u276F ", 2, term_attr::bold); put(cmd);
    };
    prompt("ls"); flush();
    put("build/", 4, term_attr::bold); put("  "); put("docs/", 4, term_attr::bold); put("  "); put("run.sh", 2, term_attr::bold);
    put("  README.md  "); put("logo.png", 5, term_attr::bold); put("  "); put("hand.tar.gz", 1, term_attr::bold);
    flush();
    prompt("git diff --stat"); flush();
    put(" src/theme.cpp | 18 "); put("++++++++++++", 2); put("------", 1); flush();
    put(" 1 file changed, "); put("12 insertions(+)", 2); put(", "); put("6 deletions(-)", 1); flush();
    prompt("make check"); flush();
    put("warning:", 3, term_attr::bold); put(" unused variable "); put("'x'", 0, term_attr::bold); put("   "); put("note:", 6, term_attr::bold); put(" here"); flush();
    put("error:", 1, term_attr::bold); put(" expected ';'  "); put("\u2713 35 passed", 2); put("  1 skipped", 8); flush();
    flush();
    for (int band = 0; band < 2; ++band) {   // the 16 colours as cells: their number on each, legible
        for (int i = 0; i < 8; ++i) {
            const int k = band * 8 + i;
            char lab[8];
            std::snprintf(lab, sizeof lab, " %2d ", k);
            const std::uint32_t under = p.ansi[k];
            const bool dark_text = th::wcag(0x000000, under) > th::wcag(0xFFFFFF, under);
            TermCell base;
            for (const char ch : std::string_view{lab}) {
                TermCell c;
                c.text = std::string(1, ch);
                c.bg = under; c.default_bg = false;
                c.fg = dark_text ? 0x101010 : 0xF5F5F5; c.default_fg = false;
                c.flags = term_attr::exact;
                row.cells.push_back(std::move(c));
            }
        }
        put("  ");
        for (int i = 0; i < 8; ++i) put("\u25A0", band * 8 + i);
        flush();
    }
    flush();
    // a TUI as btop / rockbottom draws it: a header and a selected row in bright black, meters
    // whose empty groove is bright black -- where a too-light bright black shows as a slab
    {
        const auto pad_to = [&](int w, int bg) { while (static_cast<int>(row.cells.size()) < w) put(" ", -1, 0, bg); };
        put(" PID  NAME       CPU", 15, term_attr::bold, 8); pad_to(28, 8);
        put("   cpu ", 8); put("\u2588\u2588\u2588\u2588\u2588\u2588", 2); put("        ", -1, 0, 8); flush();
        put(" 412  nvim       3.1"); pad_to(28, -1);
        put("   mem ", 8); put("\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2588", 5); put("     ", -1, 0, 8); flush();
        put(" 977  hand       1.4", -1, 0, 8); pad_to(28, 8);
        put("   net ", 8); put("\u2588\u2588\u2588", 6); put("           ", -1, 0, 8); flush();
    }
    flush();
    put("bold", -1, term_attr::bold); put("  "); put("dim", -1, term_attr::dim); put("  "); put("italic", -1, term_attr::italic);
    put("  "); put("underline", -1, 0, -1, true); put("  "); put(" inverse ", -1, term_attr::inverse); put("  ");
    const int sel_at = static_cast<int>(row.cells.size());
    put("selected text");
    flush();
    g.selection.push_back({static_cast<int>(g.lines.size()) - 1, sel_at, 13});
    prompt("");
    g.cursor_row = static_cast<int>(g.lines.size());
    g.cursor_col = static_cast<int>(row.cells.size());
    flush();
    g.rows = static_cast<int>(g.lines.size());
    g.cursor_visible = true;
    g.cursor_shape = TermCursorShape::block;
    return g;
}

/// A pill button: an icon and a word, quiet until pointed at.
Node pill(const Ctx& c, std::string id, Icon icon, std::string_view word, App::Msg msg, bool enabled = true,
          std::string_view tip = {}) {
    const Theme& t = c.theme;
    const bool hov = enabled && c.hovered(node_id(id));
    const auto ink = !enabled ? t.text_disabled : hov ? t.text_primary : t.text_secondary;
    auto b = h(node(icon_node(icon, 13.0f, ink)), text_owned(std::string{word}) | font(t.type(Tier::small)) | fg(ink))
           | gap(6.0f) | align(Align::center) | height(28.0f) | pad(0, 11.0f) | radius(t.rounded(7.0f))
           | bg(hov ? mix(t.background, t.text_primary, 0.09f) : mix(t.background, t.text_primary, 0.045f))
           | border(t.stroke(1), mix(t.background, t.text_primary, 0.1f)) | id_of(id);
    if (!tip.empty()) b = std::move(b) | tooltip(tip);
    if (!enabled) return b.build();
    return (std::move(b) | pointer_cursor | on_click([msg = std::move(msg)] { return msg; })).build();
}

}  // namespace

Node theme_editor(const Ctx& c, const Model& m) {
    const Theme& t = c.theme;
    const Config& cfg = m.cfg;
    const auto& ed = m.settings.theme;
    const Palette& p = m.palette;
    const UserTheme* mine = theme_in_use(cfg);
    const int slot = std::clamp(ed.slot, 0, th::kSlots - 1);
    const std::uint32_t cur = th::slot_get(p, slot);
    const auto line = mix(t.background, t.text_primary, 0.08f);
    const auto muted = mix(t.text_primary, t.background, 0.45f);
    const auto card = [&](Node body) {
        return (node(std::move(body)) | width(pct(100)) | pad(14.0f) | radius(t.rounded(11.0f))
                | bg(mix(t.background, t.text_primary, 0.022f)) | border(t.stroke(1), mix(t.background, t.text_primary, 0.075f))).build();
    };
    const auto head = [&](std::string s) {
        return (text_owned(std::move(s)) | font(t.type(Tier::fine)) | semibold | tracking(1.1f) | fg(muted)).build();
    };
    std::vector<Node> blocks;

    // ── which theme: its name (click to rename), where it came from, the tools that act on all of it ──
    {
        const std::string name = mine ? mine->name : std::string{preset_name(scheme_in_use(cfg))};
        const bool naming = ed.field == ThemeEditor::Field::name;
        Node title;
        if (naming) {
            title = (h(text_owned(ed.draft) | font(t.type(Tier::large)) | semibold | fg(t.text_primary),
                       box() | size(2.0f, 20.0f) | bg(t.accent))
                     | align(Align::center) | gap(1.0f) | height(32.0f) | pad(0, 8.0f) | radius(t.rounded(6.0f))
                     | border(t.stroke(1.5f), t.accent) | bg(mix(t.background, t.text_primary, 0.04f))).build();
        } else {
            const bool hov = c.hovered(node_id("theme.name"));
            title = (h(text_owned(name) | font(t.type(Tier::large)) | semibold | fg(t.text_primary),
                       node(icon_node(Icon::pencil, 13.0f, hov ? t.text_primary : muted)))
                     | gap(8.0f) | align(Align::center) | height(32.0f) | pad(0, 8.0f) | radius(t.rounded(6.0f))
                     | bg(hov ? mix(t.background, t.text_primary, 0.05f) : t.background.fade(0.0f)) | id_of("theme.name") | pointer_cursor
                     | tooltip(mine ? "rename" : "rename (makes it a theme of your own)")
                     | on_click([] { return App::Msg{App::ThemeAct{.what = D::field, .slot = 2}}; })).build();
        }
        std::string from = mine ? (mine->base.empty() ? std::string{"your theme"} : "your theme, from " + mine->base)
                                : std::string{"a catalogue scheme: edit any colour to make it yours"};
        if (cfg.scheme_pair >= 0 && cfg.desktop != Appearance::unknown) {   // colors.pair: which side of it this is
            const bool lit = scheme_is_light(cfg, scheme_in_use(cfg));
            title = (h(std::move(title),
                       h(node(icon_node(Icon::link, 11.0f, t.accent)),
                         text_owned(lit ? "light side of the pair" : "dark side of the pair") | font(t.type(Tier::fine)) | fg(t.text_secondary))
                           | gap(5.0f) | align(Align::center) | height(22.0f) | pad(0, 9.0f) | radius(t.rounded(11.0f))
                           | bg(mix(t.background, t.accent, 0.1f)) | border(t.stroke(1), mix(t.background, t.accent, 0.25f))
                           | tooltip("colors.pair: hand switches scheme as the desktop turns light or dark"))
                     | gap(10.0f) | align(Align::center)).build();
        }
        auto left = v(std::move(title), text_owned(std::move(from)) | font(t.type(Tier::small)) | fg(muted) | pad(0, 8.0f))
                  | gap(2.0f) | grow() | min_size(0, 0);
        std::vector<Node> tools;
        tools.push_back(pill(c, "theme.undo", Icon::undo, "Undo", act(D::undo), !ed.undo.empty() && mine, "undo (ctrl+z)"));
        tools.push_back(pill(c, "theme.redo", Icon::refresh, "Redo", act(D::redo), !ed.redo.empty() && mine, "redo (ctrl+shift+z)"));
        tools.push_back(pill(c, "theme.dup", Icon::copy, "Duplicate", act(D::duplicate), true, "a copy of this scheme, as a theme of your own"));
        tools.push_back(pill(c, "theme.del", Icon::trash, "Delete", act(D::remove), mine != nullptr, "delete this theme; its base scheme comes back"));
        blocks.push_back((h(std::move(left), h(std::move(tools)) | gap(6.0f) | align(Align::center))
                          | gap(12.0f) | align(Align::center) | width(pct(100))).build());
    }

    // ── make one: a whole new scheme in a click, the preview below showing it at once ──
    {
        const std::string cmd = m.env.keymap == mayag::Keymap::mac ? "\u2318" : "ctrl+";
        const bool lit = p.light;
        // the button that matters most here: filled in the accent
        const bool hov = c.hovered(node_id("theme.roll"));
        const auto ink = readable_on(t.accent);
        auto roll = (h(node(icon_node(Icon::sparkles, 14.0f, ink)), text_owned("Randomize") | font(t.type(Tier::small)) | semibold | fg(ink))
                     | gap(7.0f) | align(Align::center) | height(32.0f) | pad(0, 14.0f) | radius(t.rounded(8.0f))
                     | bg(hov ? mix(t.accent, colors::white, 0.12f) : t.accent)
                     | shadow(hov ? 10.0f : 6.0f, t.accent.fade(0.4f), {0.0f, 2.0f}) | id_of("theme.roll") | pointer_cursor
                     | tooltip("a whole new scheme, readable everywhere (" + cmd + "r; again for another, " + cmd + "z for the last)")
                     | on_click([] { return App::Msg{App::ThemeAct{.what = D::randomize}}; })).build();
        // dark or light: the side the next one is made on (picking the other side makes one there)
        const auto side = [&](std::string id, std::string_view word, bool on, int s) {
            const bool sh = c.hovered(node_id(id));
            return (h(text_owned(std::string{word}) | font(t.type(Tier::small)) | fg(on ? t.text_primary : sh ? t.text_primary : muted)
                      | Weight{on ? FontWeight::semi_bold : FontWeight::regular})
                    | height(26.0f) | pad(0, 12.0f) | center | radius(t.rounded(6.0f))
                    | bg(on ? mix(t.background, t.text_primary, 0.12f) : t.background.fade(0.0f)) | id_of(id) | pointer_cursor
                    | tooltip(on ? std::string{"new schemes are made "} + std::string{word} : "a new " + std::string{word} + " scheme")
                    | on_click([s] { return App::Msg{App::ThemeAct{.what = D::randomize, .slot = s}}; })).build();
        };
        auto sides = (h(side("theme.dark", "dark", !lit, 0), side("theme.light", "light", lit, 1)) | gap(2.0f) | pad(3.0f)
                      | radius(t.rounded(8.0f)) | bg(mix(t.background, t.text_primary, 0.045f))
                      | border(t.stroke(1), mix(t.background, t.text_primary, 0.1f))).build();
        std::vector<Node> row;
        row.push_back(std::move(roll));
        row.push_back(std::move(sides));
        row.push_back(pill(c, "theme.from", Icon::palette, "From this colour", act(D::from_colour), true,
                           "a new scheme tinted by the colour being edited (" + cmd + "shift+r)"));
        row.push_back((box() | grow()).build());
        row.push_back(pill(c, "theme.paste", Icon::arrow_down, "Paste", act(D::paste), true,
                           "a scheme copied from kitty, Ghostty, Alacritty, Windows Terminal, iTerm2, base16 or Xresources "
                           "becomes a theme of your own (" + cmd + "v)"));
        row.push_back(pill(c, "theme.copy", Icon::copy, "Copy", act(D::copy), true,
                           "this theme to the clipboard, as hand.vibe writes it (" + cmd + "c)"));
        blocks.push_back(card((h(std::move(row)) | gap(8.0f) | align(Align::center) | width(pct(100)) | mayag::dsl::wrap).build()));
    }

    // ── the sample terminal, in the colours as they are ──
    {
        const TermGrid g = sample(p, cfg.bold_is_bright, 62);
        TermTheme tt = term_theme_of(p, cfg);
        tt.min_contrast = 1.0f;   // the colours as set: lifting them here would hide what the contrast readout shows
        tt.distinguish = 0.0f;
        const float fs = 13.0f;
        TermViewOptions o{.font_size = fs, .line_height = cfg.line_height, .cell_width = cfg.cell_width, .padding = 12.0f,
                          .focused = true, .cursor_on = true, .marks = false, .opacity = 1.0f, .family = family_of(cfg)};
        TermMetrics tm;
        Node view = terminal_view(c, "theme.sample", g, tt, o, &tm);
        const float hgt = static_cast<float>(g.rows) * tm.cell_h + 24.0f;
        blocks.push_back((node(std::move(view)) | width(pct(100)) | height(hgt) | clip
                          | radius(t.rounded(11.0f)) | border(t.stroke(1), line)).build());
    }

    // ── a scheme whose black / bright black are too light to be surfaces: said, and fixed in a click ──
    if (const th::Surfaces sf = th::surfaces(p); sf.black || sf.bright_black) {
        const std::string which = sf.black && sf.bright_black ? "Black and bright black are" : sf.black ? "Black is" : "Bright black is";
        auto note = h(node(icon_node(Icon::triangle_alert, 15.0f, t.warning)),
                      v(text_owned(which + " too light to be a background") | font(t.type(Tier::small)) | semibold | fg(t.text_primary),
                        text_owned("programs paint surfaces with them -- cmatrix's screen, the meters, selected rows and headers of "
                                   "btop or rockbottom -- so here they come out as light slabs")
                            | font(t.type(Tier::fine)) | fg(muted) | width(pct(100)))
                          | gap(2.0f) | grow() | min_size(0, 0),
                      pill(c, "theme.fixsurf", Icon::check, "Fix", act(D::fix_contrast), true,
                           "black to 1.3:1 and bright black to 2.2:1 on the paper, tints kept (and every colour readable)"))
                  | gap(12.0f) | align(Align::center) | width(pct(100)) | pad(10.0f, 14.0f) | radius(t.rounded(10.0f))
                  | bg(mix(t.background, t.warning, 0.08f)) | border(t.stroke(1), mix(t.background, t.warning, 0.35f));
        blocks.push_back(std::move(note).build());
    }

    // ── the palette: every slot a chip; the one being edited ringed ──
    {
        const auto chip = [&](int s, float w, bool label_inside) {
            const std::uint32_t col = th::slot_get(p, s);
            // text read on the paper and too faint there: marked (the blacks, whites and grounds are exempt)
            const bool coloured = (s >= 1 && s <= 6) || (s >= 9 && s <= 14);
            const th::Surfaces sf = th::surfaces(p);
            const bool slab = (s == 0 && sf.black) || (s == 8 && sf.bright_black);   // programs' backgrounds come out light slabs
            const bool weak = (s == th::kFg && th::wcag(col, p.bg) < 4.5f) || (coloured && th::wcag(col, p.bg) < 3.0f) || slab;
            return (color_chip(c, "theme.chip", static_cast<std::size_t>(s), rgb(col),
                               {.width = w, .height = 34.0f, .label = label_inside ? std::string{th::slot_key(s)} : std::string{},
                                .selected = s == slot, .follows = !th::slot_set(p, s), .warn = weak})
                    | tooltip(std::string{th::slot_name(s)} + "  " + hex6(col) +
                              (slab ? (s == 0 ? "  \u00B7  too light for a surface: programs' black backgrounds (cmatrix) come out grey slabs (Fix contrast)"
                                              : "  \u00B7  too light for a surface: meters, selected rows and headers in TUIs (btop, rockbottom) "
                                                "come out light slabs (Fix contrast)")
                               : weak ? "  \u00B7  hard to read on the background" : ""))
                    | on_click([s] { return App::Msg{App::ThemeAct{.what = D::pick, .slot = s}}; })).build();
        };
        const auto labelled = [&](int s, float w) {
            return (v(chip(s, w, false), text_owned(std::string{th::slot_name(s)}) | font(t.type(Tier::fine))
                                            | fg(s == slot ? t.text_primary : muted) | ellipsis | width(w))
                    | gap(6.0f)).build();
        };
        std::vector<Node> specials;
        for (int s : {th::kBg, th::kFg, th::kCursor, th::kCursorText, th::kSelection, th::kSelectionText}) specials.push_back(labelled(s, 86.0f));
        const auto band = [&](int from, std::string name) {
            std::vector<Node> chips;
            chips.push_back((text_owned(std::move(name)) | font(t.type(Tier::small)) | fg(muted) | width(52.0f)).build());
            for (int i = 0; i < 8; ++i) chips.push_back(chip(from + i, 60.0f, true));
            return (h(std::move(chips)) | gap(7.0f) | align(Align::center)).build();
        };
        blocks.push_back(card((v(head("SCHEME"), h(std::move(specials)) | gap(8.0f) | mayag::dsl::wrap,
                                 head("ANSI"), band(0, "normal"), band(8, "bright"))
                               | gap(10.0f) | width(pct(100))).build()));
    }

    // ── the picker: Okhsv's square and hue, shades of the colour, its values, the hex and the contrast ──
    {
        const Okhsv hv{ed.h, ed.s, ed.v};
        const auto on = [](Okhsv n, bool held) {
            return App::Msg{App::ThemeAct{.what = D::hsv, .h = n.h, .s = n.s, .v = n.v, .held = held}};
        };
        constexpr float kW = 280.0f;
        // shades: the colour's own hue and chroma at eleven lightnesses -- a darker or lighter one in a click
        const th::Lch base = th::lch_of(cur);
        std::vector<Node> shades;
        for (int i = 0; i < 11; ++i) {
            const float l = 0.14f + 0.08f * static_cast<float>(i);
            const std::uint32_t col = th::rgb_of(th::Lch{l, base.c, base.h});
            const bool here = std::abs(l - base.l) < 0.04f;
            const bool hov = c.hovered(part_id("theme.shade", static_cast<std::size_t>(i)));
            shades.push_back((box() | size(22.0f, 22.0f) | radius(t.rounded(5.0f)) | bg(rgb(col))
                              | border(here || hov ? 2.0f : t.stroke(1), here ? t.accent : hov ? t.text_primary.fade(0.6f) : colors::black.fade(0.2f),
                                       here ? StrokeAlign::outside : StrokeAlign::inside)
                              | pointer_cursor | tooltip(hex6(col)) | id_of("theme.shade", static_cast<std::size_t>(i))
                              | on_click([col] { return App::Msg{App::ThemeAct{.what = D::set, .rgb = col}}; })).build());
        }
        auto left = v(color_area(c, "theme.area", hv, on, {.width = kW, .height = 180.0f}),
                      hue_slider(c, "theme.hue", hv, on, {.width = kW}),
                      h(std::move(shades)) | gap(3.5f) | tooltip("shades: this hue and chroma, lighter and darker"))
                  | gap(12.0f);

        // what it is: its name, the swatch, the hex (click or # to type), its values in three spaces
        char ok[48], hs[48], rg[48];
        std::snprintf(ok, sizeof ok, "oklch  %.1f%%  %.3f  %.0f\u00B0", static_cast<double>(base.l * 100.0f), static_cast<double>(base.c),
                      static_cast<double>(base.h));
        std::snprintf(hs, sizeof hs, "okhsv  %.0f\u00B0  %.0f%%  %.0f%%", static_cast<double>(ed.h), static_cast<double>(ed.s * 100.0f),
                      static_cast<double>(ed.v * 100.0f));
        std::snprintf(rg, sizeof rg, "rgb    %u  %u  %u", cur >> 16 & 255u, cur >> 8 & 255u, cur & 255u);
        const auto value = [&](const char* s) { return (text_owned(s) | font(t.type(Tier::small)) | monospace | fg(t.text_secondary)).build(); };
        const bool typing = ed.field == ThemeEditor::Field::hex;
        // contrast where the colour is read: text on the paper (or on its own ground); a ground with the text on it
        const std::uint32_t ground = th::slot_ground(p, slot);
        const bool is_ground = slot == th::kBg || slot == th::kSelection || slot == th::kCursor;
        const std::uint32_t txt = is_ground ? (slot == th::kCursor ? p.cursor_text_or_bg() : ground) : cur;
        const std::uint32_t under = is_ground ? cur : ground;
        const std::string where = slot == th::kBg ? "the foreground on it" : slot == th::kSelection ? "text on the selection"
                                : slot == th::kCursor ? "the cursor's text on it" : slot == th::kCursorText ? "on the cursor"
                                : slot == th::kSelectionText ? "on the selection" : "on the background";
        std::vector<Node> right;
        right.push_back((h(box() | size(44.0f, 44.0f) | radius(t.rounded(10.0f)) | bg(rgb(cur)) | border(t.stroke(1), colors::black.fade(0.25f)),
                           v(text_owned(std::string{th::slot_name(slot)}) | font(t.type(Tier::large)) | semibold | fg(t.text_primary),
                             text_owned(slot < 16 ? "ANSI colour " + std::string{th::slot_key(slot)} : std::string{"the scheme's own"})
                                 | font(t.type(Tier::fine)) | fg(muted))
                               | gap(1.0f))
                         | gap(12.0f) | align(Align::center)).build());
        right.push_back((hex_well(c, "theme.hex", rgb(cur), typing ? std::optional<std::string>{ed.draft} : std::nullopt, 170.0f)
                         | tooltip("type a hex colour (# or enter)")
                         | on_click([] { return App::Msg{App::ThemeAct{.what = D::field, .slot = 1}}; })).build());
        right.push_back((v(value(ok), value(hs), value(rg)) | gap(3.0f)).build());
        right.push_back((v(contrast_readout(c, rgb(txt), rgb(under)), text_owned(where) | font(t.type(Tier::fine)) | fg(muted))
                         | gap(4.0f)).build());
        {
            std::vector<Node> acts;
            const bool based = mine && preset_find(mine->base) >= 0;
            acts.push_back(pill(c, "theme.revert1", Icon::undo, "Reset", act(D::revert_slot, slot), based,
                                "this colour back to the base scheme's (delete)"));
            if (slot == th::kCursorText || slot == th::kSelectionText) {
                const bool follows = !th::slot_set(p, slot);
                acts.push_back(pill(c, "theme.follow", follows ? Icon::check : Icon::link,
                                    follows ? (slot == th::kCursorText ? "Follows the paper" : "Keeps its colour") : "Follow",
                                    act(D::follow, slot), !follows,
                                    slot == th::kCursorText ? "the cell under a block cursor in the background colour"
                                                            : "selected text keeps its own colour"));
            }
            right.push_back((h(std::move(acts)) | gap(6.0f) | mayag::dsl::wrap).build());
        }
        auto body = h(std::move(left), v(std::move(right)) | gap(14.0f) | grow() | min_size(0, 0))
                  | gap(24.0f) | align(Align::start) | width(pct(100)) | mayag::dsl::wrap;
        blocks.push_back(card(std::move(body).build()));
    }

    // ── tools over the whole palette ──
    {
        const bool based = mine && preset_find(mine->base) >= 0;
        const std::string cmd = m.env.keymap == mayag::Keymap::mac ? "\u2318" : "ctrl+";
        std::vector<Node> tools;
        tools.push_back(pill(c, "theme.revert", Icon::refresh, "Reset all", act(D::revert_all), based, "every colour back to the base scheme's"));
        tools.push_back(pill(c, "theme.fix", Icon::eye, "Fix contrast", act(D::fix_contrast), true,
                             "text to 4.5:1 and colours to 3:1 on the paper, hues kept; black and bright black quiet enough to be surfaces"));
        tools.push_back(pill(c, "theme.brights", Icon::sparkles, "Brights from normals", act(D::brights), true,
                             "bright red..cyan from red..cyan, a step further from the paper"));
        blocks.push_back((v(h(std::move(tools)) | gap(8.0f) | mayag::dsl::wrap,
                            text_owned("\u2190 \u2192 colour  \u00B7  \u2191 \u2193 row  \u00B7  shift+\u2190 \u2192 hue  \u00B7  shift+\u2191 \u2193 brighter / darker  \u00B7  "
                                       "alt+\u2190 \u2192 saturation  \u00B7  # hex")
                                | font(t.type(Tier::fine)) | fg(muted),
                            text_owned(cmd + "r a new scheme  \u00B7  " + cmd + "shift+r one from this colour  \u00B7  " + cmd + "z undo  \u00B7  " + cmd +
                                       "v paste a scheme")
                                | font(t.type(Tier::fine)) | fg(muted),
                            text_owned("saved to hand.vibe as themes { \u2026 } when the settings close")
                                | font(t.type(Tier::fine)) | fg(muted))
                          | gap(6.0f) | width(pct(100))).build());
    }
    return (v(std::move(blocks)) | gap(16.0f) | width(pct(100))).build();
}

}  // namespace hand::view
