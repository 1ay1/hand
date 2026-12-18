#pragma once
// hand::Palette — the terminal's colours: 16 ANSI plus default ink, paper,
// cursor, cursor text and selection, as 0xRRGGBB. A core type: the VT engine
// paints with it; config/ only decides which one (the scheme catalogue, or a
// theme of the user's own).

#include <cstdint>

namespace hand {

/// "Not set" for the optional colours: no 0xRRGGBB has a bit above 24.
inline constexpr std::uint32_t kNoColor = 0xFF000000u;

struct Palette {
    std::uint32_t fg = 0xABB2BF, bg = 0x282C34, cursor = 0x74ADE8, selection = 0x3E4451;
    std::uint32_t cursor_text = kNoColor;    ///< the glyph under a block cursor; unset: the paper
    std::uint32_t selection_fg = kNoColor;   ///< text inside the selection; unset: its own colour
    std::uint32_t ansi[16] = {0x282C34, 0xE06C75, 0x98C379, 0xE5C07B, 0x61AFEF, 0xC678DD, 0x56B6C2, 0xABB2BF,
                              0x5C6370, 0xE06C75, 0x98C379, 0xE5C07B, 0x61AFEF, 0xC678DD, 0x56B6C2, 0xFFFFFF};
    bool light = false;

    [[nodiscard]] std::uint32_t cursor_text_or_bg() const noexcept { return cursor_text == kNoColor ? bg : cursor_text; }
    friend bool operator==(const Palette&, const Palette&) = default;
};

}  // namespace hand
