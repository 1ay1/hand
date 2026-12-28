#pragma once
// hand::cut_text — text shortened for a label, never through a character.

#include <cstddef>
#include <string>

namespace hand {

/// `s`, or its beginning and an ellipsis when it is longer than `max` bytes.
/// Cut between UTF-8 characters: half of one draws as a box, and a desktop's
/// notification service refuses the whole message.
[[nodiscard]] inline std::string cut_text(std::string s, std::size_t max) {
    if (s.size() <= max) return s;
    std::size_t n = max > 0 ? max - 1 : 0;
    while (n > 0 && (static_cast<unsigned char>(s[n]) & 0xC0) == 0x80) --n;
    s.resize(n);
    return s + "\u2026";
}

}  // namespace hand
