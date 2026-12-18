// hand::theme — the Theme page's colour maths (include/hand/config/theme.hpp).

#include <hand/config/config.hpp>
#include <hand/config/theme.hpp>

#include <mayag/widget/color_picker.hpp>

#include <algorithm>
#include <array>
#include <cmath>

namespace hand::theme {

namespace {

constexpr std::array<std::string_view, kSlots> kNames{
    "Black", "Red", "Green", "Yellow", "Blue", "Magenta", "Cyan", "White",
    "Bright black", "Bright red", "Bright green", "Bright yellow", "Bright blue", "Bright magenta", "Bright cyan", "Bright white",
    "Foreground", "Background", "Cursor", "Cursor text", "Selection", "Selection text"};
constexpr std::array<std::string_view, kSlots> kKeys{
    "0", "1", "2", "3", "4", "5", "6", "7", "8", "9", "10", "11", "12", "13", "14", "15",
    "fg", "bg", "cursor", "cursor text", "selection", "selection text"};

mayag::Color<mayag::Srgb> col(std::uint32_t v) {
    return {static_cast<float>(v >> 16 & 255) / 255.0f, static_cast<float>(v >> 8 & 255) / 255.0f, static_cast<float>(v & 255) / 255.0f, 1.0f};
}
std::uint32_t pack(mayag::Color<mayag::Srgb> c) {
    const auto b = [](float x) { return static_cast<std::uint32_t>(std::lround(std::clamp(x, 0.0f, 1.0f) * 255.0f)); };
    return b(c.c0) << 16 | b(c.c1) << 8 | b(c.c2);
}

double rel_lum(std::uint32_t v) { return static_cast<double>(mayag::luminance(col(v))); }

/// `c` moved in Oklch lightness only (away from `ground`) until it reaches
/// `target` contrast there, or as far as it goes.
std::uint32_t lift(std::uint32_t c, std::uint32_t ground, float target) {
    if (wcag(c, ground) >= target) return c;
    Lch v = lch_of(c);
    const bool up = rel_lum(ground) < 0.18;   // a dark paper: lighter; a light one: darker
    for (int i = 0; i < 100; ++i) {
        v.l = std::clamp(v.l + (up ? 0.01f : -0.01f), 0.0f, 1.0f);
        const std::uint32_t out = rgb_of(v);
        if (wcag(out, ground) >= target || v.l <= 0.0f || v.l >= 1.0f) return out;
    }
    return rgb_of(v);
}

/// `c` moved toward `ground` in sRGB (its tint kept) until it is `target`:1 on it.
std::uint32_t toward(std::uint32_t c, std::uint32_t ground, float target) {
    for (int i = 1; i <= 100; ++i) {
        const float t = static_cast<float>(i) / 100.0f;
        std::uint32_t o = 0;
        for (int sh : {16, 8, 0}) {
            const float x = static_cast<float>(ground >> sh & 255), y = static_cast<float>(c >> sh & 255);
            o |= static_cast<std::uint32_t>(std::lround(x + (y - x) * t)) << sh;
        }
        if (wcag(o, ground) >= target) return o;
    }
    return c;
}

}  // namespace

Surfaces surfaces(const Palette& p) {
    Surfaces s;
    if (p.light) return s;
    s.black = wcag(p.ansi[0], p.bg) > kBlackMax;
    s.bright_black = wcag(p.ansi[8], p.bg) > kBrightBlackMax;
    return s;
}

void settle_surfaces(Palette& p) {
    // black and bright black are what programs paint SURFACES with on a dark scheme (cmatrix's
    // screen, btop's and rockbottom's meter grooves, selected rows, headers): a grey black or a
    // second-white bright black turns each into a light slab, which is why it looked wrong in
    // hand and right in a terminal on a scheme that keeps them quiet
    const Surfaces s = surfaces(p);
    if (s.black) p.ansi[0] = toward(p.ansi[0], p.bg, 1.3f);
    if (s.bright_black) p.ansi[8] = toward(p.ansi[8], p.bg, 2.2f);
}

std::string_view slot_name(int slot) { return slot >= 0 && slot < kSlots ? kNames[static_cast<std::size_t>(slot)] : ""; }
std::string_view slot_key(int slot) { return slot >= 0 && slot < kSlots ? kKeys[static_cast<std::size_t>(slot)] : ""; }

std::uint32_t slot_get(const Palette& p, int slot) {
    if (slot >= 0 && slot < 16) return p.ansi[slot];
    switch (slot) {
        case kFg: return p.fg;
        case kBg: return p.bg;
        case kCursor: return p.cursor;
        case kCursorText: return p.cursor_text_or_bg();
        case kSelection: return p.selection;
        case kSelectionText: return p.selection_fg == kNoColor ? p.fg : p.selection_fg;
        default: return 0;
    }
}

bool slot_set(const Palette& p, int slot) {
    if (slot == kCursorText) return p.cursor_text != kNoColor;
    if (slot == kSelectionText) return p.selection_fg != kNoColor;
    return slot >= 0 && slot < kSlots;
}

void slot_put(Palette& p, int slot, std::uint32_t rgb) {
    rgb &= 0xFFFFFFu;
    if (slot >= 0 && slot < 16) { p.ansi[slot] = rgb; return; }
    switch (slot) {
        case kFg: p.fg = rgb; settle(p); break;
        case kBg: p.bg = rgb; settle(p); break;
        case kCursor: p.cursor = rgb; break;
        case kCursorText: p.cursor_text = rgb; break;
        case kSelection: p.selection = rgb; break;
        case kSelectionText: p.selection_fg = rgb; break;
        default: break;
    }
}

void slot_unset(Palette& p, int slot) {
    if (slot == kCursorText) p.cursor_text = kNoColor;
    if (slot == kSelectionText) p.selection_fg = kNoColor;
}

std::uint32_t slot_ground(const Palette& p, int slot) {
    switch (slot) {
        case kBg: return p.fg;
        case kCursorText: return p.cursor;
        case kSelectionText: return p.selection;
        case kSelection: return p.fg;   // the text read on it
        default: return p.bg;
    }
}

// the colour science is mayag's (core/color.hpp), the same the picker draws with
Lch lch_of(std::uint32_t rgb) {
    const auto v = mayag::dsl::OklchPick::of(col(rgb));
    return {v.l, v.c, v.h};
}
bool in_gamut(Lch v) { return mayag::in_srgb_gamut(mayag::oklch(v.l, v.c, v.h)); }
std::uint32_t rgb_of(Lch v) { return pack(mayag::gamut_map(mayag::oklch(v.l, v.c, v.h))); }
float max_chroma(float l, float h) { return mayag::max_srgb_chroma(l, h); }
float wcag(std::uint32_t a, std::uint32_t b) { return mayag::contrast_ratio(col(a), col(b)); }
float apca(std::uint32_t text, std::uint32_t bg) { return mayag::apca_contrast(col(text), col(bg)); }

Palette fix_contrast(Palette p, float text, float ansi) {
    p.fg = lift(p.fg, p.bg, text);
    for (int i : {1, 2, 3, 4, 5, 6, 9, 10, 11, 12, 13, 14}) p.ansi[i] = lift(p.ansi[i], p.bg, ansi);
    settle_surfaces(p);
    if (p.selection_fg != kNoColor) p.selection_fg = lift(p.selection_fg, p.selection, text);
    if (p.cursor_text != kNoColor) p.cursor_text = lift(p.cursor_text, p.cursor, text);
    return p;
}

Palette brights_from_normals(Palette p) {
    const bool dark = rel_lum(p.bg) < 0.18;
    for (int i = 1; i <= 6; ++i) {
        Lch v = lch_of(p.ansi[i]);
        v.l = std::clamp(v.l + (dark ? 0.08f : -0.08f), 0.0f, 1.0f);
        v.c *= 1.06f;
        p.ansi[i + 8] = rgb_of(v);
    }
    return p;
}

void settle(Palette& p) { p.light = light_paper(p.bg, p.fg); }

Hsv hsv_of(std::uint32_t rgb, float keep_h) {
    const auto k = mayag::srgb_to_okhsv(col(rgb), keep_h);
    return {k.h, k.s, k.v};
}
std::uint32_t rgb_of(Hsv v) { return pack(mayag::okhsv_to_srgb({v.h, v.s, v.v})); }

namespace {
/// splitmix64: a seed's stream of numbers, the same on every machine.
struct Rng {
    std::uint64_t s;
    std::uint64_t next() {
        std::uint64_t z = (s += 0x9E3779B97F4A7C15ull);
        z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
        z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
        return z ^ (z >> 31);
    }
    float uniform(float lo, float hi) { return lo + (hi - lo) * static_cast<float>(next() >> 40) / static_cast<float>(1u << 24); }
};
std::uint32_t blend(std::uint32_t a, std::uint32_t b, float t) {
    std::uint32_t o = 0;
    for (int sh : {16, 8, 0}) {
        const float x = static_cast<float>(a >> sh & 255) * (1.0f - t) + static_cast<float>(b >> sh & 255) * t;
        o |= static_cast<std::uint32_t>(std::lround(x)) << sh;
    }
    return o;
}
}  // namespace

Generated generate(std::uint64_t seed, bool light, std::optional<float> hue) {
    Rng r{seed};
    const float tint = hue ? std::fmod(*hue + 360.0f, 360.0f) : r.uniform(0.0f, 360.0f);
    const float vivid = r.uniform(0.10f, 0.17f);      // how much colour the six have
    const float turn = r.uniform(-10.0f, 10.0f);       // the whole wheel turned a little: no two alike
    const float wash = hue ? r.uniform(0.02f, 0.04f) : r.uniform(0.006f, 0.035f);   // the paper's tint
    const auto lch = [](float l, float c, float h) { return rgb_of(Lch{std::clamp(l, 0.0f, 1.0f), std::max(c, 0.0f), std::fmod(h + 720.0f, 360.0f)}); };
    Palette p;
    float body = 0.0f, lift_to = 0.0f;   // the six's lightness, and the brights' step
    // a tone of the paper's tint at `target`:1 on it: the surfaces are measured, not guessed
    const auto at = [&](float from, float chroma, float target, bool up) {
        for (float l = from; l >= 0.0f && l <= 1.0f; l += up ? 0.004f : -0.004f)
            if (const std::uint32_t c = lch(l, chroma, tint); wcag(c, p.bg) >= target) return c;
        return lch(up ? 1.0f : 0.0f, chroma, tint);
    };
    if (!light) {
        const float paper = r.uniform(0.15f, 0.23f);
        p.bg = lch(paper, wash, tint);
        p.fg = lch(r.uniform(0.89f, 0.94f), wash * 0.7f, tint);
        p.ansi[0] = at(paper, wash * 1.3f, r.uniform(1.25f, 1.4f), true);   // black: a surface just off the paper
        p.ansi[8] = at(paper, wash * 1.3f, r.uniform(1.8f, 2.3f), true);    // bright black: grooves, selected rows; dim text
        p.ansi[7] = lch(0.80f, wash, tint);
        p.ansi[15] = lch(0.96f, wash * 0.5f, tint);
        body = r.uniform(0.70f, 0.78f);
        lift_to = 0.07f;
    } else {
        const float paper = r.uniform(0.965f, 0.99f);
        p.bg = lch(paper, wash * 0.6f, tint);
        p.fg = lch(r.uniform(0.24f, 0.32f), wash * 1.4f, tint);
        p.ansi[0] = lch(0.30f, wash * 1.4f, tint);
        p.ansi[8] = at(paper, wash * 1.3f, r.uniform(2.6f, 3.0f), false);
        p.ansi[7] = at(paper, wash, r.uniform(1.2f, 1.35f), false);          // white: a surface just off a light paper
        p.ansi[15] = lch(0.94f, wash * 0.6f, tint);
        body = r.uniform(0.52f, 0.60f);
        lift_to = 0.05f;
    }
    // red, green, yellow, blue, magenta, cyan: where each reads as itself
    static constexpr float kHues[6] = {27.0f, 145.0f, 92.0f, 258.0f, 330.0f, 200.0f};
    float hues[6];
    for (int i = 0; i < 6; ++i) {
        hues[i] = kHues[i] + turn + r.uniform(-7.0f, 7.0f);
        const float l = body + r.uniform(-0.025f, 0.025f) + (i == 2 ? 0.06f : 0.0f);   // yellow sits lighter or it browns
        p.ansi[i + 1] = lch(l, vivid, hues[i]);
        p.ansi[i + 9] = lch(l + lift_to, vivid + 0.02f, hues[i]);
    }
    // the cursor in an accent of the six (blue, magenta, cyan or yellow); the selection a wash of it
    static constexpr int kAccents[4] = {3, 4, 5, 2};
    const int acc = kAccents[r.next() % 4];
    p.cursor = lch(light ? 0.55f : 0.80f, vivid + 0.04f, hues[acc]);
    p.selection = blend(p.bg, lch(light ? 0.6f : 0.65f, vivid + 0.03f, hues[acc]), light ? 0.25f : 0.35f);
    p.cursor_text = kNoColor;
    p.selection_fg = kNoColor;
    p = fix_contrast(p);
    settle(p);
    // a name from the paper's hue and its side
    static constexpr std::string_view kTints[] = {"Rose", "Ember", "Amber", "Citrine", "Moss", "Jade", "Lagoon", "Harbor", "Indigo", "Orchid", "Berry", "Rose"};
    static constexpr std::string_view kDark[] = {"Night", "Dusk", "Midnight", "Shade", "Deep", "Ink"};
    static constexpr std::string_view kLight[] = {"Day", "Dawn", "Morning", "Paper", "Mist", "Noon"};
    const auto tint_word = kTints[static_cast<std::size_t>(std::clamp(tint / 30.0f, 0.0f, 11.0f))];
    const auto side_word = light ? kLight[r.next() % 6] : kDark[r.next() % 6];
    return {p, std::string{tint_word} + " " + std::string{side_word}};
}

}  // namespace hand::theme
