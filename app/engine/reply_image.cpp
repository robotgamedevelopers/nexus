#include "app/engine/reply_image.h"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <climits>
#include <cstdlib>

#if !defined(_WIN32)
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace nexus::app::engine {
namespace {

using Bytes = std::vector<std::uint8_t>;

std::uint32_t be16(const Bytes& b, std::size_t at) { return (std::uint32_t(b[at]) << 8) | b[at + 1]; }
std::uint32_t be32(const Bytes& b, std::size_t at) { return (be16(b, at) << 16) | be16(b, at + 2); }
std::uint32_t le16(const Bytes& b, std::size_t at) { return std::uint32_t(b[at]) | (std::uint32_t(b[at + 1]) << 8); }
std::uint32_t le24(const Bytes& b, std::size_t at) { return le16(b, at) | (std::uint32_t(b[at + 2]) << 16); }
std::uint32_t le32(const Bytes& b, std::size_t at) { return le16(b, at) | (le16(b, at + 2) << 16); }

bool same(const Bytes& b, std::size_t at, std::string_view s) {
    return at + s.size() <= b.size() && std::equal(s.begin(), s.end(), b.begin() + static_cast<std::ptrdiff_t>(at),
                                                   [](char c, std::uint8_t u) { return std::uint8_t(c) == u; });
}

// The extent a JPEG's first start-of-frame gives, walking its markers from the start of the image.
bool jpeg_extent(const Bytes& b, std::uint32_t* w, std::uint32_t* h) {
    std::size_t at = 2;
    while (at + 4 <= b.size()) {
        if (b[at] != 0xff) return false;
        const std::uint8_t marker = b[at + 1];
        if (marker == 0xff) { ++at; continue; }  // fill bytes
        if (marker == 0xd8 || (marker >= 0xd0 && marker <= 0xd7) || marker == 0x01) { at += 2; continue; }
        if (marker == 0xd9 || marker == 0xda) return false;  // end or scan before any frame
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

bool webp_bitstream_extent(const Bytes& b, std::string_view fourcc, std::size_t payload, std::size_t size,
                           std::uint32_t* w, std::uint32_t* h) {
    if (fourcc == "VP8 ") {
        if (size < 10 || payload + 10 > b.size()) return false;
        if (b[payload + 3] != 0x9d || b[payload + 4] != 0x01 || b[payload + 5] != 0x2a) return false;
        *w = le16(b, payload + 6) & 0x3fff;
        *h = le16(b, payload + 8) & 0x3fff;
        return *w > 0 && *h > 0;
    }
    if (fourcc == "VP8L") {
        if (size < 5 || payload + 5 > b.size()) return false;
        if (b[payload] != 0x2f) return false;
        const std::uint32_t bits = le32(b, payload + 1);
        *w = (bits & 0x3fff) + 1;
        *h = ((bits >> 14) & 0x3fff) + 1;
        return true;
    }
    return false;
}

std::string_view fourcc_at(const Bytes& b, std::size_t at) {
    return std::string_view(reinterpret_cast<const char*>(b.data()) + at, 4);
}

bool webp_extent(const Bytes& b, std::uint32_t* w, std::uint32_t* h) {
    if (b.size() < 20) return false;
    const auto first = fourcc_at(b, 12);
    const std::uint32_t first_size = le32(b, 16);
    if (first == "VP8 " || first == "VP8L") return webp_bitstream_extent(b, first, 20, b.size() - 20, w, h);
    if (first != "VP8X") return false;
    if (b.size() < 30 || first_size < 10) return false;
    std::uint32_t max_w = le24(b, 24) + 1;
    std::uint32_t max_h = le24(b, 27) + 1;
    const auto record = [&](std::uint32_t fw, std::uint32_t fh) {
        if (fw > max_w) max_w = fw;
        if (fh > max_h) max_h = fh;
    };
    const std::size_t padded = std::size_t(first_size) + (first_size & 1u);
    if (padded > b.size() - 20) return false;
    std::size_t at = 20 + padded;
    while (at + 8 <= b.size()) {
        const auto fourcc = fourcc_at(b, at);
        const std::uint32_t chunk_size = le32(b, at + 4);
        const std::size_t payload = at + 8;
        if (chunk_size > b.size() - payload) return false;
        if (fourcc == "VP8 " || fourcc == "VP8L") {
            std::uint32_t fw = 0, fh = 0;
            if (!webp_bitstream_extent(b, fourcc, payload, chunk_size, &fw, &fh)) return false;
            record(fw, fh);
        } else if (fourcc == "ANMF") {
            if (chunk_size < 16) return false;
            const std::uint32_t fx = le24(b, payload) * 2;
            const std::uint32_t fy = le24(b, payload + 3) * 2;
            record(fx + le24(b, payload + 6) + 1, fy + le24(b, payload + 9) + 1);
            std::size_t sub = payload + 16;
            const std::size_t end = payload + chunk_size;
            while (sub + 8 <= end) {
                const auto sub_fourcc = fourcc_at(b, sub);
                const std::uint32_t sub_size = le32(b, sub + 4);
                const std::size_t sub_payload = sub + 8;
                if (sub_size > end - sub_payload) return false;
                if (sub_fourcc == "VP8 " || sub_fourcc == "VP8L") {
                    std::uint32_t sw = 0, sh = 0;
                    if (!webp_bitstream_extent(b, sub_fourcc, sub_payload, sub_size, &sw, &sh)) return false;
                    record(fx + sw, fy + sh);
                }
                const std::size_t sub_padded = std::size_t(sub_size) + (sub_size & 1u);
                if (sub_padded > end - sub_payload) break;
                sub = sub_payload + sub_padded;
            }
        }
        const std::size_t chunk_padded = std::size_t(chunk_size) + (chunk_size & 1u);
        if (chunk_padded > b.size() - payload) break;
        at = payload + chunk_padded;
    }
    *w = max_w;
    *h = max_h;
    return true;
}

// A GIF's extent: its screen, or any frame reaching past it.
bool gif_extent(const Bytes& b, std::uint32_t* w, std::uint32_t* h) {
    if (b.size() < 13) return false;
    std::uint32_t max_w = le16(b, 6);
    std::uint32_t max_h = le16(b, 8);
    if (max_w == 0 || max_h == 0) return false;
    const std::uint8_t packed = b[10];
    std::size_t at = 13;
    if ((packed & 0x80u) != 0) {
        const std::size_t table = std::size_t{3} * (std::size_t{1} << ((packed & 0x07u) + 1));
        if (table > b.size() - at) return false;
        at += table;
    }
    const auto skip_sub_blocks = [&]() {
        while (at < b.size()) {
            const std::size_t len = b[at++];
            if (len == 0) return true;
            if (len > b.size() - at) return false;
            at += len;
        }
        return false;
    };
    while (at < b.size()) {
        const std::uint8_t intro = b[at++];
        if (intro == 0x3b) break;
        if (intro == 0x00) continue;
        if (intro == 0x21) {
            if (at >= b.size()) return false;
            ++at;
            if (!skip_sub_blocks()) return false;
        } else if (intro == 0x2c) {
            if (at + 9 > b.size()) return false;
            const std::uint32_t left = le16(b, at), top = le16(b, at + 2);
            const std::uint32_t fw = le16(b, at + 4), fh = le16(b, at + 6);
            const std::uint8_t local = b[at + 8];
            at += 9;
            if (fw == 0 || fh == 0) return false;
            if (left + fw > max_w) max_w = left + fw;
            if (top + fh > max_h) max_h = top + fh;
            if ((local & 0x80u) != 0) {
                const std::size_t table = std::size_t{3} * (std::size_t{1} << ((local & 0x07u) + 1));
                if (table > b.size() - at) return false;
                at += table;
            }
            if (at >= b.size()) return false;
            ++at;  // LZW minimum code size
            if (!skip_sub_blocks()) return false;
        } else {
            return false;
        }
    }
    *w = max_w;
    *h = max_h;
    return true;
}

bool looks_like_svg(const Bytes& b) {
    std::size_t at = same(b, 0, "\xef\xbb\xbf") ? 3 : 0;
    while (at < b.size() && std::isspace(static_cast<unsigned char>(b[at]))) ++at;
    const std::string rest(b.begin() + static_cast<std::ptrdiff_t>(at),
                           b.begin() + static_cast<std::ptrdiff_t>(std::min(b.size(), at + 256)));
    return rest.rfind("<?xml", 0) == 0 || rest.rfind("<svg", 0) == 0 || rest.rfind("<!DOCTYPE svg", 0) == 0 ||
           rest.find("<svg") != std::string::npos;
}

ReplyImageKind sniff(const Bytes& b) {
    if (same(b, 0, std::string_view("\x89PNG\r\n\x1a\n", 8))) return ReplyImageKind::Png;
    if (same(b, 0, "\xff\xd8\xff")) return ReplyImageKind::Jpeg;
    if (same(b, 0, "GIF87a") || same(b, 0, "GIF89a")) return ReplyImageKind::Gif;
    if (same(b, 0, "RIFF") && same(b, 8, "WEBP")) return ReplyImageKind::Webp;
    return ReplyImageKind::None;
}

const char* kind_name(ReplyImageKind kind) {
    switch (kind) {
        case ReplyImageKind::Png: return "png";
        case ReplyImageKind::Jpeg: return "jpeg";
        case ReplyImageKind::Gif: return "gif";
        case ReplyImageKind::Webp: return "webp";
        case ReplyImageKind::None: break;
    }
    return "";
}

#if !defined(_WIN32)
bool under(const std::string& path, const std::string& root) {
    if (root.empty()) return false;
    if (root == "/") return true;
    return path == root ||
           (path.size() > root.size() && path.compare(0, root.size(), root) == 0 && path[root.size()] == '/');
}

// The path with every symlink resolved, or empty (errno says why).
std::string resolved(const std::string& path) {
    char* real = ::realpath(path.c_str(), nullptr);
    if (real == nullptr) return {};
    std::string out(real);
    std::free(real);
    return out;
}

// The path of an open file, as the system knows it now.
std::string opened_path(int fd) {
    char buf[PATH_MAX];
#if defined(__APPLE__)
    if (::fcntl(fd, F_GETPATH, buf) == -1) return {};
    return buf;
#else
    const std::string link = "/proc/self/fd/" + std::to_string(fd);
    const ssize_t n = ::readlink(link.c_str(), buf, sizeof buf - 1);
    if (n <= 0) return {};
    return std::string(buf, static_cast<std::size_t>(n));
#endif
}
#endif

ReplyImageRead refused(std::string code, std::string detail = {}) {
    ReplyImageRead r;
    r.refusal = std::move(code);
    r.detail = std::move(detail);
    return r;
}

}  // namespace

std::vector<std::string> home_login_folders(const std::string& home) {
    std::vector<std::string> out;
    if (home.empty() || home == "/") return out;
    for (const char* name : {".nexus", ".ssh", ".config", "Library", ".gnupg", ".aws", ".azure", ".kube", ".docker",
                             ".claude", ".claude.json", ".codex", ".gemini", ".grok", ".netrc", ".git-credentials",
                             ".npmrc", ".pypirc", ".local/share/keyrings"})
        out.push_back(home + "/" + name);
    return out;
}

bool reply_image_path_shape(std::string_view path, std::string* code) {
    if (path.empty() || path[0] != '/') {
        *code = "path-not-absolute";
        return false;
    }
    if (path.size() > 4096) {
        *code = "path-too-long";
        return false;
    }
    for (unsigned char c : path) {
        if (c < 32 || c == 127) {
            *code = "path-control-character";
            return false;
        }
    }
    std::size_t at = 1;
    while (at <= path.size()) {
        const std::size_t end = std::min(path.find('/', at), path.size());
        const std::string_view part = path.substr(at, end - at);
        if (part == "." || part == ".." || (part.empty() && end != path.size())) {
            *code = "path-dot-part";
            return false;
        }
        at = end + 1;
    }
    return true;
}

bool check_reply_image_bytes(const Bytes& b, ReplyImageFacts* facts, std::string* code, std::string* detail) {
    *facts = {};
    detail->clear();
    if (b.empty()) {
        *code = "empty";
        return false;
    }
    if (b.size() > kMaxReplyImageBytes) {
        *code = "too-large";
        *detail = std::to_string(b.size());
        return false;
    }
    const ReplyImageKind kind = sniff(b);
    if (kind == ReplyImageKind::None) {
        *code = looks_like_svg(b) ? "svg" : "not-image";
        return false;
    }
    std::uint32_t w = 0, h = 0;
    bool known = false;
    switch (kind) {
        case ReplyImageKind::Png:
            known = b.size() >= 24 && same(b, 12, "IHDR");
            if (known) {
                w = be32(b, 16);
                h = be32(b, 20);
            }
            break;
        case ReplyImageKind::Gif: known = gif_extent(b, &w, &h); break;
        case ReplyImageKind::Jpeg: known = jpeg_extent(b, &w, &h); break;
        case ReplyImageKind::Webp: known = webp_extent(b, &w, &h); break;
        case ReplyImageKind::None: break;
    }
    if (!known || w == 0 || h == 0) {
        *code = "damaged-header";
        *detail = kind_name(kind);
        return false;
    }
    if (w > kMaxReplyImageSide || h > kMaxReplyImageSide || std::uint64_t(w) * h > kMaxReplyImagePixels) {
        *code = "image-too-big";
        *detail = std::to_string(w) + "x" + std::to_string(h);
        return false;
    }
    facts->kind = kind;
    facts->width = w;
    facts->height = h;
    return true;
}

ReplyImageRead read_reply_image(const ReplyImageScope& scope, const std::string& path) {
    std::string code;
    if (!reply_image_path_shape(path, &code)) return refused(std::move(code));
#if defined(_WIN32)
    (void)scope;
    return refused("unsupported-here");
#else
    std::vector<std::string> roots, denied;
    for (const auto& root : scope.roots) {
        const std::string r = resolved(root);
        if (!r.empty() && r != "/") roots.push_back(r);
    }
    for (const auto& d : scope.denied) {
        denied.push_back(d);  // as given, and resolved: a denied folder reached either way
        const std::string r = resolved(d);
        if (!r.empty() && r != d) denied.push_back(r);
    }
    if (roots.empty()) return refused("no-project");
    const std::string real = resolved(path);
    if (real.empty()) return refused(errno == ENOENT || errno == ENOTDIR ? "missing" : "unreadable");
    bool in_root = false;
    for (const auto& root : roots) in_root = in_root || under(real, root);
    if (!in_root) return refused("outside-project");
    for (const auto& d : denied) {
        if (under(real, d)) return refused("denied", d);
    }
    if (scope.before_open) scope.before_open();
    const int fd = ::open(real.c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) return refused(errno == ELOOP ? "changed-while-opened" : "unreadable");
    struct Close {
        int fd;
        ~Close() { ::close(fd); }
    } closer{fd};
    struct stat st{};
    if (::fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) return refused("not-regular-file");
    // A hard link names one file from two folders; one made inside the root to a file outside it would
    // pass the checks above, so a file with more than one name is refused.
    if (st.st_nlink != 1) return refused("hard-links");
    // What was opened, checked again: a folder on the way swapped for a symlink since the resolve shows here.
    const std::string opened = opened_path(fd);
    if (opened.empty() || resolved(opened) != real) return refused("changed-while-opened");
    if (st.st_size <= 0) return refused("empty");
    if (static_cast<std::uint64_t>(st.st_size) > kMaxReplyImageBytes) {
        return refused("too-large", std::to_string(st.st_size));
    }
    ReplyImageRead out;
    out.bytes.resize(static_cast<std::size_t>(st.st_size));
    std::size_t got = 0;
    while (got < out.bytes.size()) {
        const ssize_t n = ::read(fd, out.bytes.data() + got, out.bytes.size() - got);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        got += static_cast<std::size_t>(n);
    }
    if (got != out.bytes.size()) return refused("unreadable");
    std::string detail;
    if (!check_reply_image_bytes(out.bytes, &out.facts, &code, &detail)) return refused(std::move(code), detail);
    out.ok = true;
    return out;
#endif
}

}  // namespace nexus::app::engine
