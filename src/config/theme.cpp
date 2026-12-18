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

}  // namespace hand::theme
