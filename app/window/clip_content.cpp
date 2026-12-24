#include "clip_content.h"

#include <cstdint>

namespace nexus::app::window {

namespace {

std::string named(const ClipImage& image) {
    return image.alt.empty() ? image.path : image.alt + " (" + image.path + ")";
}

void appendTextHtml(std::string& html, std::string_view text) {
    // Each paragraph (a blank line apart) a <p>; a line break inside one a <br>.
    std::size_t start = 0;
    while (start <= text.size()) {
        auto end = text.find("\n\n", start);
        if (end == std::string_view::npos) end = text.size();
        std::string_view paragraph = text.substr(start, end - start);
        while (!paragraph.empty() && paragraph.front() == '\n') paragraph.remove_prefix(1);
        while (!paragraph.empty() && paragraph.back() == '\n') paragraph.remove_suffix(1);
        if (!paragraph.empty()) {
            html += "<p>";
            std::size_t at = 0;
            for (;;) {
                const auto nl = paragraph.find('\n', at);
                html += htmlEscape(paragraph.substr(at, nl == std::string_view::npos ? nl : nl - at));
                if (nl == std::string_view::npos) break;
                html += "<br>";
                at = nl + 1;
            }
            html += "</p>";
        }
        if (end == text.size()) break;
        start = end + 2;
    }
}

void appendImageHtml(std::string& html, const ClipImage& image, std::string_view pattern) {
    const auto type = imageMediaType(image.bytes ? sniffImage(*image.bytes) : ImageKind::None);
    if (!image.bytes || type.empty()) {
        html += "<p>" + htmlEscape(imageClipText(image, pattern)) + "</p>";
        return;
    }
    html += "<p><img src=\"data:";
    html += type;
    html += ";base64," + base64(*image.bytes) + "\" alt=\"" + htmlEscape(image.alt.empty() ? image.path : image.alt) +
        "\"></p>";
}

constexpr std::string_view kHtmlStart = "<meta charset=\"utf-8\"><div>";
constexpr std::string_view kHtmlEnd = "</div>";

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

std::string imageClipText(const ClipImage& image, std::string_view pattern) {
    std::string out;
    const std::string name = named(image);
    for (std::size_t i = 0; i < pattern.size();) {
        if (pattern.compare(i, 7, "{image}") == 0) {
            out += name;
            i += 7;
        } else {
            out += pattern[i++];
        }
    }
    return out;
}

ClipContent clipOfPieces(const std::vector<ClipPiece>& pieces, std::string_view pattern) {
    ClipContent out;
    bool images = false;
    std::string html;
    for (const auto& piece : pieces) {
        const std::string text = piece.image ? imageClipText(*piece.image, pattern) : piece.text;
        if (text.empty()) continue;
        if (!out.text.empty()) out.text += "\n\n";
        out.text += text;
        if (piece.image) {
            images = true;
            appendImageHtml(html, *piece.image, pattern);
        } else {
            appendTextHtml(html, piece.text);
        }
    }
    if (images) out.html = std::string(kHtmlStart) + html + std::string(kHtmlEnd);
    return out;
}

ClipContent clipOfImage(const ClipImage& image, std::string_view pattern) {
    ClipContent out = clipOfPieces({ClipPiece{{}, image}}, pattern);
    out.image = image.bytes;
    return out;
}

std::string imageFileName(const ClipImage& image) {
    const auto slash = image.path.find_last_of('/');
    std::string name = slash == std::string::npos ? image.path : image.path.substr(slash + 1);
    bool fine = !name.empty() && name != "." && name != ".." && name.size() <= 255;
    for (const unsigned char c : name)
        if (c < 32 || c == 127 || c == '\\') fine = false;
    if (fine) return name;
    const auto kind = image.bytes ? sniffImage(*image.bytes) : ImageKind::None;
    switch (kind) {
    case ImageKind::Png: return "image.png";
    case ImageKind::Jpeg: return "image.jpg";
    case ImageKind::Gif: return "image.gif";
    case ImageKind::Webp: return "image.webp";
    case ImageKind::None: break;
    }
    return "image";
}

std::string base64(std::string_view bytes) {
    static constexpr char kDigits[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve((bytes.size() + 2) / 3 * 4);
    std::size_t i = 0;
    for (; i + 3 <= bytes.size(); i += 3) {
        const unsigned v = (unsigned(std::uint8_t(bytes[i])) << 16) | (unsigned(std::uint8_t(bytes[i + 1])) << 8) |
            std::uint8_t(bytes[i + 2]);
        out += kDigits[(v >> 18) & 63];
        out += kDigits[(v >> 12) & 63];
        out += kDigits[(v >> 6) & 63];
        out += kDigits[v & 63];
    }
    if (const std::size_t rest = bytes.size() - i) {
        unsigned v = unsigned(std::uint8_t(bytes[i])) << 16;
        if (rest == 2) v |= unsigned(std::uint8_t(bytes[i + 1])) << 8;
        out += kDigits[(v >> 18) & 63];
        out += kDigits[(v >> 12) & 63];
        out += rest == 2 ? kDigits[(v >> 6) & 63] : '=';
        out += '=';
    }
    return out;
}

std::string htmlEscape(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    for (const char c : text) {
        switch (c) {
        case '&': out += "&amp;"; break;
        case '<': out += "&lt;"; break;
        case '>': out += "&gt;"; break;
        case '"': out += "&quot;"; break;
        default: out += c;
        }
    }
    return out;
}

std::vector<std::string> originalImageTypes(ImageKind kind, ClipPlatform platform) {
    if (platform == ClipPlatform::Mac) {
        switch (kind) {
        case ImageKind::Png: return {"public.png"};
        case ImageKind::Jpeg: return {"public.jpeg"};
        case ImageKind::Gif: return {"com.compuserve.gif"};
        case ImageKind::Webp: return {"org.webmproject.webp"};
        case ImageKind::None: break;
        }
    } else if (platform == ClipPlatform::Windows) {
        // The registered formats Office, browsers and Paint.NET read beside CF_DIBV5.
        switch (kind) {
        case ImageKind::Png: return {"PNG"};
        case ImageKind::Jpeg: return {"JFIF"};
        case ImageKind::Gif: return {"GIF"};
        case ImageKind::Webp: break;
        case ImageKind::None: break;
        }
    }
    return {};
}

}  // namespace nexus::app::window
