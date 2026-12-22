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

}  // namespace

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

namespace {
/// A family of schemes the roller picks from: how dark (or light) and how
/// tinted the paper, how much colour the six have, and how far they wander
/// from where each reads as itself.
struct Mood {
    std::string_view word;      ///< the name's first word
    float paper_lo, paper_hi;   ///< the paper's Oklch lightness
    float wash_lo, wash_hi;     ///< ...and its chroma: its tint
    float vivid_lo, vivid_hi;   ///< the six's chroma
    float body_lo, body_hi;     ///< ...and their lightness
    float turn;                 ///< the whole wheel turned up to this many degrees
    float jitter;               ///< each colour on its own, up to this
    float pull;                 ///< 0..1: each colour drawn toward the paper's hue
    float text_lo, text_hi;     ///< the text's lightness
    float hue = -1.0f;          ///< >= 0: the paper's hue (± 12), not the seed's
};

// word         paper           wash             vivid           body            turn  jitter pull   text
constexpr Mood kDark[] = {
    {"Soft",     0.15f, 0.23f,   0.006f, 0.035f,  0.10f, 0.17f,   0.70f, 0.78f,   10.f, 7.f,  0.00f, 0.89f, 0.94f},
    {"Neon",     0.08f, 0.15f,   0.020f, 0.060f,  0.22f, 0.32f,   0.66f, 0.76f,   20.f, 10.f, 0.00f, 0.92f, 0.97f},
    {"Pastel",   0.20f, 0.27f,   0.015f, 0.040f,  0.06f, 0.095f,  0.82f, 0.88f,   15.f, 8.f,  0.00f, 0.90f, 0.95f},
    {"Deep",     0.20f, 0.30f,   0.060f, 0.100f,  0.11f, 0.17f,   0.75f, 0.83f,   12.f, 8.f,  0.15f, 0.90f, 0.95f},
    {"Duotone",  0.13f, 0.21f,   0.030f, 0.060f,  0.13f, 0.20f,   0.72f, 0.80f,   0.f,  6.f,  0.45f, 0.89f, 0.94f},
    {"Wild",     0.12f, 0.22f,   0.020f, 0.070f,  0.15f, 0.24f,   0.70f, 0.80f,   45.f, 18.f, 0.00f, 0.89f, 0.95f},
    {"Stark",    0.00f, 0.06f,   0.000f, 0.015f,  0.17f, 0.23f,   0.76f, 0.84f,   8.f,  6.f,  0.00f, 0.96f, 1.00f},
    {"Umber",    0.15f, 0.22f,   0.030f, 0.050f,  0.11f, 0.17f,   0.72f, 0.80f,   10.f, 8.f,  0.20f, 0.88f, 0.93f, 60.f},
};
constexpr Mood kLight[] = {
    {"Soft",     0.965f, 0.99f,  0.004f, 0.021f,  0.10f, 0.17f,   0.52f, 0.60f,   10.f, 7.f,  0.00f, 0.24f, 0.32f},
    {"Pastel",   0.93f, 0.965f,  0.030f, 0.060f,  0.10f, 0.15f,   0.52f, 0.60f,   15.f, 8.f,  0.00f, 0.22f, 0.30f},
    {"Vivid",    0.97f, 0.995f,  0.004f, 0.020f,  0.19f, 0.27f,   0.50f, 0.58f,   15.f, 8.f,  0.00f, 0.18f, 0.26f},
    {"Sepia",    0.92f, 0.96f,   0.030f, 0.050f,  0.09f, 0.14f,   0.48f, 0.56f,   10.f, 6.f,  0.20f, 0.26f, 0.34f, 78.f},
    {"Duotone",  0.95f, 0.985f,  0.020f, 0.045f,  0.12f, 0.19f,   0.50f, 0.58f,   0.f,  6.f,  0.45f, 0.22f, 0.30f},
    {"Wild",     0.94f, 0.985f,  0.015f, 0.050f,  0.14f, 0.22f,   0.50f, 0.58f,   45.f, 18.f, 0.00f, 0.20f, 0.30f},
    {"Stark",    0.99f, 1.00f,   0.000f, 0.008f,  0.16f, 0.22f,   0.44f, 0.52f,   8.f,  6.f,  0.00f, 0.08f, 0.16f},
};

/// `from` turned toward `to` by `t` of the shorter way round
float toward(float from, float to, float t) {
    const float d = std::fmod(to - from + 540.0f, 360.0f) - 180.0f;
    return from + d * t;
}
}  // namespace

std::size_t mood_count(bool light) { return light ? std::size(kLight) : std::size(kDark); }

Generated generate(std::uint64_t seed, bool light, std::optional<float> hue, int mood) {
    Rng r{seed};
    const std::size_t n = mood_count(light);
    const std::size_t mi = mood >= 0 ? static_cast<std::size_t>(mood) % n : static_cast<std::size_t>(r.next() % n);
    const Mood& md = light ? kLight[mi] : kDark[mi];
    const float tint = hue ? std::fmod(*hue + 360.0f, 360.0f)
                     : md.hue >= 0.0f ? md.hue + r.uniform(-12.0f, 12.0f)
                                      : r.uniform(0.0f, 360.0f);
    const float vivid = r.uniform(md.vivid_lo, md.vivid_hi);   // how much colour the six have
    const float turn = r.uniform(-md.turn, md.turn);            // the whole wheel turned: no two alike
    const float wash = r.uniform(md.wash_lo, md.wash_hi) + (hue ? 0.015f : 0.0f);   // the paper's tint ("from this colour": more of it)
    const float pull = std::min(md.pull * r.uniform(0.8f, 1.25f), 0.6f);
    const auto lch = [](float l, float c, float h) { return rgb_of(Lch{std::clamp(l, 0.0f, 1.0f), std::max(c, 0.0f), std::fmod(h + 720.0f, 360.0f)}); };
    Palette p;
    // a tone of the paper's tint at `target`:1 on it: measured, not guessed
    const auto at = [&](float from, float chroma, float target, bool up) {
        for (float l = from; l >= 0.0f && l <= 1.0f; l += up ? 0.004f : -0.004f)
            if (const std::uint32_t c = lch(l, chroma, tint); wcag(c, p.bg) >= target) return c;
        return lch(up ? 1.0f : 0.0f, chroma, tint);
    };
    const float paper = r.uniform(md.paper_lo, md.paper_hi);
    const float body = r.uniform(md.body_lo, md.body_hi);   // the six's lightness
    const float lift_to = light ? 0.05f : 0.07f;            // the brights' step
    p.bg = lch(paper, wash, tint);
    if (!light) {
        p.fg = lch(r.uniform(md.text_lo, md.text_hi), wash * 0.7f, tint);
        p.ansi[0] = at(paper, wash * 1.3f, r.uniform(1.25f, 1.4f), true);   // black: a step off the paper (programs' dark surfaces)
        p.ansi[8] = at(paper, wash * 1.3f, r.uniform(2.5f, 3.1f), true);    // bright black: comments, suggestions, dim text
        p.ansi[7] = lch(0.80f, wash, tint);
        p.ansi[15] = lch(0.96f, wash * 0.5f, tint);
    } else {
        p.fg = lch(r.uniform(md.text_lo, md.text_hi), wash * 1.4f + 0.01f, tint);
        p.ansi[0] = lch(0.30f, wash * 1.4f + 0.01f, tint);
        p.ansi[8] = at(paper, wash * 1.3f, r.uniform(2.6f, 3.0f), false);
        p.ansi[7] = at(paper, wash, r.uniform(1.2f, 1.35f), false);          // white: a surface just off a light paper
        p.ansi[15] = lch(std::min(paper, 0.94f), wash * 0.6f, tint);
    }
    // red, green, yellow, blue, magenta, cyan: where each reads as itself,
    // then turned, shaken and drawn toward the paper as the mood says
    static constexpr float kHues[6] = {27.0f, 145.0f, 92.0f, 258.0f, 330.0f, 200.0f};
    float hues[6];
    for (int i = 0; i < 6; ++i) {
        hues[i] = toward(kHues[i] + turn + r.uniform(-md.jitter, md.jitter), tint, pull);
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
    // a name: the mood, then the paper's hue -- never a catalogue scheme's
    static constexpr std::string_view kTints[] = {"Rose", "Ember", "Amber", "Citrine", "Moss", "Jade", "Lagoon", "Harbor", "Indigo", "Orchid", "Berry", "Rose"};
    const auto tint_word = kTints[static_cast<std::size_t>(std::clamp(std::fmod(tint + 360.0f, 360.0f) / 30.0f, 0.0f, 11.0f))];
    return {p, std::string{md.word} + " " + std::string{tint_word}};
}

}  // namespace hand::theme
