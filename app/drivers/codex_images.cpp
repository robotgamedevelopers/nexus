#include "codex_images.h"

#include "memory_loader.h"
#include "pq_sign.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cstring>
#include <utility>

#if !defined(_WIN32)
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>
#else
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <cstdio>
#endif

namespace nexus::app::drivers {

namespace {

inline constexpr std::size_t kMaxAltChars = 80;
inline constexpr std::size_t kMaxStemChars = 96;

enum class ImageKind { Png, Jpeg, Gif, Webp };

std::atomic<std::uint64_t> g_tmp_seq{1};

std::string_view canonical_ext(ImageKind kind) {
    switch (kind) {
        case ImageKind::Png: return ".png";
        case ImageKind::Jpeg: return ".jpg";
        case ImageKind::Gif: return ".gif";
        case ImageKind::Webp: return ".webp";
    }
    return ".png";
}

std::string ascii_lower(std::string_view s) {
    std::string out(s);
    for (char& ch : out) {
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    return out;
}

bool is_compat_ext(ImageKind kind, std::string_view ext_lower) {
    switch (kind) {
        case ImageKind::Png: return ext_lower == ".png";
        case ImageKind::Jpeg: return ext_lower == ".jpg" || ext_lower == ".jpeg";
        case ImageKind::Gif: return ext_lower == ".gif";
        case ImageKind::Webp: return ext_lower == ".webp";
    }
    return false;
}

std::uint16_t read_u16_be(const std::uint8_t* p) {
    return static_cast<std::uint16_t>((static_cast<std::uint16_t>(p[0]) << 8) | p[1]);
}

std::uint16_t read_u16_le(const std::uint8_t* p) {
    return static_cast<std::uint16_t>(p[0] | (static_cast<std::uint16_t>(p[1]) << 8));
}

std::uint32_t read_u24_le(const std::uint8_t* p) {
    return static_cast<std::uint32_t>(p[0]) | (static_cast<std::uint32_t>(p[1]) << 8) |
           (static_cast<std::uint32_t>(p[2]) << 16);
}

std::uint32_t read_u32_be(const std::uint8_t* p) {
    return (static_cast<std::uint32_t>(p[0]) << 24) | (static_cast<std::uint32_t>(p[1]) << 16) |
           (static_cast<std::uint32_t>(p[2]) << 8) | static_cast<std::uint32_t>(p[3]);
}

std::uint32_t read_u32_le(const std::uint8_t* p) {
    return static_cast<std::uint32_t>(p[0]) | (static_cast<std::uint32_t>(p[1]) << 8) |
           (static_cast<std::uint32_t>(p[2]) << 16) | (static_cast<std::uint32_t>(p[3]) << 24);
}

std::optional<ImageKind> detect_image_kind(const Bytes& data) {
    if (data.size() >= 8 && std::memcmp(data.data(), "\x89PNG\r\n\x1a\n", 8) == 0) {
        return ImageKind::Png;
    }
    if (data.size() >= 3 && data[0] == 0xFF && data[1] == 0xD8 && data[2] == 0xFF) {
        return ImageKind::Jpeg;
    }
    if (data.size() >= 6 &&
        (std::memcmp(data.data(), "GIF87a", 6) == 0 || std::memcmp(data.data(), "GIF89a", 6) == 0)) {
        return ImageKind::Gif;
    }
    if (data.size() >= 12 && std::memcmp(data.data(), "RIFF", 4) == 0 &&
        std::memcmp(data.data() + 8, "WEBP", 4) == 0) {
        return ImageKind::Webp;
    }
    return std::nullopt;
}

bool extract_image_extent(const Bytes& data, ImageKind kind, std::uint32_t& width, std::uint32_t& height) {
    width = 0;
    height = 0;
    switch (kind) {
        case ImageKind::Png:
            if (data.size() < 24 || std::memcmp(data.data() + 12, "IHDR", 4) != 0) return false;
            width = read_u32_be(data.data() + 16);
            height = read_u32_be(data.data() + 20);
            return true;
        case ImageKind::Gif:
            if (data.size() < 10) return false;
            width = read_u16_le(data.data() + 6);
            height = read_u16_le(data.data() + 8);
            return true;
        case ImageKind::Webp:
            if (data.size() < 30) return false;
            if (std::memcmp(data.data() + 12, "VP8X", 4) == 0) {
                width = read_u24_le(data.data() + 24) + 1u;
                height = read_u24_le(data.data() + 27) + 1u;
                return true;
            }
            if (std::memcmp(data.data() + 12, "VP8 ", 4) == 0) {
                width = static_cast<std::uint32_t>(read_u16_le(data.data() + 26) & 0x3FFFu);
                height = static_cast<std::uint32_t>(read_u16_le(data.data() + 28) & 0x3FFFu);
                return true;
            }
            if (std::memcmp(data.data() + 12, "VP8L", 4) == 0 && data[20] == 0x2F) {
                const std::uint32_t bits = read_u32_le(data.data() + 21);
                width = (bits & 0x3FFFu) + 1u;
                height = ((bits >> 14) & 0x3FFFu) + 1u;
                return true;
            }
            return false;
        case ImageKind::Jpeg: {
            std::size_t at = 2;
            while (at + 2 <= data.size()) {
                if (data[at] != 0xFF) return false;
                const std::uint8_t marker = data[at + 1];
                if (marker == 0xFF) {
                    ++at;
                    continue;
                }
                if (marker == 0xD8 || marker == 0x01 || (marker >= 0xD0 && marker <= 0xD7)) {
                    at += 2;
                    continue;
                }
                if (marker == 0xD9 || marker == 0xDA) return false;
                if (at + 4 > data.size()) return false;
                const std::uint16_t length = read_u16_be(data.data() + at + 2);
                if (length < 2 || length > data.size() - (at + 2)) return false;
                if (marker >= 0xC0 && marker <= 0xCF && marker != 0xC4 && marker != 0xC8 && marker != 0xCC) {
                    if (length < 7 || at + 9 > data.size()) return false;
                    height = read_u16_be(data.data() + at + 5);
                    width = read_u16_be(data.data() + at + 7);
                    return true;
                }
                at += 2u + length;
            }
            return false;
        }
    }
    return false;
}

std::optional<ImageKind> validate_image_bytes(const Bytes& data) {
    if (data.empty() || data.size() > kMaxGeneratedImageBytes) return std::nullopt;
    const auto kind = detect_image_kind(data);
    if (!kind) return std::nullopt;
    std::uint32_t w = 0;
    std::uint32_t h = 0;
    if (!extract_image_extent(data, *kind, w, h)) return std::nullopt;
    if (w == 0 || h == 0 || w > kMaxGeneratedImageSide || h > kMaxGeneratedImageSide) return std::nullopt;
    if (static_cast<std::uint64_t>(w) * static_cast<std::uint64_t>(h) > kMaxGeneratedImagePixels) {
        return std::nullopt;
    }
    return kind;
}

int base64_value(unsigned char ch) {
    if (ch >= 'A' && ch <= 'Z') return ch - 'A';
    if (ch >= 'a' && ch <= 'z') return 26 + (ch - 'a');
    if (ch >= '0' && ch <= '9') return 52 + (ch - '0');
    if (ch == '+') return 62;
    if (ch == '/') return 63;
    return -1;
}

bool strip_supported_data_url(std::string_view& sv) {
    static constexpr std::string_view kPrefixes[] = {
        "data:image/png;base64,",
        "data:image/jpeg;base64,",
        "data:image/jpg;base64,",
        "data:image/gif;base64,",
        "data:image/webp;base64,",
    };
    const std::string lower_head = ascii_lower(sv.substr(0, std::min<std::size_t>(sv.size(), 32)));
    for (const auto prefix : kPrefixes) {
        if (lower_head.compare(0, prefix.size(), prefix) == 0) {
            sv.remove_prefix(prefix.size());
            return true;
        }
    }
    if (lower_head.compare(0, 5, "data:") == 0) return false;
    return true;
}

std::optional<Bytes> decode_result_base64(std::string_view raw) {
    while (!raw.empty() && std::isspace(static_cast<unsigned char>(raw.front()))) raw.remove_prefix(1);
    while (!raw.empty() && std::isspace(static_cast<unsigned char>(raw.back()))) raw.remove_suffix(1);
    if (raw.empty()) return std::nullopt;
    if (!strip_supported_data_url(raw)) return std::nullopt;

    const std::size_t max_compact = ((kMaxGeneratedImageBytes + 2u) / 3u) * 4u;
    std::string compact;
    compact.reserve(std::min(raw.size(), max_compact));
    for (unsigned char ch : raw) {
        if (std::isspace(ch)) continue;
        if (compact.size() >= max_compact) return std::nullopt;
        compact.push_back(static_cast<char>(ch));
    }
    if (compact.empty() || (compact.size() % 4u) != 0u) return std::nullopt;

    std::size_t pad = 0;
    if (compact.back() == '=') {
        ++pad;
        if (compact[compact.size() - 2u] == '=') ++pad;
    }

    const std::size_t out_size = (compact.size() / 4u) * 3u - pad;
    if (out_size == 0 || out_size > kMaxGeneratedImageBytes) return std::nullopt;

    Bytes out;
    out.reserve(out_size);
    const std::size_t quads = compact.size() / 4u;
    for (std::size_t i = 0; i < quads; ++i) {
        const bool last = (i + 1u == quads);
        const char c0 = compact[i * 4u + 0u];
        const char c1 = compact[i * 4u + 1u];
        const char c2 = compact[i * 4u + 2u];
        const char c3 = compact[i * 4u + 3u];
        const int v0 = base64_value(static_cast<unsigned char>(c0));
        const int v1 = base64_value(static_cast<unsigned char>(c1));
        if (v0 < 0 || v1 < 0) return std::nullopt;

        if (last && pad == 2u) {
            if (c2 != '=' || c3 != '=' || (v1 & 0x0F) != 0) return std::nullopt;
            out.push_back(static_cast<std::uint8_t>((v0 << 2) | (v1 >> 4)));
        } else if (last && pad == 1u) {
            const int v2 = base64_value(static_cast<unsigned char>(c2));
            if (v2 < 0 || c3 != '=' || (v2 & 0x03) != 0) return std::nullopt;
            out.push_back(static_cast<std::uint8_t>((v0 << 2) | (v1 >> 4)));
            out.push_back(static_cast<std::uint8_t>(((v1 & 0x0F) << 4) | (v2 >> 2)));
        } else {
            const int v2 = base64_value(static_cast<unsigned char>(c2));
            const int v3 = base64_value(static_cast<unsigned char>(c3));
            if (v2 < 0 || v3 < 0) return std::nullopt;
            out.push_back(static_cast<std::uint8_t>((v0 << 2) | (v1 >> 4)));
            out.push_back(static_cast<std::uint8_t>(((v1 & 0x0F) << 4) | (v2 >> 2)));
            out.push_back(static_cast<std::uint8_t>(((v2 & 0x03) << 6) | v3));
        }
    }
    return out;
}

bool is_abs_no_traversal(std::string_view p) {
    if (p.empty() || p.find('\0') != std::string_view::npos) return false;
    std::size_t pos = 0;
#if defined(_WIN32)
    if (p.size() < 3 || !std::isalpha(static_cast<unsigned char>(p[0])) || p[1] != ':' ||
        (p[2] != '/' && p[2] != '\\')) {
        return false;
    }
    pos = 3;
#else
    if (p[0] != '/') return false;
    pos = 1;
#endif
    if (pos >= p.size()) return false;
    while (pos <= p.size()) {
        std::size_t sep = std::string_view::npos;
        for (std::size_t i = pos; i < p.size(); ++i) {
            if (p[i] == '/'
#if defined(_WIN32)
                || p[i] == '\\'
#endif
            ) {
                sep = i;
                break;
            }
        }
        const std::string_view seg = (sep == std::string_view::npos) ? p.substr(pos) : p.substr(pos, sep - pos);
        if (seg.empty() || seg == "." || seg == "..") return false;
        if (sep == std::string_view::npos) break;
        pos = sep + 1u;
    }
    return true;
}

std::string normalize_cmp_path(std::string_view p) {
    std::string out(p);
#if defined(_WIN32)
    for (char& ch : out) {
        if (ch == '\\') ch = '/';
        else ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    while (out.size() > 3 && out.back() == '/') out.pop_back();
#else
    while (out.size() > 1 && out.back() == '/') out.pop_back();
#endif
    return out;
}

bool path_within(std::string_view candidate_real, std::string_view root_real, bool allow_equal) {
    const std::string c = normalize_cmp_path(candidate_real);
    const std::string r = normalize_cmp_path(root_real);
    if (r.empty() || c.size() < r.size()) return false;
    if (c.compare(0, r.size(), r) != 0) return false;
    if (c.size() == r.size()) return allow_equal;
    if (r.back() == '/') return true;
    return c[r.size()] == '/';
}

std::optional<std::vector<std::string>> relative_parts_under(std::string_view full, std::string_view base) {
    const std::string fn = normalize_cmp_path(full);
    const std::string bn = normalize_cmp_path(base);
    if (!path_within(fn, bn, false)) return std::nullopt;
    std::size_t pos = bn.size();
    if (pos < full.size() && (full[pos] == '/'
#if defined(_WIN32)
                              || full[pos] == '\\'
#endif
                              )) {
        ++pos;
    }
    std::vector<std::string> parts;
    std::string_view rem = full.substr(pos);
    std::size_t start = 0;
    while (start < rem.size()) {
        std::size_t sep = rem.size();
        for (std::size_t i = start; i < rem.size(); ++i) {
            if (rem[i] == '/'
#if defined(_WIN32)
                || rem[i] == '\\'
#endif
            ) {
                sep = i;
                break;
            }
        }
        const std::string_view seg = rem.substr(start, sep - start);
        if (seg.empty() || seg == "." || seg == "..") return std::nullopt;
        parts.emplace_back(seg);
        start = sep + 1u;
    }
    if (parts.empty()) return std::nullopt;
    return parts;
}

std::string join_path(std::string_view a, std::string_view b) {
    if (a.empty()) return std::string(b);
    std::string out(a);
    if (out.back() != '/'
#if defined(_WIN32)
        && out.back() != '\\'
#endif
    ) {
        out.push_back('/');
    }
    out.append(b);
    return out;
}

#if !defined(_WIN32)

bool read_fd_bounded(int fd, std::size_t expected_size, std::size_t max_bytes, Bytes& out) {
    out.clear();
    if (expected_size > 0) out.reserve(expected_size);
    std::array<std::uint8_t, 8192> buf{};
    for (;;) {
        const ssize_t n = ::read(fd, buf.data(), buf.size());
        if (n < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (n == 0) break;
        const std::size_t got = static_cast<std::size_t>(n);
        if (out.size() + got > max_bytes) return false;
        out.insert(out.end(), buf.data(), buf.data() + got);
    }
    if (expected_size > 0 && out.size() != expected_size) return false;
    return !out.empty();
}

bool lstat_is_regular_single_link(const std::string& path, dev_t& dev_out, ino_t& ino_out) {
    struct stat st{};
    if (::lstat(path.c_str(), &st) != 0) return false;
    if (!S_ISREG(st.st_mode) || st.st_nlink != 1) return false;
    if (st.st_size <= 0 || static_cast<std::uint64_t>(st.st_size) > kMaxGeneratedImageBytes) return false;
    dev_out = st.st_dev;
    ino_out = st.st_ino;
    return true;
}

bool read_regular_nofollow(const std::string& base_real, const std::vector<std::string>& rel_parts, dev_t expected_dev,
                           ino_t expected_ino, Bytes& out) {
    if (rel_parts.empty()) return false;
    int dfd = ::open(base_real.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW);
    if (dfd < 0) return false;
    for (std::size_t i = 0; i + 1u < rel_parts.size(); ++i) {
        const int nxt = ::openat(dfd, rel_parts[i].c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW);
        ::close(dfd);
        if (nxt < 0) return false;
        dfd = nxt;
    }
    const int ffd = ::openat(dfd, rel_parts.back().c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK);
    ::close(dfd);
    if (ffd < 0) return false;

    struct stat st{};
    bool ok = false;
    if (::fstat(ffd, &st) == 0 && S_ISREG(st.st_mode) && st.st_nlink == 1 && st.st_dev == expected_dev &&
        st.st_ino == expected_ino && st.st_size > 0 &&
        static_cast<std::uint64_t>(st.st_size) <= kMaxGeneratedImageBytes) {
        ok = read_fd_bounded(ffd, static_cast<std::size_t>(st.st_size), kMaxGeneratedImageBytes, out);
    }
    ::close(ffd);
    return ok;
}

int open_or_mkdir_nofollow(int parent_fd, const char* name) {
    if (::mkdirat(parent_fd, name, 0755) != 0 && errno != EEXIST) return -1;
    return ::openat(parent_fd, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW);
}

enum class ExistingMatch { Absent, Identical, Conflict };

ExistingMatch check_existing_nofollow(int dir_fd, const std::string& name, const Bytes& expected) {
    const int fd = ::openat(dir_fd, name.c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0) {
        return (errno == ENOENT) ? ExistingMatch::Absent : ExistingMatch::Conflict;
    }
    struct stat st{};
    Bytes cur;
    const bool ok = (::fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_nlink == 1 &&
                     st.st_size >= 0 && static_cast<std::uint64_t>(st.st_size) == expected.size() &&
                     read_fd_bounded(fd, expected.size(), expected.size(), cur) && cur == expected);
    ::close(fd);
    return ok ? ExistingMatch::Identical : ExistingMatch::Conflict;
}

bool stage_write_atomic(const std::string& cwd_real, const std::string& base_name, const std::string& hash12,
                        std::string_view stem, std::string_view ext, const Bytes& data, std::string& out_path) {
    const int cwd_fd = ::open(cwd_real.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW);
    if (cwd_fd < 0) return false;
    const int incoming_fd = open_or_mkdir_nofollow(cwd_fd, "incoming");
    ::close(cwd_fd);
    if (incoming_fd < 0) return false;
    const int gen_fd = open_or_mkdir_nofollow(incoming_fd, "generated");
    ::close(incoming_fd);
    if (gen_fd < 0) return false;

    std::string final_name = base_name;
    ExistingMatch em = check_existing_nofollow(gen_fd, final_name, data);
    if (em == ExistingMatch::Identical) {
        ::close(gen_fd);
        out_path = join_path(join_path(cwd_real, "incoming/generated"), final_name);
        return true;
    }
    if (em == ExistingMatch::Conflict) {
        const std::string hashed_stem = std::string(stem.substr(0, kMaxStemChars - 13u)) + "-" + hash12;
        final_name = hashed_stem + std::string(ext);
        em = check_existing_nofollow(gen_fd, final_name, data);
        if (em == ExistingMatch::Identical) {
            ::close(gen_fd);
            out_path = join_path(join_path(cwd_real, "incoming/generated"), final_name);
            return true;
        }
        if (em == ExistingMatch::Conflict) {
            const std::uint64_t seq = g_tmp_seq.fetch_add(1, std::memory_order_relaxed);
            final_name = std::string(stem.substr(0, kMaxStemChars - 24u)) + "-" + hash12 + "-" +
                         std::to_string(seq) + std::string(ext);
        }
    }

    const std::uint64_t seq = g_tmp_seq.fetch_add(1, std::memory_order_relaxed);
    const std::string tmp_name = ".tmp." + std::to_string(static_cast<long long>(::getpid())) + "." +
                                 std::to_string(seq);
    const int tmp_fd = ::openat(gen_fd, tmp_name.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, 0644);
    if (tmp_fd < 0) {
        ::close(gen_fd);
        return false;
    }

    std::size_t written = 0;
    bool write_ok = true;
    while (written < data.size()) {
        const ssize_t n = ::write(tmp_fd, data.data() + written, data.size() - written);
        if (n < 0) {
            if (errno == EINTR) continue;
            write_ok = false;
            break;
        }
        if (n == 0) {
            write_ok = false;
            break;
        }
        written += static_cast<std::size_t>(n);
    }
    if (write_ok) {
        (void)::fchmod(tmp_fd, 0644);
        if (::fsync(tmp_fd) != 0) write_ok = false;
    }
    ::close(tmp_fd);

    if (!write_ok || ::renameat(gen_fd, tmp_name.c_str(), gen_fd, final_name.c_str()) != 0) {
        (void)::unlinkat(gen_fd, tmp_name.c_str(), 0);
        ::close(gen_fd);
        return false;
    }
    (void)::fsync(gen_fd);
    ::close(gen_fd);
    out_path = join_path(join_path(cwd_real, "incoming/generated"), final_name);
    return true;
}

#else // _WIN32

std::wstring widen_utf8(std::string_view s) {
    if (s.empty()) return {};
    const int n = ::MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (n <= 0) return {};
    std::wstring w(static_cast<std::size_t>(n), L'\0');
    ::MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.data(), static_cast<int>(s.size()), w.data(), n);
    return w;
}

bool read_handle_bounded(HANDLE h, std::size_t expected_size, std::size_t max_bytes, Bytes& out) {
    out.clear();
    if (expected_size > 0) out.reserve(expected_size);
    std::array<std::uint8_t, 8192> buf{};
    for (;;) {
        DWORD got = 0;
        if (!::ReadFile(h, buf.data(), static_cast<DWORD>(buf.size()), &got, nullptr)) return false;
        if (got == 0) break;
        if (out.size() + static_cast<std::size_t>(got) > max_bytes) return false;
        out.insert(out.end(), buf.data(), buf.data() + got);
    }
    if (expected_size > 0 && out.size() != expected_size) return false;
    return !out.empty();
}

bool check_regular_win32_handle(HANDLE h, std::uint64_t& size_out, BY_HANDLE_FILE_INFORMATION& info_out) {
    if (::GetFileType(h) != FILE_TYPE_DISK) return false;
    if (!::GetFileInformationByHandle(h, &info_out)) return false;
    if ((info_out.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) != 0) return false;
    if (info_out.nNumberOfLinks != 1) return false;
    size_out = (static_cast<std::uint64_t>(info_out.nFileSizeHigh) << 32) |
               static_cast<std::uint64_t>(info_out.nFileSizeLow);
    return size_out > 0 && size_out <= kMaxGeneratedImageBytes;
}

bool is_clean_dir_win32(const std::string& path) {
    const std::wstring w = widen_utf8(path);
    if (w.empty()) return false;
    const DWORD attrs = ::GetFileAttributesW(w.c_str());
    if (attrs == INVALID_FILE_ATTRIBUTES) return false;
    return (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0 && (attrs & FILE_ATTRIBUTE_REPARSE_POINT) == 0;
}

bool ensure_dir_nofollow_win32(const std::string& path) {
    const std::wstring w = widen_utf8(path);
    if (w.empty()) return false;
    if (!::CreateDirectoryW(w.c_str(), nullptr)) {
        if (::GetLastError() != ERROR_ALREADY_EXISTS) return false;
    }
    return is_clean_dir_win32(path);
}

bool read_regular_nofollow_win32(const std::string& saved_path, const std::string& base_real,
                                 const std::vector<std::string>& rel_parts, Bytes& out) {
    if (rel_parts.empty()) return false;
    if (!is_clean_dir_win32(base_real)) return false;

    std::string cur = base_real;
    for (std::size_t i = 0; i + 1u < rel_parts.size(); ++i) {
        cur = join_path(cur, rel_parts[i]);
        if (!is_clean_dir_win32(cur)) return false;
    }
    cur = join_path(cur, rel_parts.back());

    const std::wstring wraw = widen_utf8(saved_path);
    const std::wstring wcur = widen_utf8(cur);
    if (wraw.empty() || wcur.empty()) return false;

    HANDLE hraw = ::CreateFileW(wraw.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                                FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (hraw == INVALID_HANDLE_VALUE) return false;
    std::uint64_t raw_sz = 0;
    BY_HANDLE_FILE_INFORMATION raw_info{};
    const bool raw_ok = check_regular_win32_handle(hraw, raw_sz, raw_info);
    ::CloseHandle(hraw);
    if (!raw_ok) return false;

    HANDLE hcur = ::CreateFileW(wcur.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                                FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (hcur == INVALID_HANDLE_VALUE) return false;
    std::uint64_t cur_sz = 0;
    BY_HANDLE_FILE_INFORMATION cur_info{};
    bool ok = check_regular_win32_handle(hcur, cur_sz, cur_info) &&
              cur_info.dwVolumeSerialNumber == raw_info.dwVolumeSerialNumber &&
              cur_info.nFileIndexHigh == raw_info.nFileIndexHigh &&
              cur_info.nFileIndexLow == raw_info.nFileIndexLow &&
              read_handle_bounded(hcur, static_cast<std::size_t>(cur_sz), kMaxGeneratedImageBytes, out);
    ::CloseHandle(hcur);
    return ok;
}

enum class ExistingMatch { Absent, Identical, Conflict };

ExistingMatch check_existing_nofollow_win32(const std::string& full_path, const Bytes& expected) {
    const std::wstring w = widen_utf8(full_path);
    if (w.empty()) return ExistingMatch::Conflict;
    const HANDLE h = ::CreateFileW(w.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                                   FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        return (::GetLastError() == ERROR_FILE_NOT_FOUND) ? ExistingMatch::Absent : ExistingMatch::Conflict;
    }
    std::uint64_t sz = 0;
    BY_HANDLE_FILE_INFORMATION info{};
    Bytes cur;
    const bool ok = check_regular_win32_handle(h, sz, info) && sz == expected.size() &&
                    read_handle_bounded(h, expected.size(), expected.size(), cur) && cur == expected;
    ::CloseHandle(h);
    return ok ? ExistingMatch::Identical : ExistingMatch::Conflict;
}

bool stage_write_atomic(const std::string& cwd_real, const std::string& base_name, const std::string& hash12,
                        std::string_view stem, std::string_view ext, const Bytes& data, std::string& out_path) {
    const std::string incoming = join_path(cwd_real, "incoming");
    if (!ensure_dir_nofollow_win32(incoming)) return false;
    const std::string gen_dir = join_path(incoming, "generated");
    if (!ensure_dir_nofollow_win32(gen_dir)) return false;

    std::string final_name = base_name;
    ExistingMatch em = check_existing_nofollow_win32(join_path(gen_dir, final_name), data);
    if (em == ExistingMatch::Identical) {
        out_path = join_path(gen_dir, final_name);
        return true;
    }
    if (em == ExistingMatch::Conflict) {
        final_name = std::string(stem.substr(0, kMaxStemChars - 13u)) + "-" + hash12 + std::string(ext);
        em = check_existing_nofollow_win32(join_path(gen_dir, final_name), data);
        if (em == ExistingMatch::Identical) {
            out_path = join_path(gen_dir, final_name);
            return true;
        }
        if (em == ExistingMatch::Conflict) {
            const std::uint64_t seq = g_tmp_seq.fetch_add(1, std::memory_order_relaxed);
            final_name = std::string(stem.substr(0, kMaxStemChars - 24u)) + "-" + hash12 + "-" +
                         std::to_string(seq) + std::string(ext);
        }
    }

    const std::uint64_t seq = g_tmp_seq.fetch_add(1, std::memory_order_relaxed);
    const std::string tmp_path = join_path(
        gen_dir, ".tmp." + std::to_string(::GetCurrentProcessId()) + "." + std::to_string(seq));
    const std::string dst_path = join_path(gen_dir, final_name);
    const std::wstring wtmp = widen_utf8(tmp_path);
    const std::wstring wdst = widen_utf8(dst_path);
    if (wtmp.empty() || wdst.empty()) return false;

    const HANDLE h = ::CreateFileW(wtmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;

    std::size_t written = 0;
    bool write_ok = true;
    while (written < data.size()) {
        const std::size_t remain = data.size() - written;
        const DWORD chunk = static_cast<DWORD>(remain > 0x7FFFFFFFu ? 0x7FFFFFFFu : remain);
        DWORD wrote = 0;
        if (!::WriteFile(h, data.data() + written, chunk, &wrote, nullptr) || wrote == 0) {
            write_ok = false;
            break;
        }
        written += static_cast<std::size_t>(wrote);
    }
    if (write_ok && !::FlushFileBuffers(h)) write_ok = false;
    ::CloseHandle(h);

    if (!write_ok || !::MoveFileExW(wtmp.c_str(), wdst.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        (void)::DeleteFileW(wtmp.c_str());
        return false;
    }
    out_path = dst_path;
    return true;
}

#endif // _WIN32

struct SavedImageRead {
    Bytes data;
    std::string resolved_src;
    bool preserve_in_cwd = false;
};

bool read_saved_image(const std::string& saved_path, const CodexImageScope& scope, SavedImageRead& out) {
    out = SavedImageRead{};
    if (!is_abs_no_traversal(saved_path)) return false;

#if !defined(_WIN32)
    dev_t raw_dev = 0;
    ino_t raw_ino = 0;
    if (!lstat_is_regular_single_link(saved_path, raw_dev, raw_ino)) return false;
#endif

    std::string real_src;
    if (!posix_realpath(saved_path, real_src).is_ok()) return false;

    for (const auto& ko : scope.keep_out) {
        if (ko.empty()) continue;
        std::string real_ko;
        if (posix_realpath(ko, real_ko).is_ok() && path_within(real_src, real_ko, true)) {
            return false;
        }
    }

    auto is_non_symlink_dir = [](const std::string& path) -> bool {
        if (path.empty()) return false;
#if !defined(_WIN32)
        struct stat st{};
        return ::lstat(path.c_str(), &st) == 0 && !S_ISLNK(st.st_mode) && S_ISDIR(st.st_mode);
#else
        return is_clean_dir_win32(path);
#endif
    };

    auto has_prefix_parts = [](const std::vector<std::string>& parts,
                               const std::vector<std::string>& prefix) -> bool {
        if (parts.size() <= prefix.size()) return false;
        for (std::size_t i = 0; i < prefix.size(); ++i) {
            if (parts[i] != prefix[i]) return false;
        }
        return true;
    };

    struct Candidate {
        std::string root_dir;
        std::vector<std::string> required_prefix;
        bool is_cwd = false;
    };
    std::vector<Candidate> candidates;
    if (!scope.cwd.empty()) {
        candidates.push_back({scope.cwd, {}, true});
    }
    if (!scope.account_home.empty()) {
        candidates.push_back({scope.account_home, {".codex", "generated_images"}, false});
        candidates.push_back({scope.account_home, {"generated_images"}, false});
    }

    for (const auto& cand : candidates) {
        if (!is_non_symlink_dir(cand.root_dir)) continue;
        std::string real_base;
        if (!posix_realpath(cand.root_dir, real_base).is_ok()) continue;
        if (!path_within(real_src, real_base, false)) continue;
        auto real_rel = relative_parts_under(real_src, real_base);
        if (!real_rel) continue;
        if (!cand.required_prefix.empty() && !has_prefix_parts(*real_rel, cand.required_prefix)) continue;

        // Walk starting directly from the verified non-symlink root (`real_base`) so every intermediate
        // component (including `.codex` and `generated_images`) is opened with O_NOFOLLOW.
        auto walk_parts = *real_rel;
        if (auto raw_rel = relative_parts_under(saved_path, cand.root_dir)) {
            if (!cand.required_prefix.empty() && !has_prefix_parts(*raw_rel, cand.required_prefix)) continue;
            walk_parts = std::move(*raw_rel);
        } else if (auto raw_rel2 = relative_parts_under(saved_path, real_base)) {
            if (!cand.required_prefix.empty() && !has_prefix_parts(*raw_rel2, cand.required_prefix)) continue;
            walk_parts = std::move(*raw_rel2);
        }

        Bytes buf;
#if !defined(_WIN32)
        if (!read_regular_nofollow(real_base, walk_parts, raw_dev, raw_ino, buf)) continue;
#else
        if (!read_regular_nofollow_win32(saved_path, real_base, walk_parts, buf)) continue;
#endif
        bool has_hidden = false;
        for (const auto& part : walk_parts) {
            if (!part.empty() && part.front() == '.') {
                has_hidden = true;
                break;
            }
        }
        bool has_unsafe_path_char = false;
        for (char ch : real_src) {
            if (ch == '\0' || ch == '\r' || ch == '\n' || ch == '<' || ch == '>') {
                has_unsafe_path_char = true;
                break;
            }
        }
        out.data = std::move(buf);
        out.resolved_src = std::move(real_src);
        out.preserve_in_cwd = cand.is_cwd && !has_hidden && !has_unsafe_path_char;
        return true;
    }
    return false;
}

struct BasenameParts {
    std::string full_name;
    std::string stem;
    std::string ext;
};

BasenameParts make_safe_basename(std::string_view candidate, ImageKind kind) {
    const std::string ext(canonical_ext(kind));
    std::size_t slash = candidate.find_last_of('/');
#if defined(_WIN32)
    const std::size_t bslash = candidate.find_last_of('\\');
    if (bslash != std::string_view::npos && (slash == std::string_view::npos || bslash > slash)) slash = bslash;
#endif
    const std::string_view raw = (slash == std::string_view::npos) ? candidate : candidate.substr(slash + 1u);

    std::string cleaned;
    cleaned.reserve(raw.size());
    bool prev_dash = false;
    for (unsigned char ch : raw) {
        const bool ok = std::isalnum(ch) || ch == '.' || ch == '_' || ch == '-';
        if (ok) {
            cleaned.push_back(static_cast<char>(ch));
            prev_dash = false;
        } else if (!prev_dash) {
            cleaned.push_back('-');
            prev_dash = true;
        }
    }
    auto trim_front = [](std::string_view s) {
        while (!s.empty() && (s.front() == '.' || s.front() == '_' || s.front() == '-')) s.remove_prefix(1);
        return s;
    };
    auto trim_both = [](std::string_view s) {
        while (!s.empty() && (s.front() == '.' || s.front() == '_' || s.front() == '-')) s.remove_prefix(1);
        while (!s.empty() && (s.back() == '.' || s.back() == '_' || s.back() == '-')) s.remove_suffix(1);
        return s;
    };

    const std::string_view trimmed = trim_front(cleaned);
    if (trimmed.empty()) {
        return {"generated" + ext, "generated", ext};
    }

    const std::size_t dot = trimmed.find_last_of('.');
    if (dot != std::string_view::npos) {
        const std::string cur_ext = ascii_lower(trimmed.substr(dot));
        if (is_compat_ext(kind, cur_ext)) {
            std::string_view stem_sv = trim_both(trimmed.substr(0, dot));
            std::string stem = stem_sv.empty() ? "generated" : std::string(stem_sv.substr(0, kMaxStemChars));
            return {stem + cur_ext, stem, cur_ext};
        }
    }
    const std::string_view stem_sv = trim_both(trimmed);
    const std::string stem = stem_sv.empty() ? "generated" : std::string(stem_sv.substr(0, kMaxStemChars));
    return {stem + ext, stem, ext};
}

std::string sanitize_alt(const JsonValue* prompt_val) {
    if (!prompt_val || !prompt_val->as_string()) return "Generated image";
    const std::string& raw = *prompt_val->as_string();

    std::string filtered;
    filtered.reserve(raw.size());
    for (std::size_t i = 0; i < raw.size();) {
        const unsigned char b = static_cast<unsigned char>(raw[i]);
        if (b < 0x80) {
            if (b < 0x20 || b == 0x7F || b == '[' || b == ']' || b == '(' || b == ')' || b == '<' || b == '>' ||
                b == '`') {
                filtered.push_back(' ');
            } else {
                filtered.push_back(static_cast<char>(b));
            }
            ++i;
        } else if (b == 0xC2 && i + 1u < raw.size() && static_cast<unsigned char>(raw[i + 1u]) >= 0x80 &&
                   static_cast<unsigned char>(raw[i + 1u]) <= 0x9F) {
            filtered.push_back(' ');
            i += 2u;
        } else if (b == 0xE2 && i + 2u < raw.size() && static_cast<unsigned char>(raw[i + 1u]) == 0x80 &&
                   (static_cast<unsigned char>(raw[i + 2u]) == 0xA8 ||
                    static_cast<unsigned char>(raw[i + 2u]) == 0xA9)) {
            filtered.push_back(' ');
            i += 3u;
        } else {
            filtered.push_back(static_cast<char>(b));
            ++i;
        }
    }

    std::string collapsed;
    collapsed.reserve(filtered.size());
    bool in_ws = true;
    for (unsigned char ch : filtered) {
        if (std::isspace(ch)) {
            if (!in_ws && !collapsed.empty()) {
                collapsed.push_back(' ');
                in_ws = true;
            }
        } else {
            collapsed.push_back(static_cast<char>(ch));
            in_ws = false;
        }
    }
    while (!collapsed.empty() && collapsed.back() == ' ') collapsed.pop_back();
    if (collapsed.empty()) return "Generated image";

    std::size_t cp_count = 0;
    std::size_t cut_byte = 0;
    for (std::size_t i = 0; i < collapsed.size();) {
        const unsigned char b = static_cast<unsigned char>(collapsed[i]);
        std::size_t step = 1;
        if ((b & 0xE0) == 0xC0) step = 2;
        else if ((b & 0xF0) == 0xE0) step = 3;
        else if ((b & 0xF8) == 0xF0) step = 4;
        if (i + step > collapsed.size()) step = collapsed.size() - i;
        ++cp_count;
        if (cp_count == kMaxAltChars - 1u) cut_byte = i + step;
        if (cp_count > kMaxAltChars) {
            std::string trunc = collapsed.substr(0, cut_byte);
            while (!trunc.empty() && trunc.back() == ' ') trunc.pop_back();
            trunc += "\xe2\x80\xa6";
            return trunc;
        }
        i += step;
    }
    return collapsed;
}

std::string format_image_markdown(std::string_view alt, std::string_view abs_path) {
    bool needs_angle = false;
    if (abs_path.find('<') == std::string_view::npos && abs_path.find('>') == std::string_view::npos) {
        for (unsigned char ch : abs_path) {
            if (std::isspace(ch) || ch == '(' || ch == ')') {
                needs_angle = true;
                break;
            }
        }
    }
    std::string out = "![";
    out.append(alt);
    out += "](";
    if (needs_angle) out.push_back('<');
    out.append(abs_path);
    if (needs_angle) out.push_back('>');
    out.push_back(')');
    return out;
}

} // namespace

void CodexTurnImages::reset() {
    seen_ids_.clear();
    seen_sources_.clear();
}

std::optional<std::string> CodexTurnImages::handle_item(const JsonValue& item, const CodexImageScope& scope) {
    if (!item.is_object()) return std::nullopt;
    if (item.get_str("type").value_or("") != "imageGeneration") return std::nullopt;
    if (item.get_str("status").value_or("") != "completed") return std::nullopt;
    if (const JsonValue* fail = item.get("failure"); fail && !fail->is_null()) return std::nullopt;

    const std::string item_id = item.get_str("id").value_or("");
    if (!item_id.empty()) {
        if (!seen_ids_.insert(item_id).second) return std::nullopt;
    }

    if (scope.cwd.empty()) return std::nullopt;
    std::string cwd_real;
    if (!posix_realpath(scope.cwd, cwd_real).is_ok()) return std::nullopt;

    Bytes data;
    std::string resolved_src;
    bool preserve_in_cwd = false;
    const std::string saved_path = item.get_str("savedPath").value_or("");

    SavedImageRead saved;
    if (!saved_path.empty() && read_saved_image(saved_path, scope, saved)) {
        if (!saved.resolved_src.empty() && seen_sources_.count(saved.resolved_src) != 0) {
            return std::nullopt;
        }
        data = std::move(saved.data);
        resolved_src = std::move(saved.resolved_src);
        preserve_in_cwd = saved.preserve_in_cwd;
    } else if (const auto result_sv = item.get_str("result"); result_sv && !result_sv->empty()) {
        auto decoded = decode_result_base64(*result_sv);
        if (!decoded) return std::nullopt;
        data = std::move(*decoded);
    } else {
        return std::nullopt;
    }

    const auto kind = validate_image_bytes(data);
    if (!kind) return std::nullopt;

    if (!resolved_src.empty()) {
        seen_sources_.insert(resolved_src);
    }

    std::string staged_path;
    if (preserve_in_cwd && !resolved_src.empty()) {
        staged_path = resolved_src;
    } else {
        const std::string candidate = !saved_path.empty() ? saved_path : (!item_id.empty() ? item_id : "generated");
        const BasenameParts base = make_safe_basename(candidate, *kind);
        const std::string hash12 =
            sha256_hex(ByteSpan(data.data(), data.size())).substr(0, 12);
        if (!stage_write_atomic(cwd_real, base.full_name, hash12, base.stem, base.ext, data, staged_path)) {
            return std::nullopt;
        }
    }

    return format_image_markdown(sanitize_alt(item.get("revisedPrompt")), staged_path);
}

} // namespace nexus::app::drivers
