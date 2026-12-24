#pragma once

// A PNG decoder, area-average scaler and encoder with no library behind them: the last resort for scaling a pasted
// picture on a machine with no image tool (v1.0.80: drivers/claude/src/png.ts). Every PNG the standard allows is read:
// each colour type and bit depth, a palette and its transparency, Adam7. What is written is 8-bit RGB, or RGBA when a
// pixel is not opaque.
//
// Pure functions of their arguments (no state, clock, file or lock): any thread may call them. A large picture takes
// up to a second or so, so never the engine's event loop.

#include "status.h"

#include <cstddef>
#include <cstdint>
#include <vector>

namespace nexus::app::drivers {

struct Rgba {
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    std::vector<std::uint8_t> data; // 4 bytes a pixel (R, G, B, A; not premultiplied), row after row
};

// The image a PNG holds. The bytes may be hostile: anything wrong is refused with v1's words and `out` is left as it
// was. Memory is bounded by the size the header names (at most max_pixels), and a header naming more than the file's
// compressed bytes could ever inflate to is refused before anything is allocated for it. Chunk CRCs are not checked
// (nor does v1); the pixels' Adler-32 is. Pixel data past what the size needs is not read, so not checked either.
// Failed when memory runs out; throws nothing.
Status decode_png(const std::uint8_t* data, std::size_t size, Rgba& out,
                  std::uint64_t max_pixels = 64ull * 1024 * 1024);

// `image` scaled down to width x height (each no larger than the image's), each pixel the alpha-weighted average of
// the source area it covers. An empty image when a size is 0 or `data` is not width * height * 4 bytes.
// Throws only std::bad_alloc.
Rgba scale_down(const Rgba& image, std::uint32_t width, std::uint32_t height);

// `image` as a PNG; empty when a size is 0 or over the standard's 2^31 - 1, or `data` is not width * height * 4 bytes.
// Throws only std::bad_alloc.
std::vector<std::uint8_t> encode_png(const Rgba& image);

} // namespace nexus::app::drivers
