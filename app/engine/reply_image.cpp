#include "app/engine/reply_image.h"

#include "app/common/image_extent.h"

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

using namespace common::image_extent;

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
