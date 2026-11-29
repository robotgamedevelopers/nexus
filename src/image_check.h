// What an image's bytes are, read from the bytes alone (never from a file name): the four raster formats nexus shows in
// a conversation, PNG, JPEG, GIF and WebP, each known by its magic bytes, and the extent its header gives. SVG is
// never one of them: it can carry script and fetch other files, and nothing here rasterises it. No OS, no Prax, no time:
// nexus-server checks a reply's image with it before the bytes leave the server (server/reply_image.h), and the window
// checks them again when they arrive (reply_images.h).

#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace nexus {

enum class ImageKind { None, Png, Jpeg, Gif, Webp };

// The caps on one image a reply shows: its bytes, each side, and its pixels (a decoded image takes four bytes each).
inline constexpr std::size_t kMaxImageBytes = 10 * 1024 * 1024;
inline constexpr std::uint32_t kMaxImageSide = 8192;
inline constexpr std::uint64_t kMaxImagePixels = 32ull * 1024 * 1024;

struct ImageFacts {
    ImageKind kind = ImageKind::None;
    std::uint32_t width = 0, height = 0;
};

// The kind the magic bytes say, or None.
ImageKind sniffImage(std::string_view bytes);
// "image/png" and the rest; empty for None.
std::string_view imageMediaType(ImageKind kind);

// Whether `bytes` are one image nexus shows: a known kind by its magic bytes, a header that gives an extent, within
// the caps above. False with the reason, in words a person reads under the image's place, otherwise.
bool checkImage(std::string_view bytes, ImageFacts* facts, std::string* why);

} // namespace nexus
