#pragma once
// hand::theme — the colour maths behind the Theme page: a palette's slots,
// Oklch picking with gamut mapping, contrast (WCAG 2 and APCA), and the
// page's tools (fix contrast, brights from normals). Pure functions over
// Palette: the page draws them, the self-test checks them.

#include <hand/core/palette.hpp>

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace hand::theme {

/// A palette's editable colours: the 16 ANSI, then the scheme's own.
enum Slot : int {
    kFg = 16, kBg, kCursor, kCursorText, kSelection, kSelectionText,
    kSlots
};

[[nodiscard]] std::string_view slot_name(int slot);    ///< "Background", "Red", "Bright red", ...
[[nodiscard]] std::string_view slot_key(int slot);     ///< short: "bg", "1", "9" ...
/// The colour a slot shows: an unset cursor text / selection text resolved
/// to what is drawn instead (the paper; the text's own colour = fg).
[[nodiscard]] std::uint32_t slot_get(const Palette& p, int slot);
/// Whether the slot holds a colour of its own (cursor text and selection
/// text may follow others).
[[nodiscard]] bool slot_set(const Palette& p, int slot);
void slot_put(Palette& p, int slot, std::uint32_t rgb);
/// Back to following (cursor text, selection text); others keep `rgb`.
void slot_unset(Palette& p, int slot);
/// The colour a slot is read against, for its contrast: text on the paper,
/// the paper under the text, cursor text on the cursor, selection text on
/// the selection.
[[nodiscard]] std::uint32_t slot_ground(const Palette& p, int slot);

/// Oklch: L 0..1, C 0..~0.37, h degrees.
struct Lch { float l = 0.0f, c = 0.0f, h = 0.0f; };
[[nodiscard]] Lch lch_of(std::uint32_t rgb);
/// Whether an Oklch colour is inside sRGB.
[[nodiscard]] bool in_gamut(Lch v);
/// An Oklch colour as 0xRRGGBB, its chroma reduced until it fits sRGB
/// (lightness and hue kept: the CSS Color 4 way, by bisection).
[[nodiscard]] std::uint32_t rgb_of(Lch v);
/// The most chroma sRGB has at this lightness and hue.
[[nodiscard]] float max_chroma(float l, float h);

[[nodiscard]] float wcag(std::uint32_t a, std::uint32_t b);       ///< WCAG 2 contrast ratio, 1..21
[[nodiscard]] float apca(std::uint32_t text, std::uint32_t bg);   ///< APCA-W3 0.0.98G Lc, about -108..106

/// Every ANSI colour (but the blacks and whites, 0 7 8 15, which a scheme
/// may set near its paper on purpose) lifted to at least `ansi` on the
/// paper, and the text to `text`, hue kept (Oklch lightness only).
[[nodiscard]] Palette fix_contrast(Palette p, float text = 4.5f, float ansi = 3.0f);
/// Bright 9..14 from normal 1..6: the same hue a step further from the paper.
[[nodiscard]] Palette brights_from_normals(Palette p);
/// `light` from the paper.
void settle(Palette& p);

/// On a dark scheme black and bright black are SURFACES as much as colours:
/// programs paint backgrounds with them (cmatrix: black; btop, fzf, lazygit,
/// rockbottom: meter grooves, selected rows, headers in bright black). Well-
/// made dark schemes keep black about 1.3:1 on the paper and bright black
/// 2-3:1 (Catppuccin 2.5, Dracula 3.0, Nord 2.1); past these each of those
/// surfaces is a light slab.
inline constexpr float kBlackMax = 3.0f, kBrightBlackMax = 3.2f;   // past Dracula's 3.0; 4.2:1 reads as a slab
struct Surfaces { bool black = false, bright_black = false; };   ///< which is too light to be one
[[nodiscard]] Surfaces surfaces(const Palette& p);
/// Each one that is too light brought toward the paper (its tint kept):
/// black to 1.3:1, bright black to 2.2:1, Nord's (still readable as dim text).
void settle_surfaces(Palette& p);

/// Okhsv (Ottosson): the picker's square -- hue degrees, saturation and
/// value 0..1, every one of them a colour sRGB has.
struct Hsv { float h = 0.0f, s = 0.0f, v = 0.0f; };
/// A colour in Okhsv; a grey keeps `keep_h` (it has no hue of its own).
[[nodiscard]] Hsv hsv_of(std::uint32_t rgb, float keep_h = 0.0f);
[[nodiscard]] std::uint32_t rgb_of(Hsv v);

/// A whole scheme from a seed: a tinted paper and text, black and white a
/// step off them, the six colours where each reads as itself at one
/// lightness and chroma, brights a step on, a cursor and selection in an
/// accent, every colour readable (fix_contrast). `hue`: the paper's tint
/// ("from this colour"); else the seed's. Light or dark as asked.
struct Generated { Palette pal; std::string name; };
[[nodiscard]] Generated generate(std::uint64_t seed, bool light, std::optional<float> hue = std::nullopt);

/// A scheme pasted from anywhere: hand.vibe's themes block, kitty, Ghostty,
/// Alacritty (TOML or YAML), Windows Terminal (JSON), Xresources, base16
/// (YAML), or an iTerm2 .itermcolors file. Needs
/// the text, the paper and the eight normal colours; the brights default to
/// the normals, the cursor to the text, the selection to a mix of the two.
struct Imported {
    Palette     pal;
    std::string name;     ///< as the text names it ("" when it does not)
    std::string format;   ///< what it was read as: "kitty", "iTerm2", ...
};
[[nodiscard]] std::optional<Imported> parse_scheme(std::string_view text);
/// A theme as hand.vibe writes it (themes { "name" { ... } }): what Copy
/// puts on the clipboard; parse_scheme reads it back.
[[nodiscard]] std::string to_vibe(std::string_view name, std::string_view base, const Palette& p);

}  // namespace hand::theme
