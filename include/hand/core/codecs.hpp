// codecs.hpp -- the picture formats the system can decode, for inline images.
//
// iTerm2's protocol (OSC 1337 File=) sends a file as it is: a PNG, a JPEG, a
// GIF, a WebP. mayag decodes PNG itself (the app wires it); JPEG, WebP and
// GIF come from the system's own libraries (libturbojpeg, libwebp, giflib),
// loaded the first time one is needed, so hand neither links them nor fails
// without them. An animated GIF comes back as every frame, composed as a
// browser shows it, with its delay.

#pragma once

#include <cstdint>
#include <span>
#include <vector>

namespace hand::codecs {

struct Frames {
    int width = 0, height = 0;
    std::vector<std::vector<std::uint8_t>> rgba;   ///< straight RGBA8, top-down, one per frame
    std::vector<int> delay_ms;                     ///< each frame's display time
};

/// Decode a JPEG, WebP or GIF through the system's libraries; false if none
/// is there or none takes the bytes.
bool decode_system(std::span<const std::uint8_t> bytes, Frames& out);

}  // namespace hand::codecs
