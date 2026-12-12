#include "image_check.h"

#include <cctype>

namespace nexus {
namespace {

std::uint32_t be16(std::string_view b, std::size_t at) {
    return (std::uint32_t(std::uint8_t(b[at])) << 8) | std::uint8_t(b[at + 1]);
}
std::uint32_t be32(std::string_view b, std::size_t at) {
    return (be16(b, at) << 16) | be16(b, at + 2);
}
std::uint32_t le16(std::string_view b, std::size_t at) {
    return std::uint32_t(std::uint8_t(b[at])) | (std::uint32_t(std::uint8_t(b[at + 1])) << 8);
}
std::uint32_t le24(std::string_view b, std::size_t at) {
    return le16(b, at) | (std::uint32_t(std::uint8_t(b[at + 2])) << 16);
}

// The extent a JPEG's first start-of-frame gives, walking its markers from the start of the image.
bool jpegExtent(std::string_view b, std::uint32_t* w, std::uint32_t* h) {
    std::size_t at = 2;
    while (at + 4 <= b.size()) {
        if (std::uint8_t(b[at]) != 0xff) return false;
        const std::uint8_t marker = std::uint8_t(b[at + 1]);
        if (marker == 0xff) { ++at; continue; }                     // fill bytes
        if (marker == 0xd8 || (marker >= 0xd0 && marker <= 0xd7) || marker == 0x01) { at += 2; continue; }
        if (marker == 0xd9 || marker == 0xda) return false;         // end or scan before any frame
        const std::uint32_t length = be16(b, at + 2);
        if (length < 2) return false;
        const bool frame = marker >= 0xc0 && marker <= 0xcf && marker != 0xc4 && marker != 0xc8 && marker != 0xcc;
        if (frame) {
            if (at + 9 > b.size() || length < 7) return false;
            *h = be16(b, at + 5);
            *w = be16(b, at + 7);
            return true;
        }
        at += 2 + length;
    }
    return false;
}

bool webpExtent(std::string_view b, std::uint32_t* w, std::uint32_t* h) {
    if (b.size() < 30) return false;
    const auto chunk = b.substr(12, 4);
    if (chunk == "VP8X") {
        *w = le24(b, 24) + 1;
        *h = le24(b, 27) + 1;
        return true;
    }
    if (chunk == "VP8 ") {
        if (std::uint8_t(b[23]) != 0x9d || std::uint8_t(b[24]) != 0x01 || std::uint8_t(b[25]) != 0x2a) return false;
        *w = le16(b, 26) & 0x3fff;
        *h = le16(b, 28) & 0x3fff;
        return true;
    }
    if (chunk == "VP8L") {
        if (std::uint8_t(b[20]) != 0x2f) return false;
        const std::uint32_t bits = le16(b, 21) | (le16(b, 23) << 16);
        *w = (bits & 0x3fff) + 1;
        *h = ((bits >> 14) & 0x3fff) + 1;
        return true;
    }
    return false;
}

bool looksLikeSvg(std::string_view b) {
    std::size_t at = 0;
    if (b.starts_with("\xef\xbb\xbf")) at = 3;
    while (at < b.size() && std::isspace(static_cast<unsigned char>(b[at]))) ++at;
    const auto rest = b.substr(at, 256);
    return rest.starts_with("<?xml") || rest.starts_with("<svg") || rest.starts_with("<!DOCTYPE svg") ||
        rest.find("<svg") != std::string_view::npos;
}

} // namespace

ImageKind sniffImage(std::string_view b) {
    if (b.size() >= 8 && b.substr(0, 8) == std::string_view("\x89PNG\r\n\x1a\n", 8)) return ImageKind::Png;
    if (b.size() >= 3 && b.substr(0, 3) == "\xff\xd8\xff") return ImageKind::Jpeg;
    if (b.size() >= 6 && (b.substr(0, 6) == "GIF87a" || b.substr(0, 6) == "GIF89a")) return ImageKind::Gif;
    if (b.size() >= 12 && b.substr(0, 4) == "RIFF" && b.substr(8, 4) == "WEBP") return ImageKind::Webp;
    return ImageKind::None;
}

std::string_view imageMediaType(ImageKind kind) {
    switch (kind) {
    case ImageKind::Png: return "image/png";
    case ImageKind::Jpeg: return "image/jpeg";
    case ImageKind::Gif: return "image/gif";
    case ImageKind::Webp: return "image/webp";
    case ImageKind::None: break;
    }
    return {};
}

bool checkImage(std::string_view b, ImageFacts* facts, std::string* why) {
    ImageFacts ignoredFacts;
    std::string ignoredWhy;
    if (!facts) facts = &ignoredFacts;
    if (!why) why = &ignoredWhy;
    *facts = {};
    if (b.empty()) {
        *why = "the file is empty";
        return false;
    }
    if (b.size() > kMaxImageBytes) {
        *why = "it is " + std::to_string(b.size()) + " bytes, past the " + std::to_string(kMaxImageBytes / (1024 * 1024)) +
            " MiB an image in a reply may be";
        return false;
    }
    const ImageKind kind = sniffImage(b);
    if (kind == ImageKind::None) {
        *why = looksLikeSvg(b) ? "it is SVG, which is not shown (it can carry script); export it as PNG" :
            "its bytes are not a PNG, JPEG, GIF or WebP image (whatever its name says)";
        return false;
    }
    std::uint32_t w = 0, h = 0;
    bool known = false;
    switch (kind) {
    case ImageKind::Png:
        known = b.size() >= 24 && b.substr(12, 4) == "IHDR";
        if (known) { w = be32(b, 16); h = be32(b, 20); }
        break;
    case ImageKind::Gif:
        known = b.size() >= 10;
        if (known) { w = le16(b, 6); h = le16(b, 8); }
        break;
    case ImageKind::Jpeg: known = jpegExtent(b, &w, &h); break;
    case ImageKind::Webp: known = webpExtent(b, &w, &h); break;
    case ImageKind::None: break;
    }
    if (!known || w == 0 || h == 0) {
        *why = std::string("its ") + std::string(imageMediaType(kind).substr(6)) + " header is damaged: no size could be read";
        return false;
    }
    if (w > kMaxImageSide || h > kMaxImageSide || std::uint64_t(w) * h > kMaxImagePixels) {
        *why = "it is " + std::to_string(w) + " x " + std::to_string(h) + " pixels, past the " +
            std::to_string(kMaxImageSide) + " a side and " + std::to_string(kMaxImagePixels / (1024 * 1024)) +
            " million pixels an image in a reply may be";
        return false;
    }
    facts->kind = kind;
    facts->width = w;
    facts->height = h;
    return true;
}

} // namespace nexus
