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
std::uint32_t le32(std::string_view b, std::size_t at) {
    return le16(b, at) | (le16(b, at + 2) << 16);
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

bool webpBitstreamExtent(std::string_view b, std::string_view fourcc, std::size_t payload, std::size_t size,
        std::uint32_t* w, std::uint32_t* h) {
    if (fourcc == "VP8 ") {
        if (size < 10 || payload + 10 > b.size()) return false;
        if (std::uint8_t(b[payload + 3]) != 0x9d || std::uint8_t(b[payload + 4]) != 0x01 ||
                std::uint8_t(b[payload + 5]) != 0x2a)
            return false;
        *w = le16(b, payload + 6) & 0x3fff;
        *h = le16(b, payload + 8) & 0x3fff;
        return *w > 0 && *h > 0;
    }
    if (fourcc == "VP8L") {
        if (size < 5 || payload + 5 > b.size()) return false;
        if (std::uint8_t(b[payload]) != 0x2f) return false;
        const std::uint32_t bits = le32(b, payload + 1);
        *w = (bits & 0x3fff) + 1;
        *h = ((bits >> 14) & 0x3fff) + 1;
        return *w > 0 && *h > 0;
    }
    return false;
}

bool webpExtent(std::string_view b, std::uint32_t* w, std::uint32_t* h) {
    if (b.size() < 20) return false;
    const auto first = b.substr(12, 4);
    const std::uint32_t firstSize = le32(b, 16);
    if (first == "VP8 " || first == "VP8L") {
        // Use the actual remaining bytes when header-only test fixtures have a dummy RIFF chunk size.
        return webpBitstreamExtent(b, first, 20, b.size() - 20, w, h);
    }
    if (first != "VP8X") return false;
    if (b.size() < 30 || firstSize < 10) return false;
    std::uint32_t maxW = le24(b, 24) + 1;
    std::uint32_t maxH = le24(b, 27) + 1;
    auto record = [&](std::uint32_t fw, std::uint32_t fh) {
        if (fw > maxW) maxW = fw;
        if (fh > maxH) maxH = fh;
        return fw <= kMaxImageSide && fh <= kMaxImageSide && std::uint64_t(fw) * fh <= kMaxImagePixels;
    };
    const std::size_t padded = std::size_t(firstSize) + (firstSize & 1u);
    if (padded > b.size() - 20) return false;
    std::size_t at = 20 + padded;
    while (at + 8 <= b.size()) {
        const auto fourcc = b.substr(at, 4);
        const std::uint32_t chunkSize = le32(b, at + 4);
        const std::size_t payload = at + 8;
        if (chunkSize > b.size() - payload) return false;
        if (fourcc == "VP8 " || fourcc == "VP8L") {
            std::uint32_t fw = 0, fh = 0;
            if (!webpBitstreamExtent(b, fourcc, payload, chunkSize, &fw, &fh)) return false;
            record(fw, fh);
        } else if (fourcc == "ANMF") {
            if (chunkSize < 16) return false;
            const std::uint32_t fx = le24(b, payload) * 2;
            const std::uint32_t fy = le24(b, payload + 3) * 2;
            const std::uint32_t fw = le24(b, payload + 6) + 1;
            const std::uint32_t fh = le24(b, payload + 9) + 1;
            record(fx + fw, fy + fh);
            std::size_t sub = payload + 16;
            const std::size_t end = payload + chunkSize;
            while (sub + 8 <= end) {
                const auto subFourcc = b.substr(sub, 4);
                const std::uint32_t subSize = le32(b, sub + 4);
                const std::size_t subPayload = sub + 8;
                if (subSize > end - subPayload) return false;
                if (subFourcc == "VP8 " || subFourcc == "VP8L") {
                    std::uint32_t sw = 0, sh = 0;
                    if (!webpBitstreamExtent(b, subFourcc, subPayload, subSize, &sw, &sh)) return false;
                    record(fx + sw, fy + sh);
                }
                const std::size_t subPadded = std::size_t(subSize) + (subSize & 1u);
                if (subPadded > end - subPayload) break;
                sub = subPayload + subPadded;
            }
        }
        const std::size_t chunkPadded = std::size_t(chunkSize) + (chunkSize & 1u);
        if (chunkPadded > b.size() - payload) break;
        at = payload + chunkPadded;
    }
    *w = maxW;
    *h = maxH;
    return true;
}

bool gifExtent(std::string_view b, std::uint32_t* w, std::uint32_t* h) {
    if (b.size() < 13) return false;
    std::uint32_t maxW = le16(b, 6);
    std::uint32_t maxH = le16(b, 8);
    if (maxW == 0 || maxH == 0) return false;
    const std::uint8_t packed = static_cast<std::uint8_t>(b[10]);
    std::size_t at = 13;
    if ((packed & 0x80u) != 0) {
        const std::size_t gctBytes = std::size_t{3} * (std::size_t{1} << ((packed & 0x07u) + 1));
        if (gctBytes > b.size() - at) return false;
        at += gctBytes;
    }
    auto skipSubBlocks = [&]() {
        while (at < b.size()) {
            const std::size_t len = static_cast<std::uint8_t>(b[at++]);
            if (len == 0) return true;
            if (len > b.size() - at) return false;
            at += len;
        }
        return false;
    };
    while (at < b.size()) {
        const std::uint8_t intro = static_cast<std::uint8_t>(b[at++]);
        if (intro == 0x3b) break;
        if (intro == 0x00) continue;
        if (intro == 0x21) {
            if (at >= b.size()) return false;
            ++at;
            if (!skipSubBlocks()) return false;
        } else if (intro == 0x2c) {
            if (at + 9 > b.size()) return false;
            const std::uint32_t left = le16(b, at);
            const std::uint32_t top = le16(b, at + 2);
            const std::uint32_t fw = le16(b, at + 4);
            const std::uint32_t fh = le16(b, at + 6);
            const std::uint8_t lct = static_cast<std::uint8_t>(b[at + 8]);
            at += 9;
            if (fw == 0 || fh == 0) return false;
            if (left + fw > maxW) maxW = left + fw;
            if (top + fh > maxH) maxH = top + fh;
            if ((lct & 0x80u) != 0) {
                const std::size_t lctBytes = std::size_t{3} * (std::size_t{1} << ((lct & 0x07u) + 1));
                if (lctBytes > b.size() - at) return false;
                at += lctBytes;
            }
            if (at >= b.size()) return false;
            ++at; // LZW minimum code size
            if (!skipSubBlocks()) return false;
        } else {
            return false;
        }
    }
    *w = maxW;
    *h = maxH;
    return true;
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
        known = gifExtent(b, &w, &h);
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
