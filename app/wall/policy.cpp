// nexus engine, layer A5: OS-independent policy, wallFloor, command/path preflight, EnvArgvGuard, SSH stripping
// & stand-ins, push-guard verification, Seatbelt profile generator, and Linux Landlock+seccomp planner.
#include "wall.h"
#include "nexus_dirs.h"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <iterator>
#include <set>
#include <sstream>
#include <string_view>
#include <unordered_map>

#if !defined(_WIN32)
#include <fcntl.h>
#include <limits.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace nexus::app::wall {

namespace fs = std::filesystem;

namespace {

// ---- Small string & path helpers ----

// The value of an environment variable, empty when unset. MSVC's /WX build refuses std::getenv (C4996).
std::string read_env(const char* name) {
#if defined(_WIN32)
    char* value = nullptr;
    std::size_t len = 0;
    if (_dupenv_s(&value, &len, name) != 0 || value == nullptr) return {};
    std::string out(value);
    std::free(value);
    return out;
#else
    const char* value = std::getenv(name);
    return value != nullptr ? std::string(value) : std::string();
#endif
}

std::string trim_trailing_slashes(std::string p) {
    while (p.size() > 1 && p.back() == '/') p.pop_back();
    return p;
}

bool is_abs(const std::string& p) { return !p.empty() && p[0] == '/'; }

void append_utf8_cp(std::string& out, std::uint32_t cp) {
    if (cp <= 0x7Fu) {
        out.push_back(static_cast<char>(cp));
    } else if (cp <= 0x7FFu) {
        out.push_back(static_cast<char>(0xC0u | (cp >> 6)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else if (cp <= 0xFFFFu) {
        out.push_back(static_cast<char>(0xE0u | (cp >> 12)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else {
        out.push_back(static_cast<char>(0xF0u | (cp >> 18)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 12) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    }
}

std::uint32_t fold_unicode_cp(std::uint32_t cp) {
    if (cp >= 'A' && cp <= 'Z') return cp + 32u;
    if ((cp >= 0x00C0u && cp <= 0x00D6u) || (cp >= 0x00D8u && cp <= 0x00DEu)) return cp + 0x20u;
    if (cp == 0x0178u) return 0x00FFu;
    if (cp >= 0x0100u && cp <= 0x012Eu && (cp & 1u) == 0u) return cp + 1u;
    if (cp >= 0x0132u && cp <= 0x0136u && (cp & 1u) == 0u) return cp + 1u;
    if (cp >= 0x0139u && cp <= 0x0147u && (cp & 1u) == 1u) return cp + 1u;
    if (cp >= 0x014Au && cp <= 0x0176u && (cp & 1u) == 0u) return cp + 1u;
    if ((cp >= 0x0391u && cp <= 0x03A1u) || (cp >= 0x03A3u && cp <= 0x03ABu)) return cp + 0x20u;
    if (cp == 0x0401u) return 0x0451u;
    if (cp >= 0x0410u && cp <= 0x042Fu) return cp + 0x20u;
    if (cp >= 0xFF21u && cp <= 0xFF3Au) return cp + 0x20u;
    return cp;
}

// Unicode + ASCII case-folding with NFD combining-acute/grave/umlaut/tilde/cedilla precomposition
// so APFS case-insensitive + NFD/NFC equivalent spellings compare identically.
std::string fold_apfs_unicode_case(std::string_view s) {
    std::vector<std::uint32_t> cps;
    cps.reserve(s.size());
    for (std::size_t i = 0; i < s.size();) {
        const auto b0 = static_cast<unsigned char>(s[i]);
        if (b0 < 0x80u) {
            cps.push_back(fold_unicode_cp(b0));
            ++i;
            continue;
        }
        std::uint32_t cp = 0;
        std::size_t len = 0;
        if ((b0 & 0xE0u) == 0xC0u && i + 1 < s.size()) {
            cp = ((b0 & 0x1Fu) << 6) | (static_cast<unsigned char>(s[i + 1]) & 0x3Fu);
            len = 2;
        } else if ((b0 & 0xF0u) == 0xE0u && i + 2 < s.size()) {
            cp = ((b0 & 0x0Fu) << 12) | ((static_cast<unsigned char>(s[i + 1]) & 0x3Fu) << 6) |
                 (static_cast<unsigned char>(s[i + 2]) & 0x3Fu);
            len = 3;
        } else if ((b0 & 0xF8u) == 0xF0u && i + 3 < s.size()) {
            cp = ((b0 & 0x07u) << 18) | ((static_cast<unsigned char>(s[i + 1]) & 0x3Fu) << 12) |
                 ((static_cast<unsigned char>(s[i + 2]) & 0x3Fu) << 6) |
                 (static_cast<unsigned char>(s[i + 3]) & 0x3Fu);
            len = 4;
        } else {
            cps.push_back(b0);
            ++i;
            continue;
        }
        cp = fold_unicode_cp(cp);
        // Fold common NFD base + combining mark into NFC lowercase so e + U+0301 == U+00E9, etc.
        if (!cps.empty()) {
            const std::uint32_t prev = cps.back();
            std::uint32_t combined = 0;
            if (cp == 0x0300u) {
                if (prev == 'a') combined = 0x00E0u;
                else if (prev == 'e') combined = 0x00E8u;
                else if (prev == 'i') combined = 0x00ECu;
                else if (prev == 'o') combined = 0x00F2u;
                else if (prev == 'u') combined = 0x00F9u;
            } else if (cp == 0x0301u) {
                if (prev == 'a') combined = 0x00E1u;
                else if (prev == 'e') combined = 0x00E9u;
                else if (prev == 'i') combined = 0x00EDu;
                else if (prev == 'o') combined = 0x00F3u;
                else if (prev == 'u') combined = 0x00FAu;
                else if (prev == 'y') combined = 0x00FDu;
            } else if (cp == 0x0302u) {
                if (prev == 'a') combined = 0x00E2u;
                else if (prev == 'e') combined = 0x00EAu;
                else if (prev == 'i') combined = 0x00EEu;
                else if (prev == 'o') combined = 0x00F4u;
                else if (prev == 'u') combined = 0x00FBu;
            } else if (cp == 0x0303u) {
                if (prev == 'a') combined = 0x00E3u;
                else if (prev == 'n') combined = 0x00F1u;
                else if (prev == 'o') combined = 0x00F5u;
            } else if (cp == 0x0308u) {
                if (prev == 'a') combined = 0x00E4u;
                else if (prev == 'e') combined = 0x00EBu;
                else if (prev == 'i') combined = 0x00EFu;
                else if (prev == 'o') combined = 0x00F6u;
                else if (prev == 'u') combined = 0x00FCu;
                else if (prev == 'y') combined = 0x00FFu;
            } else if (cp == 0x0327u && prev == 'c') {
                combined = 0x00E7u;
            }
            if (combined != 0) {
                cps.back() = combined;
                i += len;
                continue;
            }
        }
        cps.push_back(cp);
        i += len;
    }
    std::string out;
    out.reserve(s.size());
    for (std::uint32_t cp : cps) append_utf8_cp(out, cp);
    return out;
}

bool under_path(const std::string& p, const std::string& root) {
    if (p.empty() || root.empty() || p[0] != '/' || root[0] != '/') return false;
    const std::string cp = trim_trailing_slashes(p);
    const std::string cr = trim_trailing_slashes(root);
    if (cr == "/") return true;
    return cp == cr || (cp.size() > cr.size() && cp.compare(0, cr.size(), cr) == 0 && cp[cr.size()] == '/');
}

bool has_non_ascii_byte(std::string_view s) noexcept {
    for (char ch : s) {
        if (static_cast<unsigned char>(ch) >= 0x80u) return true;
    }
    return false;
}

char ascii_fold(char c) noexcept {
    return (c >= 'A' && c <= 'Z') ? static_cast<char>(c + 32) : c;
}

bool eq_casefolded(std::string_view a, std::string_view b) {
    if (!has_non_ascii_byte(a) && !has_non_ascii_byte(b)) {
        if (a.size() != b.size()) return false;
        for (std::size_t i = 0; i < a.size(); ++i) {
            if (ascii_fold(a[i]) != ascii_fold(b[i])) return false;
        }
        return true;
    }
    return fold_apfs_unicode_case(a) == fold_apfs_unicode_case(b);
}

bool under_path_casefolded(const std::string& p, const std::string& root) {
    if (p.empty() || root.empty() || p[0] != '/' || root[0] != '/') return false;
    if (!has_non_ascii_byte(p) && !has_non_ascii_byte(root)) {
        std::size_t plen = p.size();
        while (plen > 1 && p[plen - 1] == '/') --plen;
        std::size_t rlen = root.size();
        while (rlen > 1 && root[rlen - 1] == '/') --rlen;
        if (rlen == 1 && root[0] == '/') return true;
        if (plen < rlen) return false;
        for (std::size_t i = 0; i < rlen; ++i) {
            if (ascii_fold(p[i]) != ascii_fold(root[i])) return false;
        }
        return plen == rlen || p[rlen] == '/';
    }
    return under_path(fold_apfs_unicode_case(p), fold_apfs_unicode_case(root));
}

bool under_any(const std::string& p, const std::vector<std::string>& roots) {
    for (const std::string& r : roots) {
        if (under_path(p, r)) return true;
    }
    return false;
}

std::string lexically_clean_posix(const std::string& raw) {
    if (raw.empty()) return {};
    const bool abs = raw[0] == '/';
    std::vector<std::string> parts;
    std::size_t i = 0;
    while (i < raw.size()) {
        while (i < raw.size() && raw[i] == '/') ++i;
        if (i >= raw.size()) break;
        std::size_t j = raw.find('/', i);
        std::string tok = (j == std::string::npos) ? raw.substr(i) : raw.substr(i, j - i);
        if (tok == "..") {
            if (!parts.empty() && parts.back() != "..") parts.pop_back();
            else if (!abs) parts.push_back("..");
        } else if (tok != "." && !tok.empty()) {
            parts.push_back(std::move(tok));
        }
        if (j == std::string::npos) break;
        i = j + 1;
    }
    std::string out = abs ? "/" : "";
    for (std::size_t k = 0; k < parts.size(); ++k) {
        if (k > 0 || (abs && out.size() > 1)) {
            if (out.empty() || out.back() != '/') out += '/';
        }
        out += parts[k];
    }
    return out.empty() ? (abs ? "/" : ".") : out;
}

bool has_dot_dot_segment(const std::string& p) {
    std::size_t i = 0;
    while (i < p.size()) {
        while (i < p.size() && p[i] == '/') ++i;
        std::size_t j = p.find('/', i);
        const std::string seg = (j == std::string::npos) ? p.substr(i) : p.substr(i, j - i);
        if (seg == "..") return true;
        if (j == std::string::npos) break;
        i = j + 1;
    }
    return false;
}

bool plain_dir_token(const std::string& p) {
    if (!is_abs(p) || has_dot_dot_segment(p)) return false;
    for (char ch : p) {
        const auto c = static_cast<unsigned char>(ch);
        if (c < 0x20 || c == 0x7f) return false;
    }
    return true;
}

std::string bad_path_chars(TargetOS os, const std::string& p) {
    if (os == TargetOS::macos) {
        for (char c : p) {
            if (c == '"' || c == '\\' || c == '(' || c == ')') {
                return std::string("holds '") + c + "', which Seatbelt profile syntax cannot carry";
            }
        }
    }
    for (char ch : p) {
        const auto c = static_cast<unsigned char>(ch);
        if (c < 0x20 || c == 0x7f) return "holds control characters";
    }
    return {};
}

// build_plan calls wall_floor once per grant, and each call lstats the login home's protected
// subpaths and realpaths the same homes. Remember those answers for the outermost call. A plan
// does not mutate the tree; the next call starts empty, so a symlink swapped between plans is seen.
#if !defined(_WIN32)
struct FsCache {
    struct StatVal {
        bool ok = false;
        int err = 0;
        struct stat st{};
    };
    struct RealVal {
        bool ok = false;
        int err = 0;
        std::string path;
    };
    std::unordered_map<std::string, StatVal> lst;
    std::unordered_map<std::string, StatVal> followed;
    std::unordered_map<std::string, RealVal> real;
};

thread_local FsCache tls_fs_cache;
thread_local int tls_fs_depth = 0;

bool cached_lstat(const char* path, struct stat& out) {
    if (tls_fs_depth > 0) {
        const auto it = tls_fs_cache.lst.find(path);
        if (it != tls_fs_cache.lst.end()) {
            if (!it->second.ok) {
                errno = it->second.err;
                return false;
            }
            out = it->second.st;
            return true;
        }
    }
    struct stat tmp{};
    if (::lstat(path, &tmp) != 0) {
        const int err = errno;
        if (tls_fs_depth > 0) {
            FsCache::StatVal v;
            v.ok = false;
            v.err = err;
            tls_fs_cache.lst.emplace(path, v);
        }
        errno = err;
        return false;
    }
    if (tls_fs_depth > 0) {
        FsCache::StatVal v;
        v.ok = true;
        v.st = tmp;
        tls_fs_cache.lst.emplace(path, v);
    }
    out = tmp;
    return true;
}

bool cached_stat(const char* path, struct stat& out) {
    if (tls_fs_depth > 0) {
        const auto it = tls_fs_cache.followed.find(path);
        if (it != tls_fs_cache.followed.end()) {
            if (!it->second.ok) {
                errno = it->second.err;
                return false;
            }
            out = it->second.st;
            return true;
        }
    }
    struct stat tmp{};
    if (::stat(path, &tmp) != 0) {
        const int err = errno;
        if (tls_fs_depth > 0) {
            FsCache::StatVal v;
            v.ok = false;
            v.err = err;
            tls_fs_cache.followed.emplace(path, v);
        }
        errno = err;
        return false;
    }
    if (tls_fs_depth > 0) {
        FsCache::StatVal v;
        v.ok = true;
        v.st = tmp;
        tls_fs_cache.followed.emplace(path, v);
    }
    out = tmp;
    return true;
}

bool cached_realpath(const char* path, char* buf) {
    if (tls_fs_depth > 0) {
        const auto it = tls_fs_cache.real.find(path);
        if (it != tls_fs_cache.real.end()) {
            if (!it->second.ok) {
                errno = it->second.err;
                return false;
            }
            const std::string& v = it->second.path;
            if (v.size() >= static_cast<std::size_t>(PATH_MAX)) {
                errno = ENAMETOOLONG;
                return false;
            }
            std::memcpy(buf, v.data(), v.size() + 1);
            return true;
        }
    }
    if (::realpath(path, buf) == nullptr) {
        const int err = errno;
        if (tls_fs_depth > 0) {
            FsCache::RealVal v;
            v.ok = false;
            v.err = err;
            tls_fs_cache.real.emplace(path, std::move(v));
        }
        errno = err;
        return false;
    }
    if (tls_fs_depth > 0) {
        FsCache::RealVal v;
        v.ok = true;
        v.path = buf;
        tls_fs_cache.real.emplace(path, std::move(v));
    }
    return true;
}
#endif

// Outermost build_plan / wall_floor / check_* owns the cache. Nested calls share it.
// Depth returns to zero, and the maps are cleared, before the next plan.
struct FsCacheScope {
    FsCacheScope() {
#if !defined(_WIN32)
        ++tls_fs_depth;
#endif
    }
    ~FsCacheScope() {
#if !defined(_WIN32)
        if (--tls_fs_depth == 0) {
            tls_fs_cache.lst.clear();
            tls_fs_cache.followed.clear();
            tls_fs_cache.real.clear();
        }
#endif
    }
    FsCacheScope(const FsCacheScope&) = delete;
    FsCacheScope& operator=(const FsCacheScope&) = delete;
};

std::string real_if_exists(const std::string& p) {
    const std::string clean = trim_trailing_slashes(lexically_clean_posix(p));
#if !defined(_WIN32)
    if (clean.empty() || clean[0] != '/') return clean;
    char buf[PATH_MAX];
    if (cached_realpath(clean.c_str(), buf)) return trim_trailing_slashes(std::string(buf));
    // Walk up slash boundaries to resolve any existing symlink ancestor without std::filesystem::weakly_canonical churn.
    std::size_t cut = clean.size();
    while (cut > 1) {
        const std::size_t slash = clean.rfind('/', cut - 1);
        if (slash == std::string::npos || slash == 0) break;
        const std::string prefix = clean.substr(0, slash);
        struct stat st{};
        if (cached_lstat(prefix.c_str(), st)) {
            if (cached_realpath(prefix.c_str(), buf)) {
                std::string resolved = trim_trailing_slashes(std::string(buf));
                if (resolved == "/") return clean.substr(slash);
                return resolved + clean.substr(slash);
            }
            break;
        }
        cut = slash;
    }
#endif
    return clean;
}

bool exists_dir(const std::string& p) {
#if !defined(_WIN32)
    struct stat st{};
    return cached_stat(p.c_str(), st) && S_ISDIR(st.st_mode);
#else
    std::error_code ec;
    return fs::is_directory(fs::path(p), ec);
#endif
}

bool exists_exec(const std::string& p) {
#if !defined(_WIN32)
    struct stat st{};
    return cached_stat(p.c_str(), st) && S_ISREG(st.st_mode) && (st.st_mode & 0111) != 0;
#else
    std::error_code ec;
    return fs::is_regular_file(fs::path(p), ec);
#endif
}

std::string fold_firmlink(const std::string& p) {
    static const std::string kFirmlink = "/System/Volumes/Data";
    if (p == kFirmlink) return "/";
    if (p.size() > kFirmlink.size() && p.compare(0, kFirmlink.size(), kFirmlink) == 0 && p[kFirmlink.size()] == '/') {
        return p.substr(kFirmlink.size());
    }
    return p;
}

void push_unique(std::vector<std::string>& list, const std::string& val) {
    if (std::find(list.begin(), list.end(), val) == list.end()) list.push_back(val);
}

void append_env_core_home_if_valid(const std::string& raw_val, std::vector<std::string>& dst) {
    if (raw_val.empty() || raw_val.find('\0') != std::string::npos || !is_abs(raw_val)) return;
    const std::string clean = trim_trailing_slashes(lexically_clean_posix(raw_val));
    if (clean.empty() || clean == "/") return;
    push_unique(dst, clean);
    const std::string real = real_if_exists(clean);
    if (!real.empty() && real != "/") push_unique(dst, real);
}

void collect_ambient_and_env_core_homes(const std::vector<std::string>* caller_env,
                                        const std::vector<std::string>* explicit_env,
                                        std::vector<std::string>& dst,
                                        const std::string& explicit_core_root = {}) {
    if (!explicit_core_root.empty()) {
        append_env_core_home_if_valid(explicit_core_root, dst);
    }
    for (const char* var : {"NEXUS_CORE_HOME", "NEXUS_APP_ROOT"}) {
        if (const std::string env_ch = read_env(var); !env_ch.empty()) {
            append_env_core_home_if_valid(env_ch, dst);
        }
    }
    auto scan_list = [&](const std::vector<std::string>* lst) {
        if (lst == nullptr) return;
        for (const std::string& kv : *lst) {
            if (kv.rfind("NEXUS_CORE_HOME=", 0) == 0) {
                append_env_core_home_if_valid(kv.substr(std::strlen("NEXUS_CORE_HOME=")), dst);
            } else if (kv.rfind("NEXUS_APP_ROOT=", 0) == 0) {
                append_env_core_home_if_valid(kv.substr(std::strlen("NEXUS_APP_ROOT=")), dst);
            }
        }
    };
    scan_list(caller_env);
    scan_list(explicit_env);
}

void append_login_protected_subpaths(const std::string& raw_login,
                                     const std::string& real_login_raw,
                                     bool include_nexus_server,
                                     std::vector<std::string>& dst) {
    const std::string c_login =
        raw_login.empty() ? std::string{} : trim_trailing_slashes(lexically_clean_posix(raw_login));
    const std::string r_login =
        real_login_raw.empty() ? std::string{} : trim_trailing_slashes(real_login_raw);
    const std::string fc = c_login.empty() ? std::string{} : fold_firmlink(c_login);
    const std::string fr = r_login.empty() ? std::string{} : fold_firmlink(r_login);

    bool nexus_link = false;
    bool config_link = false;
#if !defined(_WIN32)
    if (!r_login.empty()) {
        struct stat st{};
        if (cached_lstat((r_login + "/.nexus").c_str(), st) && S_ISLNK(st.st_mode)) nexus_link = true;
        if (cached_lstat((r_login + "/.config").c_str(), st) && S_ISLNK(st.st_mode)) config_link = true;
    }
#endif
    static const char* const kCommonSubs[] = {
        "/.ssh", "/.nexus/core", "/.config/nova-secrets", "/.config/nova-bus",
        "/Library/Keychains", // macOS keychain files: never a grant root for a walled program
        "/Documents", "/Desktop", "/Downloads", "/Movies", "/Music", "/Pictures", "/Photos",
    };
    auto add_sub = [&](const char* sub, bool parent_is_link) {
        if (!fc.empty()) push_unique(dst, fc + sub);
        if (!fr.empty() && fr != fc) push_unique(dst, fr + sub);
#if !defined(_WIN32)
        if (!r_login.empty()) {
            const std::string cand = r_login + sub;
            struct stat st{};
            if (parent_is_link || (cached_lstat(cand.c_str(), st) && S_ISLNK(st.st_mode))) {
                const std::string resolved = real_if_exists(cand);
                if (!resolved.empty()) push_unique(dst, fold_firmlink(resolved));
            }
        }
#else
        (void)parent_is_link;
#endif
    };
    if (include_nexus_server) add_sub("/.nexus/server", nexus_link);
    for (const char* sub : kCommonSubs) {
        const bool p_link =
            (std::strncmp(sub, "/.nexus/", 8) == 0 && nexus_link) ||
            (std::strncmp(sub, "/.config/", 9) == 0 && config_link);
        add_sub(sub, p_link);
    }
    for (const std::string_view own : kNexusDirs) {  // a vault's wrapping key, beside each server's state
        if (is_wrap_dir_name(own)) add_sub(("/" + std::string(own)).c_str(), false);
    }
}


bool env_name_ok(const std::string& name) {
    if (name.empty()) return false;
    unsigned char first = static_cast<unsigned char>(name[0]);
    if (!(std::isalpha(first) || first == '_')) return false;
    for (char ch : name) {
        const auto c = static_cast<unsigned char>(ch);
        if (!(std::isalnum(c) || c == '_')) return false;
    }
    return true;
}

bool pos_int_ok(const std::string& v) {
    if (v.empty() || v[0] < '1' || v[0] > '9') return false;
    for (char c : v) {
        if (c < '0' || c > '9') return false;
    }
    return true;
}

bool is_ssh_or_credential_env(const std::string& name) {
    static const char* const kBlocked[] = {
        "SSH_AUTH_SOCK",      "SSH_AGENT_PID", "SSH_CONNECTION", "SSH_CLIENT",
        "SSH_TTY",            "GIT_ASKPASS",   "SSH_ASKPASS",    "SSH_ASKPASS_REQUIRE",
        "GIT_SSH",            "GIT_SSH_COMMAND", "GIT_CREDENTIALS", "LD_PRELOAD",
        "DYLD_INSERT_LIBRARIES",
    };
    for (const char* b : kBlocked) {
        if (name == b) return true;
    }
    return false;
}

bool is_reserve_count_var(const std::string& name) {
    static const char* const kReserve[] = {
        "NOVA_RESERVE_CPUS", "GOMAXPROCS", "CARGO_BUILD_JOBS", "RAYON_NUM_THREADS", "CMAKE_BUILD_PARALLEL_LEVEL",
    };
    for (const char* r : kReserve) {
        if (name == r) return true;
    }
    return false;
}

// ---- Default secret heuristic scanner (never echoes raw secret) ----

class DefaultSecretDetector : public SecretDetector {
public:
    bool contains_secret(const std::string& text, std::string& out_reason) const override {
        if (text.empty()) return false;
        static const std::pair<const char*, const char*> kMarkers[] = {
            {"-----BEGIN OPENSSH PRIVATE KEY-----", "OpenSSH private key header"},
            {"-----BEGIN RSA PRIVATE KEY-----", "RSA private key header"},
            {"-----BEGIN EC PRIVATE KEY-----", "EC private key header"},
            {"-----BEGIN DSA PRIVATE KEY-----", "DSA private key header"},
            {"-----BEGIN PRIVATE KEY-----", "PKCS#8 private key header"},
            {"-----BEGIN ENCRYPTED PRIVATE KEY-----", "encrypted private key header"},
            {"-----BEGIN PGP PRIVATE KEY BLOCK-----", "PGP private key block"},
            {"-----BEGIN AGE SECRET KEY-----", "age secret key header"},
            {"AGE-SECRET-KEY-1", "age secret key literal"},
            {"github_pat_", "GitHub fine-grained PAT"},
            {"ghp_", "GitHub personal access token"},
            {"gho_", "GitHub OAuth token"},
            {"ghs_", "GitHub installation token"},
            {"ghu_", "GitHub user token"},
            {"glpat-", "GitLab personal access token"},
            {"sk-ant-", "Anthropic API key"},
            {"sk-proj-", "OpenAI project API key"},
            {"xoxb-", "Slack bot token"},
            {"xoxp-", "Slack user token"},
            {"xapp-", "Slack app token"},
            {"npm_", "npm access token"},
            {"pypi-", "PyPI access token"},
        };
        for (const auto& m : kMarkers) {
            if (text.find(m.first) != std::string::npos) {
                out_reason = m.second;
                return true;
            }
        }
        // Check AWS access key id pattern AKIA / ASIA + 16 upper alphanumeric chars.
        for (const char* prefix : {"AKIA", "ASIA"}) {
            std::size_t pos = text.find(prefix);
            while (pos != std::string::npos) {
                if (pos + 20 <= text.size()) {
                    bool all_alnum = true;
                    for (std::size_t i = 4; i < 20; ++i) {
                        unsigned char c = static_cast<unsigned char>(text[pos + i]);
                        if (!((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'))) {
                            all_alnum = false;
                            break;
                        }
                    }
                    if (all_alnum) {
                        out_reason = "AWS access key identifier";
                        return true;
                    }
                }
                pos = text.find(prefix, pos + 4);
            }
        }
        // Google / Gemini API keys: AIza followed by 20+ base64url chars.
        {
            std::size_t pos = text.find("AIza");
            if (pos != std::string::npos && pos + 24 <= text.size()) {
                bool ok = true;
                for (std::size_t i = 4; i < 24; ++i) {
                    unsigned char c = static_cast<unsigned char>(text[pos + i]);
                    if (!(std::isalnum(c) || c == '_' || c == '-')) {
                        ok = false;
                        break;
                    }
                }
                if (ok) {
                    out_reason = "Google API key literal";
                    return true;
                }
            }
        }
        // Generic `sk-<20+ alnum>` tokens.
        {
            std::size_t pos = text.find("sk-");
            if (pos != std::string::npos && pos + 23 <= text.size()) {
                bool ok = true;
                for (std::size_t i = 3; i < 23; ++i) {
                    unsigned char c = static_cast<unsigned char>(text[pos + i]);
                    if (!(std::isalnum(c) || c == '_' || c == '-')) {
                        ok = false;
                        break;
                    }
                }
                if (ok) {
                    out_reason = "secret key prefix sk-";
                    return true;
                }
            }
        }
        return false;
    }
};

// ---- Command shell tokenizer & root-walk floor (roots.py parity) ----

std::vector<std::vector<std::string>> tokenize_simple_commands(const std::string& line) {
    std::vector<std::vector<std::string>> out;
    std::vector<std::string> words;
    std::string word;
    bool in_word = false;
    std::string heredoc_tag;

    auto flush = [&]() {
        if (in_word) words.push_back(std::move(word));
        word.clear();
        in_word = false;
    };
    auto end_cmd = [&]() {
        flush();
        if (!words.empty()) out.push_back(std::move(words));
        words.clear();
    };

    for (std::size_t i = 0; i < line.size(); ++i) {
        const char c = line[i];
        if (c == '\n' && !heredoc_tag.empty()) {
            end_cmd();
            std::size_t pos = i + 1;
            bool closed = false;
            while (pos <= line.size()) {
                std::size_t nl = line.find('\n', pos);
                std::string candidate = (nl == std::string::npos) ? line.substr(pos) : line.substr(pos, nl - pos);
                std::size_t first = candidate.find_first_not_of(" \t");
                std::string trimmed = (first == std::string::npos) ? "" : candidate.substr(first);
                while (!trimmed.empty() && (trimmed.back() == ' ' || trimmed.back() == '\t' || trimmed.back() == '\r')) {
                    trimmed.pop_back();
                }
                if (trimmed == heredoc_tag) {
                    i = (nl == std::string::npos) ? line.size() : nl;
                    closed = true;
                    break;
                }
                if (nl == std::string::npos) break;
                pos = nl + 1;
            }
            if (!closed) i = line.size();
            heredoc_tag.clear();
            continue;
        }
        if (c == '\\' && i + 1 < line.size()) {
            word.push_back(line[++i]);
            in_word = true;
        } else if (c == '\'' || c == '"') {
            std::size_t close = line.find(c, i + 1);
            std::size_t stop = (close == std::string::npos) ? line.size() : close;
            word.append(line, i + 1, stop - (i + 1));
            in_word = true;
            i = stop;
        } else if (c == '<' && i + 1 < line.size() && line[i + 1] == '<' &&
                   (i + 2 >= line.size() || line[i + 2] != '<')) {
            flush();
            std::size_t j = i + 2;
            if (j < line.size() && line[j] == '-') ++j;
            while (j < line.size() && (line[j] == ' ' || line[j] == '\t')) ++j;
            bool quoted = false;
            char q = 0;
            if (j < line.size() && (line[j] == '\'' || line[j] == '"')) {
                quoted = true;
                q = line[j++];
            }
            std::string tag;
            while (j < line.size() && (std::isalnum(static_cast<unsigned char>(line[j])) || line[j] == '_')) {
                tag.push_back(line[j++]);
            }
            if (quoted && j < line.size() && line[j] == q) ++j;
            if (!tag.empty()) {
                heredoc_tag = std::move(tag);
                i = j - 1;
            }
        } else if (c == ';' || c == '&' || c == '|' || c == '(' || c == ')' || c == '\n') {
            end_cmd();
        } else if (c == ' ' || c == '\t') {
            flush();
        } else {
            word.push_back(c);
            in_word = true;
        }
    }
    end_cmd();
    return out;
}

std::string basename_posix(const std::string& p) {
    const std::size_t slash = p.rfind('/');
    return (slash == std::string::npos) ? p : p.substr(slash + 1);
}

std::string landing_path(const std::string& raw, const std::string& cwd, const std::string& login_home) {
    std::string p = raw;
    for (const std::string& h : {std::string("${HOME}"), std::string("$HOME"), std::string("~")}) {
        if (p == h || (p.size() > h.size() && p.compare(0, h.size(), h) == 0 && p[h.size()] == '/')) {
            p = login_home + p.substr(h.size());
            break;
        }
    }
    std::string joined = is_abs(p) ? p : (cwd == "/" ? "/" + p : cwd + "/" + p);
    std::string norm = lexically_clean_posix(joined);
    if (norm.size() > 1 && norm[0] == '/' && norm[1] == '/') {
        std::size_t k = 0;
        while (k < norm.size() && norm[k] == '/') ++k;
        norm = "/" + norm.substr(k);
    }
    const std::string canon = real_if_exists(norm);
    return fold_firmlink(canon.empty() ? norm : canon);
}

bool extract_pathlike(const std::string& word, std::string& out_path) {
    std::string w = word;
    if (!w.empty() && w[0] == '-') {
        const std::size_t eq = w.find('=');
        if (eq == std::string::npos || eq == 0) return false;
        w = w.substr(eq + 1);
    }
    const bool looks_like_path = (!w.empty() && (w[0] == '/' || w[0] == '~' || w[0] == '.')) ||
                                 w.rfind("$HOME", 0) == 0 || w.rfind("${HOME}", 0) == 0;
    if (!looks_like_path) return false;
    const std::size_t glob = w.find_first_of("*?[");
    if (glob != std::string::npos) {
        std::string fixed = w.substr(0, glob);
        if (fixed.empty()) {
            w = ".";
        } else if (fixed.back() == '/') {
            w = (fixed == "/") ? "/" : fixed.substr(0, fixed.size() - 1);
        } else {
            const std::size_t sl = fixed.rfind('/');
            w = (sl == std::string::npos) ? "." : (sl == 0 ? "/" : fixed.substr(0, sl));
        }
    }
    out_path = std::move(w);
    return true;
}

bool is_search_tool(const std::string& name) {
    return name == "grep" || name == "egrep" || name == "fgrep" || name == "rg" || name == "ag";
}

bool is_shell_runner(const std::string& cmd) {
    const std::string base = basename_posix(cmd);
    return base == "sh" || base == "bash" || base == "zsh" || base == "dash";
}

RefusalStatus check_commands_impl(const std::vector<std::vector<std::string>>& commands, const std::string& cwd,
                                  const std::string& ai_home, const std::string& login_home,
                                  const std::string& tmp_dir, const std::string& core_root,
                                  const std::vector<std::string>& own_dirs) {
    static const char* const kRuleText =
        "nexus forbids any command that acts on /, ~, /Users, /Volumes, /Library, /System, protected directories, "
        "or a directory above your own (find, ls, du, stat, tree, cd, globs such as /*, and mdfind anywhere)";
    static const char* const kForbiddenRoots[] = {
        "/", "/Users", "/Volumes", "/Library", "/System", "/System/Volumes", "/System/Volumes/Data", "/home",
        "/private", "/private/var", "/tmp",
    };

    const std::string own = ai_home.empty() ? std::string{} : fold_firmlink(real_if_exists(ai_home));
    const std::string own_raw = ai_home.empty() ? std::string{} : fold_firmlink(lexically_clean_posix(ai_home));
    const std::string real_login_raw = login_home.empty() ? std::string{} : real_if_exists(login_home);
    const std::string real_login = real_login_raw.empty() ? std::string{} : fold_firmlink(real_login_raw);
    const std::string real_tmp = tmp_dir.empty() ? std::string{} : fold_firmlink(real_if_exists(tmp_dir));

    std::vector<std::string> protected_dirs;
    append_login_protected_subpaths(login_home, real_login_raw, true, protected_dirs);
    std::vector<std::string> core_prot;
    collect_ambient_and_env_core_homes(nullptr, nullptr, core_prot, core_root);
    for (const std::string& cp : core_prot) {
        if (!cp.empty()) push_unique(protected_dirs, fold_firmlink(cp));
    }

    auto forbidden = [&](const std::string& at) -> bool {
        if (at.empty()) return false;
        // A directory of the seat's own that the plan grants inside a protected tree (its memory, under
        // ~/.nexus/server/ais/<seat>): the wall lets it in, so the preflight does too.
        for (const std::string& d : own_dirs) {
            if (!d.empty() && under_path(at, fold_firmlink(d))) return false;
        }
        for (const std::string& p : protected_dirs) {
            if (under_path(at, p)) return true;
        }
        // Exact dedicated tmp_dir is allowed (even if tmp_dir is /tmp/something; /tmp whole is rejected above unless tmp_dir == "/tmp").
        if (!real_tmp.empty() && under_path(at, real_tmp)) return false;
        if (!own.empty() && under_path(at, own)) return false;
        if (!own_raw.empty() && under_path(at, own_raw)) return false;
        for (const char* f : kForbiddenRoots) {
            if (at == f) return true;
        }
        if (!login_home.empty() && at == trim_trailing_slashes(login_home)) return true;
        if (!real_login.empty() && at == real_login) return true;
        if (!own.empty() && at != own && (at == "/" || under_path(own, at))) return true;
        return false;
    };

    auto fail = [&](const std::string& what) -> RefusalStatus {
        return RefusalStatus{false, "root_walk_refused", std::string(kRuleText) + " (refused: " + what + ")"};
    };

    std::string here = landing_path(cwd.empty() ? (ai_home.empty() ? "/" : ai_home) : cwd, "/", login_home);
    if (forbidden(here)) return fail("command cwd is " + here);

    for (std::vector<std::string> words : commands) {
        if (words.empty()) continue;
        const std::string name = basename_posix(words[0]);
        if (name == "mdfind") return fail("mdfind searches the whole machine");
        if (name == "cd" || name == "pushd") {
            std::string target = "~";
            for (std::size_t k = 1; k < words.size(); ++k) {
                if (!words[k].empty() && words[k][0] != '-') {
                    target = words[k];
                    break;
                }
            }
            const std::string at = landing_path(target, here, login_home);
            if (forbidden(at)) return fail(name + " goes to " + at);
            here = at;
            continue;
        }
        std::vector<std::string> args(words.begin() + 1, words.end());
        if (is_search_tool(name)) {
            bool skipped_pattern = false;
            for (std::size_t k = 0; k < args.size(); ++k) {
                if (args[k] == "-e" && k + 1 < args.size()) {
                    args.erase(args.begin() + static_cast<std::ptrdiff_t>(k),
                               args.begin() + static_cast<std::ptrdiff_t>(k + 2));
                    skipped_pattern = true;
                    break;
                }
            }
            if (!skipped_pattern) {
                for (std::size_t k = 0; k < args.size(); ++k) {
                    if (!args[k].empty() && args[k][0] != '-') {
                        args.erase(args.begin() + static_cast<std::ptrdiff_t>(k));
                        break;
                    }
                }
            }
        }
        for (const std::string& w : args) {
            std::string p;
            if (!extract_pathlike(w, p)) {
                if (!w.empty() && (w[0] == '-' || w.find('=') != std::string::npos)) continue;
                const std::string candidate = (here == "/" ? "/" + w : here + "/" + w);
                if (!exists_dir(candidate)) continue;
                p = w;
            }
            const std::string at = landing_path(p, here, login_home);
            if (forbidden(at)) return fail(w + " resolves to " + at);
        }
    }
    return RefusalStatus{true, {}, {}};
}

// ---- Network & Seccomp helpers ----

bool parse_host_port(const std::string& raw, std::string& host, std::uint16_t& port) {
    if (raw.empty()) return false;
    std::string port_str;
    if (raw[0] == '[') {
        const std::size_t close = raw.find(']');
        if (close == std::string::npos || close + 2 > raw.size() || raw[close + 1] != ':') return false;
        host = raw.substr(1, close - 1);
        port_str = raw.substr(close + 2);
    } else {
        const std::size_t colon = raw.rfind(':');
        if (colon == std::string::npos || raw.find(':') != colon) return false;
        host = raw.substr(0, colon);
        port_str = raw.substr(colon + 1);
    }
    if (host.empty() || port_str.empty() || port_str.find_first_not_of("0123456789") != std::string::npos) {
        return false;
    }
    errno = 0;
    unsigned long val = std::strtoul(port_str.c_str(), nullptr, 10);
    if (errno == ERANGE || val == 0 || val > 65535) return false;
    port = static_cast<std::uint16_t>(val);
    return true;
}

bool ascii_iequals_sv(std::string_view a, std::string_view b) noexcept {
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (std::tolower(static_cast<unsigned char>(a[i])) != std::tolower(static_cast<unsigned char>(b[i]))) {
            return false;
        }
    }
    return true;
}

bool is_loopback_host(const std::string& host) {
    std::string_view h(host);
    if (ascii_iequals_sv(h, "localhost") || h == "::1" || h == "0:0:0:0:0:0:0:1") return true;
    return h.size() >= 4 && h.compare(0, 4, "127.") == 0;
}

// Landlock constants matching uapi/linux/landlock.h.
constexpr std::uint64_t kFsExecute = 1ull << 0;
constexpr std::uint64_t kFsWriteFile = 1ull << 1;
constexpr std::uint64_t kFsReadFile = 1ull << 2;
constexpr std::uint64_t kFsReadDir = 1ull << 3;
constexpr std::uint64_t kFsMakeAll = 0x1ff0ull;
constexpr std::uint64_t kFsRefer = 1ull << 13;
constexpr std::uint64_t kFsTruncate = 1ull << 14;
constexpr std::uint64_t kFsIoctlDev = 1ull << 15;
constexpr std::uint64_t kNetBindTCP = 1ull << 0;
constexpr std::uint64_t kNetConnectTCP = 1ull << 1;
constexpr std::uint64_t kScopeAbstractUnix = 1ull << 0;
constexpr std::uint64_t kScopeSignal = 1ull << 1;

std::uint64_t handled_fs_for_abi(int abi) {
    std::uint64_t fs = kFsExecute | kFsWriteFile | kFsReadFile | kFsReadDir | kFsMakeAll;
    if (abi >= 2) fs |= kFsRefer;
    if (abi >= 3) fs |= kFsTruncate;
    if (abi >= 5) fs |= kFsIoctlDev;
    return fs;
}

// Classic BPF constants for seccomp.
constexpr std::uint32_t kSecRetKill = 0x80000000u;
constexpr std::uint32_t kSecRetErrnoEperm = 0x00050001u;
constexpr std::uint32_t kSecRetAllow = 0x7fff0000u;
constexpr std::uint32_t kX32Bit = 0x40000000u;

constexpr std::uint16_t kBpfLdWAbs = 0x20;
constexpr std::uint16_t kBpfJeqK = 0x15;
constexpr std::uint16_t kBpfJgeK = 0x35;
constexpr std::uint16_t kBpfJmpJA = 0x05;
constexpr std::uint16_t kBpfAndK = 0x54;
constexpr std::uint16_t kBpfRetK = 0x06;

constexpr std::uint32_t kOffNr = 0;
constexpr std::uint32_t kOffArch = 4;
constexpr std::uint32_t kOffArg0 = 16;
constexpr std::uint32_t kOffArg1 = 24;
constexpr std::uint32_t kOffArg2 = 32;
constexpr std::uint32_t kOffArg3 = 40;

constexpr std::uint32_t kAfUnix = 1;
constexpr std::uint32_t kAfInet = 2;
constexpr std::uint32_t kAfInet6 = 10;
constexpr std::uint32_t kAfNetlink = 16;
constexpr std::uint32_t kNetlinkRoute = 0;
constexpr std::uint32_t kMsgFastopen = 0x20000000u;
constexpr std::uint32_t kSockStream = 1;
constexpr std::uint32_t kSockTypeMask = 0xf;
constexpr std::uint32_t kSolSocket = 1;
constexpr std::uint32_t kSoLinger = 13;
constexpr std::uint32_t kIpprotoTcp = 6;
constexpr std::uint32_t kSockDgram = 2;
constexpr std::uint32_t kIpprotoUdp = 17;
constexpr std::uint32_t kIpprotoMptcp = 262;

struct ArchNums {
    std::uint32_t audit;
    std::uint32_t socket, socketpair, ptrace;
    std::uint32_t uring_setup, uring_enter, uring_register;
    std::uint32_t sendto, sendmsg, sendmmsg, listen, accept, accept4, setsockopt;
};

ArchNums arch_nums_for(CpuArch arch) {
    if (arch == CpuArch::arm64) {
        return {0xc00000b7u, 198, 199, 117, 425, 426, 427, 206, 211, 269, 201, 202, 242, 208};
    }
    return {0xc000003eu, 41, 53, 101, 425, 426, 427, 44, 46, 307, 50, 43, 288, 54};
}

struct SymInsn {
    std::string label;
    std::uint16_t code = 0;
    std::uint32_t k = 0;
    std::string jt;
    std::string jf;
};

enum class NetSecMode { open, closed, tcp_only };

void assemble_bpf(const std::vector<SymInsn>& src, std::vector<BpfInsn>& out) {
    out.resize(src.size());
    auto resolve = [&](std::size_t idx, const std::string& lbl) -> std::uint8_t {
        if (lbl.empty()) return 0;
        for (std::size_t k = idx + 1; k < src.size(); ++k) {
            if (src[k].label == lbl) return static_cast<std::uint8_t>(k - idx - 1);
        }
        return 0;
    };
    for (std::size_t i = 0; i < src.size(); ++i) {
        const SymInsn& s = src[i];
        BpfInsn b{};
        b.code = s.code;
        b.k = s.k;
        if (s.code == kBpfJmpJA) {
            b.k = resolve(i, s.jt);
        } else {
            b.jt = resolve(i, s.jt);
            b.jf = resolve(i, s.jf);
        }
        out[i] = b;
    }
}

// allow_udp (egress ports, v1's --net-tcp): inet UDP datagram sockets too, for the resolver; TCP stays Landlock's.
// own_listener (net_listen_tcp): listen and accept too, on a port Landlock let it bind.
void build_seccomp(CpuArch arch, bool net_deny, bool has_ports, bool allow_udp, bool own_listener, bool no_ssh,
                   LinuxWallPlan& dst) {
    const ArchNums a = arch_nums_for(arch);
    NetSecMode mode = NetSecMode::open;
    if (net_deny && has_ports) mode = NetSecMode::tcp_only;
    else if (net_deny) mode = NetSecMode::closed;
    const bool tfo_no_ssh = no_ssh && !net_deny;

    std::vector<SymInsn> p;
    p.push_back({"", kBpfLdWAbs, kOffArch, "", ""});
    p.push_back({"", kBpfJeqK, a.audit, "", "kill"});
    p.push_back({"", kBpfLdWAbs, kOffNr, "", ""});
    p.push_back({"", kBpfJgeK, kX32Bit, "kill", ""});
    dst.seccomp_descriptions.push_back("kill: foreign arch or x32 syscall");

    p.push_back({"", kBpfJeqK, a.socket, "socket", ""});
    p.push_back({"", kBpfJeqK, a.socketpair, "pair", ""});
    for (std::uint32_t nr : {a.ptrace, a.uring_setup, a.uring_enter, a.uring_register}) {
        p.push_back({"", kBpfJeqK, nr, "eperm", ""});
    }
    dst.seccomp_descriptions.push_back("eperm: ptrace and io_uring");
    // A walled seat passes its connections to the server as descriptors. Closing a lingering socket waits as long as
    // its opener chose, and whoever drops the last copy waits, however the seat hid it (queued in another socket it
    // passed, past the room of one message): so no socket made in a wall can be given a linger.
    p.push_back({"", kBpfJeqK, a.setsockopt, "sockopt", ""});
    dst.seccomp_descriptions.push_back("eperm: setsockopt(SO_LINGER)");

    if (mode == NetSecMode::open && tfo_no_ssh) {
        p.push_back({"", kBpfJeqK, a.sendto, "flags3", ""});
        p.push_back({"", kBpfJeqK, a.sendmmsg, "flags3", ""});
        p.push_back({"", kBpfJeqK, a.sendmsg, "flags2", ""});
        dst.seccomp_descriptions.push_back("eperm: sendto/sendmsg/sendmmsg with MSG_FASTOPEN");
    } else if (mode == NetSecMode::tcp_only) {
        p.push_back({"", kBpfJeqK, a.sendto, "flags3", ""});
        p.push_back({"", kBpfJeqK, a.sendmmsg, "flags3", ""});
        p.push_back({"", kBpfJeqK, a.sendmsg, "flags2", ""});
        if (own_listener) {
            dst.seccomp_descriptions.push_back("eperm: MSG_FASTOPEN");
        } else {
            p.push_back({"", kBpfJeqK, a.listen, "eperm", ""});
            p.push_back({"", kBpfJeqK, a.accept, "eperm", ""});
            p.push_back({"", kBpfJeqK, a.accept4, "eperm", ""});
            dst.seccomp_descriptions.push_back("eperm: MSG_FASTOPEN, listen, accept, accept4");
        }
    }
    p.push_back({"", kBpfJmpJA, 0, "allow", ""});

    if (mode == NetSecMode::tcp_only || tfo_no_ssh) {
        p.push_back({"flags3", kBpfLdWAbs, kOffArg3, "", ""});
        p.push_back({"", kBpfJmpJA, 0, "fastopen", ""});
        p.push_back({"flags2", kBpfLdWAbs, kOffArg2, "", ""});
        p.push_back({"fastopen", kBpfAndK, kMsgFastopen, "", ""});
        p.push_back({"", kBpfJeqK, 0, "allow", "eperm"});
    }

    p.push_back({"sockopt", kBpfLdWAbs, kOffArg1, "", ""});
    p.push_back({"", kBpfJeqK, kSolSocket, "", "allow"});
    p.push_back({"", kBpfLdWAbs, kOffArg2, "", ""});
    p.push_back({"", kBpfJeqK, kSoLinger, "eperm", "allow"});

    p.push_back({"socket", kBpfLdWAbs, kOffArg0, "", ""});
    p.push_back({"", kBpfJeqK, kAfUnix, "eperm", ""});
    dst.seccomp_descriptions.push_back("eperm: socket(AF_UNIX)");

    if (mode == NetSecMode::open && tfo_no_ssh) {
        p.push_back({"", kBpfJeqK, kAfInet, "mptcp", ""});
        p.push_back({"", kBpfJeqK, kAfInet6, "mptcp", "allow"});
        p.push_back({"mptcp", kBpfLdWAbs, kOffArg2, "", ""});
        p.push_back({"", kBpfJeqK, kIpprotoMptcp, "eperm", "allow"});
        dst.seccomp_descriptions.push_back("eperm: IPPROTO_MPTCP");
    } else if (mode == NetSecMode::open) {
        p.push_back({"", kBpfJmpJA, 0, "allow", ""});
    } else if (mode == NetSecMode::closed) {
        p.push_back({"", kBpfJeqK, kAfNetlink, "netlink", ""});
        p.push_back({"", kBpfJmpJA, 0, "eperm", ""});
        dst.seccomp_descriptions.push_back("eperm: all non-AF_NETLINK inet/packet sockets");
    } else if (mode == NetSecMode::tcp_only) {
        p.push_back({"", kBpfJeqK, kAfNetlink, "netlink", ""});
        p.push_back({"", kBpfJeqK, kAfInet, "inet", ""});
        p.push_back({"", kBpfJeqK, kAfInet6, "inet", "eperm"});
        p.push_back({"inet", kBpfLdWAbs, kOffArg1, "", ""});
        p.push_back({"", kBpfAndK, kSockTypeMask, "", ""});
        if (allow_udp) {
            p.push_back({"", kBpfJeqK, kSockStream, "", "dgram"});
        } else {
            p.push_back({"", kBpfJeqK, kSockStream, "", "eperm"});
        }
        p.push_back({"", kBpfLdWAbs, kOffArg2, "", ""});
        p.push_back({"", kBpfJeqK, 0, "allow", ""});
        p.push_back({"", kBpfJeqK, kIpprotoTcp, "allow", "eperm"});
        if (allow_udp) {
            p.push_back({"dgram", kBpfJeqK, kSockDgram, "", "eperm"});
            p.push_back({"", kBpfLdWAbs, kOffArg2, "", ""});
            p.push_back({"", kBpfJeqK, 0, "allow", ""});
            p.push_back({"", kBpfJeqK, kIpprotoUdp, "allow", "eperm"});
            dst.seccomp_descriptions.push_back("eperm: inet sockets but TCP streams and UDP datagrams; non-netlink sockets");
        } else {
            dst.seccomp_descriptions.push_back("eperm: non-TCP inet or non-netlink sockets");
        }
    }

    if (mode != NetSecMode::open) {
        p.push_back({"netlink", kBpfLdWAbs, kOffArg2, "", ""});
        p.push_back({"", kBpfJeqK, kNetlinkRoute, "allow", "eperm"});
        dst.seccomp_descriptions.push_back("eperm: NETLINK non-ROUTE (sock_diag blocked)");
    }

    const std::string pair_not_unix = (mode == NetSecMode::open) ? "allow" : "eperm";
    p.push_back({"pair", kBpfLdWAbs, kOffArg0, "", ""});
    p.push_back({"", kBpfJeqK, kAfUnix, "", pair_not_unix});
    p.push_back({"", kBpfLdWAbs, kOffArg1, "", ""});
    p.push_back({"", kBpfAndK, kSockTypeMask, "", ""});
    p.push_back({"", kBpfJeqK, kSockStream, "allow", "eperm"});

    p.push_back({"allow", kBpfRetK, kSecRetAllow, "", ""});
    p.push_back({"eperm", kBpfRetK, kSecRetErrnoEperm, "", ""});
    p.push_back({"kill", kBpfRetK, kSecRetKill, "", ""});

    assemble_bpf(p, dst.seccomp_program);
}

std::vector<std::string> ancestors_sorted(const std::vector<std::string>& paths) {
    std::set<std::string> set;
    for (const std::string& p : paths) {
        std::string cur = lexically_clean_posix(p);
        for (;;) {
            const std::size_t sl = cur.rfind('/');
            if (sl == std::string::npos || sl == 0) break;
            cur = cur.substr(0, sl);
            set.insert(cur);
        }
    }
    return std::vector<std::string>(set.begin(), set.end());
}

std::vector<std::string> link_literals_for(const std::vector<std::string>& spellings) {
    std::vector<std::string> out;
    auto expand_first_symlink_hop = [&](const std::string& cur_raw, std::string& next_target) -> bool {
        next_target.clear();
#if !defined(_WIN32)
        const std::string clean = lexically_clean_posix(cur_raw);
        std::size_t pos = 1;
        while (pos <= clean.size()) {
            const std::size_t sl = clean.find('/', pos);
            const std::string prefix = (sl == std::string::npos) ? clean : clean.substr(0, sl);
            struct stat st{};
            if (cached_lstat(prefix.c_str(), st) && S_ISLNK(st.st_mode)) {
                push_unique(out, prefix);
                char lbuf[PATH_MAX];
                const ssize_t n = ::readlink(prefix.c_str(), lbuf, sizeof(lbuf) - 1);
                if (n > 0) {
                    lbuf[n] = '\0';
                    std::string target(lbuf);
                    if (target[0] != '/') {
                        const std::size_t psl = prefix.rfind('/');
                        const std::string parent =
                            (psl == std::string::npos || psl == 0) ? "/" : prefix.substr(0, psl);
                        target = (parent == "/") ? ("/" + target) : (parent + "/" + target);
                    }
                    const std::string rest = (sl == std::string::npos) ? std::string{} : clean.substr(sl);
                    next_target = lexically_clean_posix(target + rest);
                    return true;
                }
                return false;
            }
            if (sl == std::string::npos) break;
            pos = sl + 1;
        }
#else
        (void)cur_raw;
#endif
        return false;
    };
    for (const std::string& sp : spellings) {
        std::string cur = lexically_clean_posix(sp);
        push_unique(out, cur);
        for (int hop = 0; hop < 16; ++hop) {
            std::string next;
            if (!expand_first_symlink_hop(cur, next) || next.empty() || next == cur) break;
            cur = std::move(next);
        }
    }
    return out;
}

std::string resolve_command_on_path(const std::string& name, const std::string& cwd, const std::vector<std::string>& env,
                                    std::string& out_spelled, std::string& out_target, Refusal& err) {
    auto finish = [&](const std::string& candidate) -> std::string {
        const std::string abs = is_abs(candidate) ? lexically_clean_posix(candidate)
                                                  : lexically_clean_posix(cwd + "/" + candidate);
#if !defined(_WIN32)
        struct stat st{};
        if (!cached_stat(abs.c_str(), st)) {
            err = {"not_found", name + " does not exist"};
            return {};
        }
        if (S_ISDIR(st.st_mode) || (st.st_mode & 0111) == 0) {
            err = {"not_executable", abs + " is not an executable file"};
            return {};
        }
#endif
        out_spelled = abs;
        out_target = real_if_exists(abs);
        return out_target;
    };

    if (name.find('/') != std::string::npos) return finish(name);
    std::string path_val = "/usr/bin:/bin";
    for (const std::string& kv : env) {
        if (kv.rfind("PATH=", 0) == 0) {
            path_val = kv.substr(5);
            break;
        }
    }
    std::size_t pos = 0;
    while (pos <= path_val.size()) {
        std::size_t colon = path_val.find(':', pos);
        std::string dir = (colon == std::string::npos) ? path_val.substr(pos) : path_val.substr(pos, colon - pos);
        if (!dir.empty()) {
            const std::string cand = trim_trailing_slashes(dir) + "/" + name;
            if (exists_exec(cand)) return finish(cand);
        }
        if (colon == std::string::npos) break;
        pos = colon + 1;
    }
    err = {"not_found", name + " is on no PATH entry or does not exist"};
    return {};
}

}  // namespace

// ---- Public API ----

LiteralSecretDetector::LiteralSecretDetector(std::vector<std::string> literals, bool include_defaults)
    : literals_(std::move(literals)), include_defaults_(include_defaults) {}

bool LiteralSecretDetector::contains_secret(const std::string& text, std::string& out_reason) const {
    for (const std::string& lit : literals_) {
        if (lit.size() >= 6 && text.find(lit) != std::string::npos) {
            out_reason = "registered vault secret literal";
            return true;
        }
    }
    if (include_defaults_) return default_secret_detector().contains_secret(text, out_reason);
    return false;
}

const SecretDetector& default_secret_detector() {
    static const DefaultSecretDetector d;
    return d;
}

bool EnvArgvGuard::check(const std::vector<std::string>& argv, const std::vector<std::string>& env,
                         const SecretDetector& detector, std::vector<SecretFinding>& out_findings) {
    out_findings.clear();
    for (std::size_t i = 0; i < argv.size(); ++i) {
        std::string reason;
        if (detector.contains_secret(argv[i], reason)) {
            out_findings.push_back(SecretFinding{"argv[" + std::to_string(i) + "]", reason});
        }
    }
    for (const std::string& entry : env) {
        const std::size_t eq = entry.find('=');
        const std::string name = (eq == std::string::npos) ? entry : entry.substr(0, eq);
        const std::string val = (eq == std::string::npos) ? std::string{} : entry.substr(eq + 1);
        std::string reason;
        if (detector.contains_secret(val, reason) || detector.contains_secret(entry, reason)) {
            out_findings.push_back(SecretFinding{"env:" + name, reason});
        }
    }
    return out_findings.empty();
}

bool push_guard_place(const std::string& path, const std::string& nexus_dir) {
    if (nexus_dir.empty() || !under_path_casefolded(path, nexus_dir) || path.size() <= nexus_dir.size() + 1) return false;
    const std::string rel = path.substr(nexus_dir.size() + 1);
    const std::size_t end = std::min(rel.find('/'), rel.size());
    const std::string first = rel.substr(0, end);
    if (eq_casefolded(first, "push-guard")) return true;
    for (const char* own : {"work", "tmp", "ais", "mcp", "harness", "accounts", "vault", "broker", "nexus-config", "profile"}) {
        if (eq_casefolded(first, own)) return false;
    }
    if (end == rel.size()) return false;
    const std::string rest = rel.substr(end + 1);
    return eq_casefolded(rest.substr(0, std::min(rest.find('/'), rest.size())), "push-guard");
}

std::vector<std::string> wall_floor(const std::vector<std::string>& paths, const std::string& ai_home,
                                    const std::string& login_home, const std::vector<std::string>& extra_protected,
                                    std::vector<std::string>* dropped) {
    [[maybe_unused]] FsCacheScope fs_cache;
    std::vector<std::string> kept;
    const bool login_nul = login_home.find('\0') != std::string::npos;
    const bool ai_ok = plain_dir_token(ai_home) && !login_nul;
    const std::string c_login = (login_home.empty() || login_nul) ? std::string{} : trim_trailing_slashes(lexically_clean_posix(login_home));
    const std::string r_login = (login_home.empty() || login_nul) ? std::string{} : real_if_exists(login_home);

    std::vector<std::string> resolved_protected;
    for (const std::string& pr : extra_protected) {
        if (pr.empty()) continue;
        const std::string cpr = fold_firmlink(trim_trailing_slashes(lexically_clean_posix(pr)));
        push_unique(resolved_protected, cpr);
        if (plain_dir_token(cpr)) {
            push_unique(resolved_protected, fold_firmlink(real_if_exists(cpr)));
        }
    }
    std::vector<std::string> core_prot;
    collect_ambient_and_env_core_homes(nullptr, nullptr, core_prot);
    for (const std::string& cp : core_prot) {
        if (!cp.empty()) push_unique(resolved_protected, fold_firmlink(cp));
    }
    append_login_protected_subpaths(c_login, r_login, false, resolved_protected);
    const std::string c_ai = ai_ok ? fold_firmlink(trim_trailing_slashes(lexically_clean_posix(ai_home))) : std::string{};
    const std::string r_ai = ai_ok ? fold_firmlink(real_if_exists(ai_home)) : std::string{};
    const std::string f_c_login = c_login.empty() ? std::string{} : fold_firmlink(c_login);
    const std::string f_r_login = r_login.empty() ? std::string{} : fold_firmlink(r_login);

    auto violates_floor_single = [&](const std::string& cand_raw) -> bool {
        const std::string cand = fold_firmlink(trim_trailing_slashes(cand_raw));
        static const char* const kTopRoots[] = {
            "/", "/Users", "/Volumes", "/Library", "/System", "/System/Volumes",
            "/System/Volumes/Data", "/home", "/private", "/private/var", "/private/tmp", "/tmp",
        };
        for (const char* tr : kTopRoots) {
            if (cand == tr || eq_casefolded(cand, tr)) {
                return true;
            }
        }
        if (under_path_casefolded(cand, "/proc")) {
            return true;
        }
        for (const std::string& lh : {f_c_login, f_r_login}) {
            if (lh.empty()) continue;
            if (under_path_casefolded(lh, cand)) return true;
            for (const std::string& nexus_dir : nexus_dirs(lh, {})) {
                if (!under_path_casefolded(cand, nexus_dir)) continue;
                if (is_wrap_dir_name(nexus_dir)) return true;
                auto under_strict_child = [&](const std::string& parent) -> bool {
                    return under_path_casefolded(cand, parent) && !eq_casefolded(cand, parent);
                };
                auto under_ais_memory = [&](const std::string& ais_root) -> bool {
                    if (!under_strict_child(ais_root) || cand.size() <= ais_root.size() + 1) return false;
                    const std::string rel = cand.substr(ais_root.size() + 1);
                    const std::size_t sl = rel.find('/');
                    if (sl == std::string::npos || sl == 0) return false;
                    const std::string tail = rel.substr(sl + 1);
                    return eq_casefolded(tail, "memory") || under_path_casefolded("/" + tail, "/memory");
                };
                auto under_two_seg_harness = [&](const std::string& hroot) -> bool {
                    if (!under_path_casefolded(cand, hroot) || cand.size() <= hroot.size() + 1) return false;
                    const std::string rel = cand.substr(hroot.size() + 1);
                    const std::size_t slash = rel.find('/');
                    return slash != std::string::npos && slash > 0 && slash + 1 < rel.size();
                };
                // <driver>/<ai>/<account> (drivers/rooms.h harness_home): what holds an AI's accounts is no home.
                auto under_three_seg_harness = [&](const std::string& hroot) -> bool {
                    if (!under_two_seg_harness(hroot)) return false;
                    const std::size_t ai = cand.find('/', cand.find('/', hroot.size() + 1) + 1);
                    return ai != std::string::npos && ai + 1 < cand.size();
                };
                const bool under_harness_account =
                    under_two_seg_harness(nexus_dir + "/server/harness") ||
                    under_two_seg_harness(nexus_dir + "/harness") ||
                    under_three_seg_harness(nexus_dir + "/server/harness-accounts") ||
                    under_three_seg_harness(nexus_dir + "/harness-accounts");
                auto under_releases_drivers = [&](const std::string& rel_root) -> bool {
                    if (!under_strict_child(rel_root) || cand.size() <= rel_root.size() + 1) return false;
                    const std::string rel = cand.substr(rel_root.size() + 1);
                    const std::size_t sl = rel.find('/');
                    if (sl == std::string::npos || sl == 0) return false;
                    const std::string drv_root = rel_root + "/" + rel.substr(0, sl) + "/drivers";
                    return under_strict_child(drv_root);
                };
                auto under_ro_bin_tree = [&](const std::string& base_root) -> bool {
                    return under_strict_child(base_root + "/builds") ||
                           under_path_casefolded(cand, base_root + "/harness-binaries") ||
                           under_strict_child(base_root + "/current/drivers") ||
                           under_strict_child(base_root + "/drivers") ||
                           under_releases_drivers(base_root + "/releases");
                };
                const bool allowed_nx =
                    push_guard_place(cand, nexus_dir) ||
                    under_ro_bin_tree(nexus_dir + "/server") ||
                    under_ro_bin_tree(nexus_dir) ||
                    under_harness_account ||
                    under_strict_child(nexus_dir + "/work") ||
                    under_strict_child(nexus_dir + "/tmp") ||
                    under_ais_memory(nexus_dir + "/ais") ||
                    under_ais_memory(nexus_dir + "/server/ais");
                if (!allowed_nx) return true;
            }
        }
        for (const std::string& ah : {c_ai, r_ai}) {
            if (ah.empty()) continue;
            if (under_path_casefolded(ah, cand) && !eq_casefolded(ah, cand)) {
                return true;
            }
        }
        for (const std::string& pr : resolved_protected) {
            if (pr.empty()) continue;
            if (under_path_casefolded(cand, pr) || under_path_casefolded(pr, cand)) {
                return true;
            }
        }
        return false;
    };

    for (const std::string& raw : paths) {
        const std::string p = trim_trailing_slashes(raw);
        bool bad = !ai_ok || !plain_dir_token(p) || p.find(':') != std::string::npos;
        if (!bad) {
            const std::string c_p = trim_trailing_slashes(lexically_clean_posix(p));
            if (violates_floor_single(p) || violates_floor_single(c_p)) {
                bad = true;
            } else {
                const std::string r_p = real_if_exists(p);
                if (!plain_dir_token(r_p) || r_p.find(':') != std::string::npos ||
                    (r_p != c_p && violates_floor_single(r_p))) {
                    bad = true;
                }
            }
        }
        if (bad) {
            if (dropped != nullptr) dropped->push_back(raw);
        } else {
            push_unique(kept, p);
        }
    }
    return kept;
}

RefusalStatus check_command_line(const std::string& shell_line, const std::string& cwd, const std::string& ai_home,
                                 const std::string& login_home, const std::string& tmp_dir,
                                 const std::string& core_root, const std::vector<std::string>& own_dirs) {
    [[maybe_unused]] FsCacheScope fs_cache;
    if (shell_line.find('\0') != std::string::npos || cwd.find('\0') != std::string::npos ||
        ai_home.find('\0') != std::string::npos || login_home.find('\0') != std::string::npos ||
        tmp_dir.find('\0') != std::string::npos || core_root.find('\0') != std::string::npos) {
        return RefusalStatus{false, "nul_byte_refused", "command or path contains embedded NUL byte"};
    }
    const auto cmds = tokenize_simple_commands(shell_line);
    return check_commands_impl(cmds, cwd, ai_home, login_home, tmp_dir, core_root, own_dirs);
}

RefusalStatus check_exec_argv(const std::vector<std::string>& argv, const std::string& cwd, const std::string& ai_home,
                              const std::string& login_home, const std::string& tmp_dir,
                              const std::string& core_root, const std::vector<std::string>& own_dirs) {
    [[maybe_unused]] FsCacheScope fs_cache;
    if (cwd.find('\0') != std::string::npos || ai_home.find('\0') != std::string::npos ||
        login_home.find('\0') != std::string::npos || tmp_dir.find('\0') != std::string::npos ||
        core_root.find('\0') != std::string::npos) {
        return RefusalStatus{false, "nul_byte_refused", "path contains embedded NUL byte"};
    }
    for (const std::string& a : argv) {
        if (a.find('\0') != std::string::npos) {
            return RefusalStatus{false, "nul_byte_refused", "argv element contains embedded NUL byte"};
        }
    }
    if (argv.empty()) return RefusalStatus{true, {}, {}};
    if (is_shell_runner(argv[0]) && argv.size() >= 3 && (argv[1] == "-c" || argv[1] == "-lc")) {
        return check_command_line(argv[2], cwd, ai_home, login_home, tmp_dir, core_root, own_dirs);
    }
    return check_commands_impl({argv}, cwd, ai_home, login_home, tmp_dir, core_root, own_dirs);
}

std::string ssh_stand_in_script(const std::string& program) {
    std::string use = "action run with host and command, then action wait with the job id for a long one";
    if (program == "scp") use = "action copy_to (host, path, remote) to send a file, action copy_from to fetch one";
    else if (program == "sftp") use = "action copy_from (host, remote, path) to fetch a file, action copy_to to send one";
    return "#!/bin/sh\n"
           "# Written by nexus app/wall (no direct ssh in sandbox).\n"
           "echo \"" +
           program + ": there is no ssh in your sandbox, by design: no ssh keys, no ssh agent, and port 22 is closed. "
                     "Use the nexus_ssh tool (" +
           use +
           "). git pull and git push to GitHub work directly through your workspace grant.\" >&2\n"
           "exit 255\n";
}

RefusalStatus write_ssh_stand_ins(const std::string& dir) {
    if (!is_abs(dir) || !exists_dir(dir)) {
        return RefusalStatus{false, "bad_stand_ins", "ssh_stand_in_dir must be an existing absolute directory"};
    }
#if defined(_WIN32)
    (void)dir;
    return RefusalStatus{true, {}, {}};
#else
    static const char* const kTools[] = {"ssh", "scp", "sftp", "slogin", "ssh-add", "ssh-keygen", "ssh-agent",
                                         "ssh-keyscan"};
    for (const char* name : kTools) {
        const std::string path = trim_trailing_slashes(dir) + "/" + name;
        const std::string script = ssh_stand_in_script(name);
        const std::string tmp = path + ".tmp";
        const int fd = ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, 0700);
        if (fd < 0) return RefusalStatus{false, "stand_in_io", "cannot write " + path};
        std::size_t off = 0;
        while (off < script.size()) {
            ssize_t n = ::write(fd, script.data() + off, script.size() - off);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) {
                ::close(fd);
                ::unlink(tmp.c_str());
                return RefusalStatus{false, "stand_in_io", "short write to " + path};
            }
            off += static_cast<std::size_t>(n);
        }
        ::close(fd);
        if (::rename(tmp.c_str(), path.c_str()) != 0 || ::chmod(path.c_str(), 0700) != 0) {
            return RefusalStatus{false, "stand_in_io", "cannot finalize " + path};
        }
    }
    return RefusalStatus{true, {}, {}};
#endif
}

RefusalStatus wire_push_guard(const std::string& guard_dir, std::vector<std::string>& env,
                              std::vector<std::string>& read_dirs, std::string& notice, bool require_present) {
    notice.clear();
    if (guard_dir.empty()) {
        if (require_present) return RefusalStatus{false, "push_guard_missing", "push guard path is empty"};
        notice = "push_guard: none configured";
        return RefusalStatus{true, {}, {}};
    }
    if (!exists_dir(guard_dir)) {
        if (require_present) return RefusalStatus{false, "push_guard_missing", "push guard missing at " + guard_dir};
        notice = "push_guard: none installed at " + guard_dir;
        return RefusalStatus{true, {}, {}};
    }
#if !defined(_WIN32)
    struct stat st{};
    if (!cached_lstat(guard_dir.c_str(), st) || !S_ISDIR(st.st_mode)) {
        return RefusalStatus{false, "push_guard_invalid", "push guard at " + guard_dir + " must be a real directory"};
    }
    if ((st.st_mode & 0022) != 0 || (st.st_uid != ::getuid() && st.st_uid != 0)) {
        return RefusalStatus{false, "push_guard_tamper",
                             "push guard " + guard_dir + " is owned or writable by another user"};
    }
    const std::string hooks_dir = trim_trailing_slashes(guard_dir) + "/git-hooks";
    if (!exists_dir(hooks_dir)) {
        return RefusalStatus{false, "push_guard_invalid", "push guard missing git-hooks/ at " + hooks_dir};
    }
#else
    const std::string hooks_dir = trim_trailing_slashes(guard_dir) + "/git-hooks";
#endif
    const std::string real_guard = real_if_exists(guard_dir);
    const std::string real_hooks = real_if_exists(hooks_dir);
    push_unique(read_dirs, real_guard);

    int count = 0;
    for (auto it = env.begin(); it != env.end();) {
        if (it->rfind("GIT_CONFIG_COUNT=", 0) == 0) {
            count = std::atoi(it->c_str() + 17);
            it = env.erase(it);
        } else {
            ++it;
        }
    }
    if (count < 0) count = 0;
    env.push_back("GIT_CONFIG_KEY_" + std::to_string(count) + "=core.hooksPath");
    env.push_back("GIT_CONFIG_VALUE_" + std::to_string(count) + "=" + real_hooks);
    env.push_back("GIT_CONFIG_COUNT=" + std::to_string(count + 1));
    return RefusalStatus{true, {}, {}};
}

const std::vector<std::string>& darwin_system_roots() {
    static const std::vector<std::string> roots = {
        "/usr",
        "/bin",
        "/sbin",
        "/opt/homebrew",
        "/opt/local",
        "/System/Library",
        "/System/Cryptexes",
        "/System/Volumes/Preboot/Cryptexes",
        "/System/iOSSupport",
        "/System/DriverKit",
        "/Library/Developer",
        "/Library/Frameworks",
        "/Library/Apple",
        "/Library/Java",
        "/Library/Preferences/com.apple.dt.Xcode.plist",
        "/private/etc",
        "/private/var/select",
        "/private/var/db/timezone",
        "/dev",
        // Read and run, never written, as every root here. xcrun metal: the Metal Toolchain is a cryptex cryptexd mounts
        // here (com.apple.MobileAsset.MetalToolchain-*), beside Apple's other sealed images; v1 891ecba74. The rest of /private/var/run stays unlisted: only its metadata is read on the way down.
        "/private/var/run/com.apple.security.cryptexd/mnt",
    };
    return roots;
}

const std::vector<std::string>& linux_system_roots() {
    static const std::vector<std::string> roots = {
        "/usr", "/bin", "/sbin", "/lib", "/lib64", "/etc", "/run/systemd/resolve",
    };
    return roots;
}

const std::vector<std::string>& linux_proc_ro_files() {
    static const std::vector<std::string> files = {
        "/proc/cpuinfo",
        "/proc/meminfo",
        "/proc/stat",
        "/proc/version",
        "/proc/loadavg",
        "/proc/uptime",
        "/proc/filesystems",
        "/proc/sys/kernel/osrelease",
        "/proc/sys/kernel/ngroups_max",
        "/proc/sys/kernel/cap_last_cap",
        "/proc/sys/kernel/random/boot_id",
        "/proc/sys/vm/overcommit_memory",
    };
    return files;
}

WallPlan build_plan(const WallPolicySpec& spec, const HostCapabilities& host, const SecretDetector& detector,
                    WallObserver* observer) {
    [[maybe_unused]] FsCacheScope fs_cache;
    WallPlan plan;
    plan.role = spec.role;
    plan.os = host.os;
    plan.net_deny = spec.net_deny;
    plan.no_ssh = (spec.role != SeatRole::admin) ? true : spec.no_ssh;
    plan.no_unix_in_writes = (spec.role != SeatRole::admin) ? true : spec.no_unix_sockets_in_writes;
    plan.ssh_env_stripped = (spec.role != SeatRole::admin) ? true : spec.strip_agent_env;

    if (observer != nullptr) observer->on_step(WallStep::select_seat, &plan, spec.seat_name);

    // 1. Admin bypass vs strict non-admin enforcement.
    if (spec.admin_unwalled) {
        if (spec.role != SeatRole::admin) {
            plan.refusals.push_back({"non_admin_unwalled", "only the admin seat may run unwalled"});
        } else {
            plan.unwalled = true;
            plan.no_ssh = false;
            plan.ssh_env_stripped = false;
            plan.warnings.push_back("audit: admin seat '" + (spec.seat_name.empty() ? "admin" : spec.seat_name) +
                                    "' explicitly unwalled by policy");
        }
    }

    // 2. Check GPU flag.
    if (spec.allow_gpu && host.os != TargetOS::macos) {
        plan.refusals.push_back({"bad_gpu", "allow_gpu is macOS only; grant /dev/dri on Linux"});
    }

    // 3. Network egress allow-list validation.
    if (!spec.net_allow.empty() && !spec.net_deny) {
        plan.refusals.push_back({"bad_net", "net_allow requires net_deny"});
    }
    for (const std::string& hp : spec.net_allow) {
        std::string host_part;
        std::uint16_t port = 0;
        if (!parse_host_port(hp, host_part, port)) {
            plan.refusals.push_back({"bad_net", "invalid host:port in net_allow: " + hp});
        } else if (!is_loopback_host(host_part)) {
            plan.refusals.push_back({"bad_net", "non-loopback net_allow cannot be kernel-filtered by IP: " + hp});
        } else if (plan.no_ssh && port == 22) {
            plan.refusals.push_back({"bad_net", "net_allow port 22 conflicts with no_ssh (use nexus_ssh)"});
        } else {
            plan.net_ports.push_back(port);
        }
    }
    if (!spec.net_egress_tcp.empty() && !spec.net_deny) {
        plan.refusals.push_back({"bad_net", "net_egress_tcp requires net_deny"});
    }
    for (std::uint16_t port : spec.net_egress_tcp) {
        if (port == 0) {
            plan.refusals.push_back({"bad_net", "net_egress_tcp port 0 is invalid"});
        } else if (plan.no_ssh && port == 22) {
            plan.refusals.push_back({"bad_net", "net_egress_tcp port 22 conflicts with no_ssh (use nexus_ssh)"});
        } else if (std::find(plan.net_egress_ports.begin(), plan.net_egress_ports.end(), port) ==
                   plan.net_egress_ports.end()) {
            plan.net_egress_ports.push_back(port);
        }
    }
    if (!spec.net_listen_tcp.empty() && spec.net_egress_tcp.empty() && !spec.listen_without_egress) {
        plan.refusals.push_back({"bad_net", "net_listen_tcp requires net_egress_tcp"});
    }
    for (std::uint16_t port : spec.net_listen_tcp) {
        if (port != 0 && port < 1024) {
            plan.refusals.push_back({"bad_net", "net_listen_tcp wants 0 or a port from 1024 up"});
        } else if (std::find(plan.net_listen_ports.begin(), plan.net_listen_ports.end(), port) ==
                   plan.net_listen_ports.end()) {
            plan.net_listen_ports.push_back(port);
        }
    }

    // 4. Explicit deny_dirs & sibling homes + protected dirs.
    std::vector<std::string> core_homes;
    if (!plan.unwalled) {
        if (!spec.core_root.empty() && (!is_abs(spec.core_root) || spec.core_root.find('\0') != std::string::npos ||
                                        trim_trailing_slashes(lexically_clean_posix(spec.core_root)) == "/")) {
            plan.refusals.push_back({"bad_core_root", "core_root must be a non-root absolute path"});
        }
        if (!spec.login_home.empty()) {
            const std::string cl = trim_trailing_slashes(lexically_clean_posix(spec.login_home));
            if (!cl.empty() && cl != "/") push_unique(core_homes, cl + "/.nexus/core");
            const std::string rl = real_if_exists(spec.login_home);
            if (!rl.empty() && rl != "/") push_unique(core_homes, rl + "/.nexus/core");
        }
        collect_ambient_and_env_core_homes(&spec.caller_env, &spec.explicit_env, core_homes, spec.core_root);
    }
    std::vector<std::string> floor_protected = spec.sibling_homes;
    for (const std::string& ch : core_homes) push_unique(floor_protected, ch);
    for (const std::string& pd : spec.protected_dirs) {
        if (is_abs(pd)) push_unique(floor_protected, pd);
    }
    std::vector<std::string> all_denies = spec.deny_dirs;
    std::vector<std::string> implicit_nexus_server_denies;
    std::vector<std::string> login_home_forms;
    if (!plan.unwalled) {
        if (!spec.login_home.empty()) {
            const std::string clean_lh = trim_trailing_slashes(lexically_clean_posix(spec.login_home));
            const std::string real_lh = real_if_exists(clean_lh);
            push_unique(login_home_forms, (host.os == TargetOS::macos) ? fold_firmlink(clean_lh) : clean_lh);
            if (!real_lh.empty()) {
                push_unique(login_home_forms, (host.os == TargetOS::macos) ? fold_firmlink(real_lh) : real_lh);
            }
            all_denies.push_back(trim_trailing_slashes(spec.login_home) + "/.ssh");
            all_denies.push_back(trim_trailing_slashes(spec.login_home) + "/.config/nova-secrets");
            all_denies.push_back(trim_trailing_slashes(spec.login_home) + "/.config/nova-bus");
            for (std::string& own : nexus_dirs(spec.login_home, spec.state_dir)) {
                if (is_wrap_dir_name(own)) all_denies.push_back(std::move(own));
            }
            const std::string nx_srv_raw = trim_trailing_slashes(spec.login_home) + "/.nexus/server";
            all_denies.push_back(nx_srv_raw);
            all_denies.push_back(trim_trailing_slashes(spec.login_home) + "/.nexus/core");

            const std::string nx_srv_clean = trim_trailing_slashes(lexically_clean_posix(nx_srv_raw));
            const std::string nx_srv_real = real_if_exists(nx_srv_clean);
            bool caller_explicitly_denied = false;
            for (const std::string& exp_d : spec.deny_dirs) {
                if (!is_abs(exp_d)) continue;
                const std::string ec = trim_trailing_slashes(lexically_clean_posix(exp_d));
                const std::string er = real_if_exists(ec);
                auto covers = [&](const std::string& target, const std::string& denied) -> bool {
                    if (target.empty() || denied.empty()) return false;
                    return (host.os == TargetOS::macos)
                               ? under_path_casefolded(fold_firmlink(target), fold_firmlink(denied))
                               : under_path(target, denied);
                };
                if (covers(nx_srv_clean, ec) || covers(nx_srv_real, ec) ||
                    covers(nx_srv_clean, er) || covers(nx_srv_real, er)) {
                    caller_explicitly_denied = true;
                    break;
                }
            }
            if (!caller_explicitly_denied) {
                push_unique(implicit_nexus_server_denies, nx_srv_clean);
                if (!nx_srv_real.empty()) push_unique(implicit_nexus_server_denies, nx_srv_real);
            }
        }
        // The homes of every AI's harnesses under this server's own state, each with its login: denied whole, and the one that
        // is the seat's own given back, as with ~/.nexus/server above. A second layer: nothing grants the others.
        if (is_abs(spec.state_dir)) {
            for (const char* homes : {"/harness", "/harness-accounts"}) {
                const std::string raw = trim_trailing_slashes(lexically_clean_posix(spec.state_dir)) + homes;
                all_denies.push_back(raw);
                push_unique(implicit_nexus_server_denies, raw);
                if (const std::string real = real_if_exists(raw); !real.empty()) push_unique(implicit_nexus_server_denies, real);
            }
        }
        for (const std::string& ch : core_homes) {
            all_denies.push_back(ch);
        }
        for (const std::string& sib : spec.sibling_homes) {
            if (!sib.empty()) all_denies.push_back(sib);
        }
    }
    std::vector<std::string> inner_denies;  // clean and real spellings, as they are in plan.deny_dirs
    for (const std::string& d : spec.inner_deny_dirs) {
        all_denies.push_back(d);
        const std::string clean = trim_trailing_slashes(lexically_clean_posix(d));
        push_unique(inner_denies, clean);
        if (const std::string real = real_if_exists(clean); !real.empty()) push_unique(inner_denies, real);
    }
    const auto is_inner_deny = [&](const std::string& d) {
        return host.os == TargetOS::macos && std::find(inner_denies.begin(), inner_denies.end(), d) != inner_denies.end();
    };
    for (const std::string& d : all_denies) {
        if (!is_abs(d)) {
            plan.refusals.push_back({"bad_deny", "deny path must be absolute: " + d});
            continue;
        }
        const std::string clean = trim_trailing_slashes(lexically_clean_posix(d));
        if (clean == "/") {
            plan.refusals.push_back({"bad_deny", "deny / is invalid"});
            continue;
        }
        const std::string bp = bad_path_chars(host.os, clean);
        if (!bp.empty()) {
            plan.refusals.push_back({"bad_deny", "deny path " + clean + " " + bp});
            continue;
        }
        push_unique(plan.deny_dirs, clean);
        const std::string real = real_if_exists(clean);
        const bool valid_real = !real.empty() && bad_path_chars(host.os, real).empty();
        if (valid_real) push_unique(plan.deny_dirs, real);
        if (!plan.unwalled && host.os == TargetOS::linux_os &&
            (std::find(spec.deny_dirs.begin(), spec.deny_dirs.end(), d) != spec.deny_dirs.end() ||
             std::find(spec.inner_deny_dirs.begin(), spec.inner_deny_dirs.end(), d) != spec.inner_deny_dirs.end())) {
            // Linux grants these roots implicitly. As in v1, refuse a configured deny the grant cannot honor.
            const auto deny_inside = [&](const std::string& system_root) {
                return under_path(clean, system_root) || (valid_real && under_path(real, system_root));
            };
            const auto& roots = linux_system_roots();
            const auto root = std::find_if(roots.begin(), roots.end(), deny_inside);
            if (root != roots.end()) {
                plan.refusals.push_back(
                    {"deny_inside", "deny path " + clean + " lies inside system root " + *root +
                                        "; Linux cannot exclude it from the system read grant"});
            } else if (deny_inside(host.resolver_dir) || under_path(host.resolver_dir, clean) ||
                       (valid_real && under_path(host.resolver_dir, real))) {
                // The resolver probe reports the canonical parent directory of resolv.conf.
                plan.refusals.push_back(
                    {"deny_inside", "deny path " + clean + " overlaps resolver root " + host.resolver_dir +
                                        "; Linux cannot exclude it from the system read grant"});
            }
        }
    }

    for (const std::string& dw : spec.deny_write) {
        if (!is_abs(dw)) {
            plan.refusals.push_back({"bad_deny_write", "deny_write path must be absolute: " + dw});
            continue;
        }
        const std::string clean = trim_trailing_slashes(lexically_clean_posix(dw));
        if (clean == "/") {
            plan.refusals.push_back({"bad_deny_write", "deny_write / is invalid"});
            continue;
        }
        const std::string bp = bad_path_chars(host.os, clean);
        if (!bp.empty()) {
            plan.refusals.push_back({"bad_deny_write", "deny_write path " + clean + " " + bp});
            continue;
        }
        push_unique(plan.deny_write, clean);
        const std::string real = real_if_exists(clean);
        if (!real.empty() && bad_path_chars(host.os, real).empty()) push_unique(plan.deny_write, real);
    }

    for (const std::string& ds : spec.deny_sockets) {
        if (!is_abs(ds)) {
            plan.refusals.push_back({"bad_deny_sockets", "deny_sockets path must be absolute: " + ds});
            continue;
        }
        const std::string clean = trim_trailing_slashes(lexically_clean_posix(ds));
        if (clean == "/") {
            plan.refusals.push_back({"bad_deny_sockets", "deny_sockets / is invalid"});
            continue;
        }
        const std::string bp = bad_path_chars(host.os, clean);
        if (!bp.empty()) {
            plan.refusals.push_back({"bad_path", "deny_sockets " + bp});
            continue;
        }
        push_unique(plan.deny_sockets, clean);
        const std::string real = real_if_exists(clean);
        if (!real.empty() && bad_path_chars(host.os, real).empty()) push_unique(plan.deny_sockets, real);
    }

    for (int dfd : spec.dial_fds) {
        if (dfd < 3) {
            plan.refusals.push_back({"bad_dial_fd", "dial_fd must be >= 3: " + std::to_string(dfd)});
        } else if (std::find(plan.dial_fds.begin(), plan.dial_fds.end(), dfd) == plan.dial_fds.end()) {
            plan.dial_fds.push_back(dfd);
        }
    }

    std::vector<int> preserve_fds = plan.dial_fds;
    for (const int fd : spec.preserve_fds) {
        if (fd < 3) {
            plan.refusals.push_back({"bad_preserve_fd", "preserve_fd must be >= 3: " + std::to_string(fd)});
        } else {
            preserve_fds.push_back(fd);
        }
    }
    std::sort(preserve_fds.begin(), preserve_fds.end());
    preserve_fds.erase(std::unique(preserve_fds.begin(), preserve_fds.end()), preserve_fds.end());

    auto match_os_under = [&](const std::string& p, const std::string& r) -> bool {
        if (host.os == TargetOS::macos) {
            return under_path_casefolded(fold_firmlink(p), fold_firmlink(r));
        }
        return under_path(p, r);
    };
    auto is_implicit_nexus_server_deny = [&](const std::string& d) -> bool {
        for (const std::string& imp : implicit_nexus_server_denies) {
            if (host.os == TargetOS::macos) {
                if (eq_casefolded(fold_firmlink(d), fold_firmlink(imp))) return true;
            } else if (d == imp) {
                return true;
            }
        }
        return false;
    };
    auto under_os_path = [&](const std::string& path_a, const std::string& base) -> bool {
        return (host.os == TargetOS::macos) ? under_path_casefolded(path_a, base) : under_path(path_a, base);
    };
    auto eq_os_path = [&](const std::string& a, const std::string& b) -> bool {
        return (host.os == TargetOS::macos) ? eq_casefolded(a, b) : (a == b);
    };
    auto normalize_login_home_dot_nexus_prefix = [&](const std::string& raw_cand) -> std::string {
        if (raw_cand.empty() || login_home_forms.empty()) return raw_cand;
        const std::string cand = (host.os == TargetOS::macos)
                                     ? fold_firmlink(trim_trailing_slashes(raw_cand))
                                     : trim_trailing_slashes(raw_cand);
        for (const std::string& lh : login_home_forms) {
            if (!lh.empty() && under_os_path(cand, lh)) return cand;
        }
        // When spec.login_home was canonicalized before build_plan (e.g. macOS /var/folders/... ->
        // /private/var/folders/...) while a grant path still carries the unresolved prefix above login_home,
        // rewrite only the prefix before the first "/.nexus" segment iff that prefix resolves to login_home.
        for (const std::string_view own : kNexusDirs) {
            const std::string kDotNexus = "/" + std::string(own);
            for (std::size_t pos = 1; pos + kDotNexus.size() <= cand.size(); ++pos) {
                if (cand[pos] != '/') continue;
                const std::string_view seg(cand.data() + pos, kDotNexus.size());
                const bool match_seg = (host.os == TargetOS::macos) ? eq_casefolded(seg, kDotNexus) : (seg == kDotNexus);
                if (!match_seg) continue;
                const std::size_t after = pos + kDotNexus.size();
                if (after < cand.size() && cand[after] != '/') continue;
                const std::string prefix = cand.substr(0, pos);
                const std::string real_prefix_raw = real_if_exists(prefix);
                if (!real_prefix_raw.empty()) {
                    const std::string real_prefix =
                        (host.os == TargetOS::macos) ? fold_firmlink(real_prefix_raw) : real_prefix_raw;
                    for (const std::string& lh : login_home_forms) {
                        if (!lh.empty() && eq_os_path(real_prefix, lh)) {
                            return lh + cand.substr(pos);
                        }
                    }
                }
                break;
            }
        }
        return cand;
    };
    // <harness_root>/<driver>/<this seat>, and nothing below or beside it.
    auto is_seat_home_of = [&](const std::string& cand, const std::string& harness_root) -> bool {
        if (!under_os_path(cand, harness_root) || cand.size() <= harness_root.size() + 1) return false;
        const std::string rel = cand.substr(harness_root.size() + 1);
        const std::size_t slash = rel.find('/');
        return slash != std::string::npos && slash > 0 && slash + 1 < rel.size() &&
               rel.find('/', slash + 1) == std::string::npos && eq_os_path(rel.substr(slash + 1), spec.seat_name);
    };
    // <root>/<driver>/<this seat>/<account>: the home of a further account of the seat's (drivers/rooms.h harness_home).
    // A sign-in's seat is the directory beside such a home, <root>/<driver>/<ai>/.signin-<account> (signin/login_home.h).
    const bool sign_in_seat = spec.seat_name.rfind(".signin-", 0) == 0;
    auto is_account_home_of = [&](const std::string& cand, const std::string& accounts_root) -> bool {
        const std::size_t slash = cand.rfind('/');
        if (slash == std::string::npos || slash + 1 >= cand.size()) return false;
        if (!sign_in_seat) return is_seat_home_of(cand.substr(0, slash), accounts_root);
        const std::size_t ai = slash == 0 ? std::string::npos : cand.rfind('/', slash - 1);
        return ai != std::string::npos && ai + 1 < slash && eq_os_path(cand.substr(slash + 1), spec.seat_name) &&
               under_os_path(cand, accounts_root) && cand.substr(0, ai).rfind('/') == accounts_root.size();
    };
    auto is_valid_server_harness_seat_shape = [&](const std::string& raw_cand) -> bool {
        const std::string cand = normalize_login_home_dot_nexus_prefix(raw_cand);
        if (spec.seat_name.empty()) return false;
        return std::any_of(login_home_forms.begin(), login_home_forms.end(), [&](const std::string& lh) {
            return !lh.empty() && (is_seat_home_of(cand, lh + "/.nexus/server/harness") ||
                                   is_account_home_of(cand, lh + "/.nexus/server/harness-accounts"));
        });
    };
    // Every server's state directory: Nexus's own under the home, and the running server's, as named and as it is on disk.
    std::vector<std::string> state_roots;
    for (const std::string& lh : login_home_forms) {
        for (const std::string& own : nexus_dirs(lh, {})) {
            if (!is_wrap_dir_name(own)) push_unique(state_roots, own);
        }
    }
    if (is_abs(spec.state_dir)) {
        for (const std::string& raw : {trim_trailing_slashes(lexically_clean_posix(spec.state_dir)), real_if_exists(spec.state_dir)}) {
            if (!raw.empty() && raw != "/") push_unique(state_roots, host.os == TargetOS::macos ? fold_firmlink(raw) : raw);
        }
    }
    auto is_valid_harness_seat_shape = [&](const std::string& raw_cand) -> bool {
        if (spec.seat_name.empty()) return false;
        const std::string cand = normalize_login_home_dot_nexus_prefix(raw_cand);
        if (is_valid_server_harness_seat_shape(cand)) return true;
        return std::any_of(state_roots.begin(), state_roots.end(), [&](const std::string& state) {
            return is_seat_home_of(cand, state + "/harness") || is_account_home_of(cand, state + "/harness-accounts");
        });
    };
    auto has_nested_secret_entry_on_disk = [&](const std::string& dir) -> bool {
#if !defined(_WIN32)
        if (dir.empty() || dir == "/") return false;
        struct stat st{};
        for (const char* sub : {"/.ssh", "/.aws", "/.gnupg", "/.kube", "/.nexus/core", "/.config/nova-secrets", "/.config/nova-bus"}) {
            if (::lstat((dir + sub).c_str(), &st) == 0) return true;
        }
#else
        (void)dir;
#endif
        return false;
    };
    std::vector<std::string> own_harness_forms;
    std::vector<std::string> own_account_forms;
    std::vector<std::string> raw_own_roots_for_sbpl;
    if (!plan.unwalled) {
        if (!spec.own_harness_home.empty() && is_abs(spec.own_harness_home) &&
            bad_path_chars(host.os, spec.own_harness_home).empty()) {
            const std::string clean_oh_raw = trim_trailing_slashes(lexically_clean_posix(spec.own_harness_home));
            const std::string real_oh_raw = real_if_exists(clean_oh_raw);
            if (has_nested_secret_entry_on_disk(clean_oh_raw) ||
                (!real_oh_raw.empty() && has_nested_secret_entry_on_disk(real_oh_raw))) {
                plan.refusals.push_back({"account_home_contains_secrets",
                                         "own_harness_home contains .ssh, .nexus/core, or nova secrets/bus directory"});
            } else {
                const std::string clean_oh = (host.os == TargetOS::macos) ? fold_firmlink(clean_oh_raw) : clean_oh_raw;
                const std::string real_oh = real_oh_raw.empty()
                                                ? std::string{}
                                                : ((host.os == TargetOS::macos) ? fold_firmlink(real_oh_raw) : real_oh_raw);
                if (is_valid_harness_seat_shape(clean_oh) &&
                    (real_oh.empty() || is_valid_harness_seat_shape(real_oh))) {
                    push_unique(own_harness_forms, clean_oh);
                    if (!real_oh.empty()) push_unique(own_harness_forms, real_oh);
                    push_unique(raw_own_roots_for_sbpl, real_oh_raw.empty() ? clean_oh_raw : real_oh_raw);
                }
            }
        }
        if (!spec.own_account_home.empty()) {
            if (!is_abs(spec.own_account_home) || !bad_path_chars(host.os, spec.own_account_home).empty()) {
                plan.refusals.push_back({"bad_account_home", "own_account_home is not a valid absolute path"});
            } else {
                const std::string clean_oa_raw = trim_trailing_slashes(lexically_clean_posix(spec.own_account_home));
                const std::string real_oa_raw = real_if_exists(clean_oa_raw);
                const std::string clean_oa = (host.os == TargetOS::macos) ? fold_firmlink(clean_oa_raw) : clean_oa_raw;
                const std::string real_oa = real_oa_raw.empty()
                                                ? std::string{}
                                                : ((host.os == TargetOS::macos) ? fold_firmlink(real_oa_raw) : real_oa_raw);
                auto is_forbidden_in_lh = [&](const std::string& cand, const std::string& lh) -> bool {
                    if (!under_os_path(cand, lh)) return false;
                    for (const std::string& own : nexus_dirs(lh, spec.state_dir)) {
                        if (under_os_path(cand, own)) return !is_valid_harness_seat_shape(cand);
                    }
                    for (const char* sub : {"/Library", "/.ssh", "/.aws", "/.gnupg", "/.kube",
                                            "/.config/nova-secrets", "/.config/nova-bus",
                                            "/Documents", "/Desktop", "/Downloads", "/Movies",
                                            "/Music", "/Pictures", "/Photos"}) {
                        if (under_os_path(cand, lh + sub) || under_os_path(lh + sub, cand)) return true;
                    }
                    return false;
                };
                bool overlaps_lh = (clean_oa_raw == "/" || real_oa_raw == "/");
                bool forbidden_in_lh = false;
                for (const std::string& lh : login_home_forms) {
                    if (lh.empty()) continue;
                    if (under_os_path(lh, clean_oa) || (!real_oa.empty() && under_os_path(lh, real_oa))) {
                        overlaps_lh = true;
                        break;
                    }
                    if (is_forbidden_in_lh(clean_oa, lh) || (!real_oa.empty() && is_forbidden_in_lh(real_oa, lh))) {
                        forbidden_in_lh = true;
                        break;
                    }
                }
                if (overlaps_lh) {
                    plan.refusals.push_back({"bad_account_home",
                                             "own_account_home cannot equal or enclose login_home or /"});
                } else if (forbidden_in_lh) {
                    plan.refusals.push_back({"bad_account_home",
                                             "own_account_home targets a forbidden path inside login_home"});
                } else if (has_nested_secret_entry_on_disk(clean_oa_raw) ||
                           (!real_oa_raw.empty() && has_nested_secret_entry_on_disk(real_oa_raw))) {
                    plan.refusals.push_back({"account_home_contains_secrets",
                                             "own_account_home contains .ssh, .nexus/core, or nova secrets/bus directory"});
                } else {
                    push_unique(own_account_forms, clean_oa);
                    if (!real_oa.empty()) push_unique(own_account_forms, real_oa);
                    push_unique(raw_own_roots_for_sbpl, real_oa_raw.empty() ? clean_oa_raw : real_oa_raw);
                }
            }
        }
        // When login_home sits under an OS symlink prefix (e.g. macOS /var/folders/... -> /private/var/folders/...),
        // login_home_forms carries both spellings while canonicalized own_harness_home / own_account_home may carry
        // only the resolved spelling. Add the matching login_home_forms alias iff zero components below login_home
        // are symlinks and its resolved target equals the verified own form.
        auto expand_login_home_aliases = [&](std::vector<std::string>& forms) {
            const std::vector<std::string> base_forms = forms;
            for (const std::string& vf : base_forms) {
                for (const std::string& lh_base : login_home_forms) {
                    if (lh_base.empty() || !under_os_path(vf, lh_base) || eq_os_path(vf, lh_base)) continue;
                    if (vf.size() <= lh_base.size() || vf[lh_base.size()] != '/') continue;
                    const std::string rel_tail = vf.substr(lh_base.size());
                    for (const std::string& lh_alt : login_home_forms) {
                        if (lh_alt.empty() || eq_os_path(lh_alt, lh_base)) continue;
                        const std::string alias = lh_alt + rel_tail;
                        bool any_sub_symlink = false;
#if !defined(_WIN32)
                        std::size_t pos = lh_alt.size() + 1;
                        while (pos <= alias.size()) {
                            const std::size_t sl = alias.find('/', pos);
                            const std::string sub = (sl == std::string::npos) ? alias : alias.substr(0, sl);
                            struct stat st{};
                            if (::lstat(sub.c_str(), &st) == 0 && S_ISLNK(st.st_mode)) {
                                any_sub_symlink = true;
                                break;
                            }
                            if (sl == std::string::npos) break;
                            pos = sl + 1;
                        }
#endif
                        if (any_sub_symlink) continue;
                        const std::string real_alias_raw = real_if_exists(alias);
                        const std::string real_alias =
                            real_alias_raw.empty()
                                ? std::string{}
                                : ((host.os == TargetOS::macos) ? fold_firmlink(real_alias_raw) : real_alias_raw);
                        if (!real_alias.empty() && !eq_os_path(real_alias, vf)) continue;
                        push_unique(forms, alias);
                    }
                }
            }
        };
        expand_login_home_aliases(own_harness_forms);
        expand_login_home_aliases(own_account_forms);
    }
    auto is_nexus_server_carveout = [&](const std::string& path, bool allow_ro_carveouts) -> bool {
        if (path.empty() || implicit_nexus_server_denies.empty()) return false;
        const std::string cand = normalize_login_home_dot_nexus_prefix(path);
        for (const std::string& lh : login_home_forms) {
            if (lh.empty()) continue;
            if (allow_ro_carveouts) {
                const std::string srv = lh + "/.nexus/server";
                const auto strict_child_os = [&](const std::string& parent) -> bool {
                    return under_os_path(cand, parent) && !eq_os_path(cand, parent);
                };
                const auto under_rel_drivers_os = [&](const std::string& rel_root) -> bool {
                    if (!strict_child_os(rel_root) || cand.size() <= rel_root.size() + 1) return false;
                    const std::string rel = cand.substr(rel_root.size() + 1);
                    const std::size_t sl = rel.find('/');
                    if (sl == std::string::npos || sl == 0) return false;
                    return strict_child_os(rel_root + "/" + rel.substr(0, sl) + "/drivers");
                };
                if (strict_child_os(srv + "/builds") ||
                    under_os_path(cand, srv + "/harness-binaries") ||
                    strict_child_os(srv + "/current/drivers") ||
                    strict_child_os(srv + "/drivers") ||
                    push_guard_place(cand, lh + "/.nexus") ||
                    under_rel_drivers_os(srv + "/releases")) {
                    return true;
                }
            }
            if (!spec.seat_name.empty() &&
                under_os_path(cand, lh + "/.nexus/server/ais/" + spec.seat_name + "/memory")) {
                return true;
            }
        }
        for (const std::string& oh : own_harness_forms) {
            if (under_os_path(cand, oh)) return true;
        }
        for (const std::string& oa : own_account_forms) {
            if (is_valid_harness_seat_shape(oa) && under_os_path(cand, oa)) {
                return true;
            }
        }
        return false;
    };
    // As state_roots, with an older server's own directory inside ~/.nexus.
    std::vector<std::string> server_roots = state_roots;
    for (const std::string& lh : login_home_forms) {
        if (!lh.empty()) push_unique(server_roots, lh + "/.nexus/server");
    }
    auto is_builds_carveout = [&](const std::string& path) -> bool {
        if (path.empty()) return false;
        const std::string cand = normalize_login_home_dot_nexus_prefix(path);
        return std::any_of(server_roots.begin(), server_roots.end(),
                           [&](const std::string& root) { return under_os_path(cand, root + "/builds"); });
    };
    auto violates_account_or_harness_isolation = [&](const std::string& path) -> bool {
        if (path.empty()) return false;
        const std::string cand = normalize_login_home_dot_nexus_prefix(path);
        // Below `root` and not in `own` below it, which only a named seat has.
        auto anothers = [&](const std::string& root, const std::string& own) {
            return under_os_path(cand, root) && (spec.seat_name.empty() || !under_os_path(cand, root + own));
        };
        for (const std::string& root : state_roots) {
            for (const char* sub : {"/work", "/tmp", "/mcp"}) {
                if (anothers(root + sub, "/" + spec.seat_name)) return true;
            }
        }
        for (const std::string& root : server_roots) {
            if (under_os_path(cand, root + "/accounts")) return true;
            if (anothers(root + "/ais", "/" + spec.seat_name + "/memory")) return true;
            if (under_os_path(cand, root + "/harness") || under_os_path(cand, root + "/harness-accounts")) {
                const bool own = std::any_of(own_harness_forms.begin(), own_harness_forms.end(),
                                             [&](const std::string& oh) { return under_os_path(cand, oh); }) ||
                                 std::any_of(own_account_forms.begin(), own_account_forms.end(), [&](const std::string& oa) {
                                     return is_valid_harness_seat_shape(oa) && under_os_path(cand, oa);
                                 });
                if (!own) return true;
            }
        }
        return false;
    };

    // 5. Resolve & wallFloor check AI home, TMPDIR, and extra grants (unless unwalled admin).
    auto add_dir_checked = [&](const std::string& kind, const std::string& raw, std::vector<std::string>& dst,
                               bool must_exist, const std::vector<std::string>* outer_check,
                               bool enforce_floor = false) {
        if (raw.empty()) return;
        if (!is_abs(raw)) {
            plan.refusals.push_back({"bad_" + kind, kind + " must be absolute: " + raw});
            return;
        }
        if (must_exist && !exists_dir(raw)) {
            plan.refusals.push_back({"bad_" + kind, kind + " is not an existing directory: " + raw});
            return;
        }
        const std::string clean = trim_trailing_slashes(lexically_clean_posix(raw));
        const std::string real = real_if_exists(raw);
        for (const std::string& form : {clean, real}) {
            const std::string bp = bad_path_chars(host.os, form);
            if (!bp.empty()) {
                plan.refusals.push_back({"bad_" + kind, kind + " " + form + " " + bp});
                return;
            }
        }
        if (!plan.unwalled) {
            if (match_os_under(clean, "/proc") || match_os_under(real, "/proc")) {
                plan.refusals.push_back({"wall_floor_" + kind,
                                         kind + " grant " + real + " cannot cover /proc"});
                return;
            }
            if (violates_account_or_harness_isolation(clean) || violates_account_or_harness_isolation(real)) {
                plan.refusals.push_back({"grant_inside_deny",
                                         kind + " grant " + real + " is outside this seat's own account/harness home"});
                return;
            }
            // Re-run deny check AFTER real_if_exists symlink canonicalization AND APFS case/firmlink folding!
            for (const std::string& d : plan.deny_dirs) {
                const bool allow_builds = (kind != "write");
                if (is_implicit_nexus_server_deny(d) &&
                    is_nexus_server_carveout(clean, allow_builds) && is_nexus_server_carveout(real, allow_builds)) {
                    continue;
                }
                if (match_os_under(clean, d) || match_os_under(real, d)) {
                    plan.refusals.push_back({"grant_inside_deny",
                                             kind + " grant " + real + " resolves inside denied path " + d});
                    return;
                }
            }
            if (kind == "write") {
                for (const std::string& ch : core_homes) {
                    if (match_os_under(ch, clean) || match_os_under(ch, real)) {
                        plan.refusals.push_back({"wall_floor_write",
                                                 "write grant " + real + " overlaps supervisor core home " + ch});
                        return;
                    }
                }
                const std::string norm_clean = normalize_login_home_dot_nexus_prefix(clean);
                const std::string norm_real = normalize_login_home_dot_nexus_prefix(real);
                for (const std::string& nx : state_roots) {
                    for (const char* ro_sub : {"/builds", "/harness-binaries", "/current", "/drivers", "/releases"}) {
                        if (match_os_under(norm_clean, nx + ro_sub) || match_os_under(norm_real, nx + ro_sub) ||
                            push_guard_place(norm_clean, nx) || push_guard_place(norm_real, nx)) {
                            plan.refusals.push_back({"grant_inside_deny",
                                                     "write grant " + real + " targets read-only binary/build root"});
                            return;
                        }
                    }
                }
            }
            if (enforce_floor) {
                std::vector<std::string> post_dropped;
                const std::string ai_ref = spec.ai_home.empty() ? "/" : real_if_exists(spec.ai_home);
                (void)wall_floor({real}, ai_ref, spec.login_home, floor_protected, &post_dropped);
                if (!post_dropped.empty()) {
                    plan.refusals.push_back({"wall_floor_" + kind,
                                             "canonicalized " + kind + " directory rejected by wallFloor: " + real});
                    return;
                }
            }
        }
        if (outer_check != nullptr && !outer_check->empty()) {
            bool contained = false;
            for (const std::string& og : *outer_check) {
                const std::string rog = real_if_exists(og);
                if (under_path(real, rog) || (clean == real && under_path(clean, trim_trailing_slashes(og)))) {
                    contained = true;
                    break;
                }
            }
            if (!contained) {
                plan.refusals.push_back({"outside_outer_wall", kind + " " + real + " escapes parent AI outer wall"});
                return;
            }
        }
        push_unique(dst, real);
        if (clean != real) push_unique(plan.link_spellings, clean);
    };

    if (!plan.unwalled) {
        if (spec.ai_home.empty() || !exists_dir(spec.ai_home)) {
            plan.refusals.push_back({"bad_ai_home", "ai_home must be an existing absolute directory"});
        } else {
            const std::string r_ai = real_if_exists(spec.ai_home);
            const std::string r_login = spec.login_home.empty() ? std::string{} : real_if_exists(spec.login_home);
            if (r_ai == "/" || (!r_login.empty() && under_path(r_login, r_ai))) {
                plan.refusals.push_back({"bad_ai_home", "ai_home cannot be /, login_home, or above login_home"});
            } else {
                if (spec.ai_home_read_only) {
                    add_dir_checked("read", spec.ai_home, plan.read_dirs, true,
                                    spec.role == SeatRole::child ? &spec.outer_read_dirs : nullptr, true);
                } else {
                    add_dir_checked("write", spec.ai_home, plan.write_dirs, true,
                                    spec.role == SeatRole::child ? &spec.outer_write_dirs : nullptr, true);
                }
            }
        }
        if (!spec.tmp_dir.empty()) {
            add_dir_checked("write", spec.tmp_dir, plan.write_dirs, true,
                            spec.role == SeatRole::child ? &spec.outer_write_dirs : nullptr, true);
        }
        if (!spec.extra_write_dirs.empty()) {
            std::vector<std::string> dropped;
            const std::string ai_ref = spec.ai_home.empty() ? "/" : real_if_exists(spec.ai_home);
            auto kept = wall_floor(spec.extra_write_dirs, ai_ref, spec.login_home, floor_protected, &dropped);
            for (const std::string& d : dropped) {
                plan.refusals.push_back({"wall_floor_write", "extra write directory rejected by wallFloor: " + d});
            }
            for (const std::string& w : kept) {
                add_dir_checked("write", w, plan.write_dirs, true,
                                spec.role == SeatRole::child ? &spec.outer_write_dirs : nullptr, true);
            }
        }
        if (!spec.extra_read_dirs.empty()) {
            std::vector<std::string> dropped;
            const std::string ai_ref = spec.ai_home.empty() ? "/" : real_if_exists(spec.ai_home);
            auto kept = wall_floor(spec.extra_read_dirs, ai_ref, spec.login_home, floor_protected, &dropped);
            for (const std::string& d : dropped) {
                plan.refusals.push_back({"wall_floor_read", "extra read directory rejected by wallFloor: " + d});
            }
            for (const std::string& r : kept) {
                add_dir_checked("read", r, plan.read_dirs, true,
                                spec.role == SeatRole::child ? &spec.outer_read_dirs : nullptr, true);
            }
        }
        if (!spec.ssh_stand_in_dir.empty()) {
            add_dir_checked("read", spec.ssh_stand_in_dir, plan.read_dirs, true, nullptr);
        }
        if (!spec.mcp_config_dir.empty()) {
            add_dir_checked("read", spec.mcp_config_dir, plan.read_dirs, true, nullptr);
        }
        for (const std::string& raw_sock : spec.allow_unix_sockets) {
            if (raw_sock.empty()) continue;
            if (!is_abs(raw_sock)) {
                plan.refusals.push_back({"bad_allow_socket", "allow_unix_sockets path must be absolute: " + raw_sock});
                continue;
            }
            const std::string clean = trim_trailing_slashes(lexically_clean_posix(raw_sock));
            if (clean == "/") {
                plan.refusals.push_back({"bad_allow_socket", "allow_unix_sockets / is invalid"});
                continue;
            }
            const std::string bp = bad_path_chars(host.os, clean);
            if (!bp.empty()) {
                plan.refusals.push_back({"bad_path", "allow_unix_sockets " + bp});
                continue;
            }
            const std::string real = real_if_exists(clean);
            bool denied = false;
            for (const std::string& ds : plan.deny_sockets) {
                if (match_os_under(clean, ds) || (!real.empty() && match_os_under(real, ds))) {
                    denied = true;
                    break;
                }
            }
            if (denied) {
                plan.refusals.push_back(
                    {"allow_socket_inside_deny_sockets",
                     "allow_unix_sockets path falls under deny_sockets: " + clean});
                continue;
            }
            push_unique(plan.allow_unix_sockets, clean);
            if (!real.empty() && bad_path_chars(host.os, real).empty()) {
                push_unique(plan.allow_unix_sockets, real);
            }
        }
        for (const std::string& raw_hf : spec.helper_exec_files) {
            if (raw_hf.empty()) continue;
            if (!is_abs(raw_hf)) {
                plan.refusals.push_back({"bad_helper_exec", "helper_exec_files path must be absolute: " + raw_hf});
                continue;
            }
            const std::string clean = trim_trailing_slashes(lexically_clean_posix(raw_hf));
            const std::string bp = bad_path_chars(host.os, clean);
            if (!bp.empty()) {
                plan.refusals.push_back({"bad_path", "helper_exec_files " + bp});
                continue;
            }
            const std::string real = real_if_exists(clean);
            push_unique(plan.helper_exec_files, real.empty() ? clean : real);
        }
        if (!spec.extra_exec_files.empty()) {
            std::vector<std::string> dropped;
            const std::string ai_ref = spec.ai_home.empty() ? "/" : real_if_exists(spec.ai_home);
            auto kept = wall_floor(spec.extra_exec_files, ai_ref, spec.login_home, floor_protected, &dropped);
            for (const std::string& d : dropped) {
                plan.refusals.push_back({"wall_floor_exec_file", "extra exec file rejected by wallFloor: " + d});
            }
            const std::vector<std::string>* outer_ro =
                (spec.role == SeatRole::child && !spec.outer_read_dirs.empty()) ? &spec.outer_read_dirs : nullptr;
            for (const std::string& raw : kept) {
                if (raw.empty()) continue;
                if (!is_abs(raw)) {
                    plan.refusals.push_back({"bad_exec_file", "exec file must be absolute: " + raw});
                    continue;
                }
#if !defined(_WIN32)
                struct stat ef_st{};
                if (!cached_stat(raw.c_str(), ef_st) || !S_ISREG(ef_st.st_mode)) {
                    plan.refusals.push_back({"bad_exec_file", "exec file is not an existing regular file: " + raw});
                    continue;
                }
#endif
                const std::string clean = trim_trailing_slashes(lexically_clean_posix(raw));
                const std::string real = real_if_exists(raw);
                if (clean.empty() || clean == "/" || real.empty() || real == "/") {
                    plan.refusals.push_back({"bad_exec_file", "exec file cannot be root: " + raw});
                    continue;
                }
                bool bad_chars = false;
                for (const std::string& form : {clean, real}) {
                    const std::string bp = bad_path_chars(host.os, form);
                    if (!bp.empty()) {
                        plan.refusals.push_back({"bad_exec_file", "exec file " + form + " " + bp});
                        bad_chars = true;
                        break;
                    }
                }
                if (bad_chars) continue;
                if (match_os_under(clean, "/proc") || match_os_under(real, "/proc")) {
                    plan.refusals.push_back({"wall_floor_exec_file", "exec file grant " + real + " cannot cover /proc"});
                    continue;
                }
                if (violates_account_or_harness_isolation(clean) || violates_account_or_harness_isolation(real)) {
                    plan.refusals.push_back({"grant_inside_deny",
                                             "exec file grant " + real + " is outside this seat's own account/harness home"});
                    continue;
                }
                if (is_builds_carveout(clean) || is_builds_carveout(real)) {
                    plan.refusals.push_back({"grant_inside_deny",
                                             "exec file grant " + real + " cannot target static builds/ tree"});
                    continue;
                }
                bool hit_deny = false;
                for (const std::string& d : plan.deny_dirs) {
                    if (is_implicit_nexus_server_deny(d) &&
                        is_nexus_server_carveout(clean, true) && is_nexus_server_carveout(real, true)) {
                        continue;
                    }
                    if (match_os_under(clean, d) || match_os_under(real, d)) {
                        plan.refusals.push_back({"grant_inside_deny",
                                                 "exec file grant " + real + " resolves inside denied path " + d});
                        hit_deny = true;
                        break;
                    }
                }
                if (hit_deny) continue;
                std::vector<std::string> post_dropped;
                (void)wall_floor({real}, ai_ref, spec.login_home, floor_protected, &post_dropped);
                if (!post_dropped.empty()) {
                    plan.refusals.push_back({"wall_floor_exec_file",
                                             "canonicalized exec file rejected by wallFloor: " + real});
                    continue;
                }
                if (outer_ro != nullptr) {
                    bool contained = false;
                    for (const std::string& og : *outer_ro) {
                        const std::string rog = real_if_exists(og);
                        if (under_path(real, rog) || (clean == real && under_path(clean, trim_trailing_slashes(og)))) {
                            contained = true;
                            break;
                        }
                    }
                    if (!contained) {
                        plan.refusals.push_back({"outside_outer_wall",
                                                 "exec file " + real + " escapes parent AI outer wall"});
                        continue;
                    }
                }
                push_unique(plan.exec_files, real);
                if (clean != real) push_unique(plan.link_spellings, clean);
            }
        }
    }

    // 6. Build sanitized allow-listed environment.
    std::set<std::string> keep_env = {"PATH", "HOME", "TMPDIR", "LANG", "LC_ALL", "LC_CTYPE", "TERM", "USER", "LOGNAME"};
    for (const std::string& pe : spec.pass_env) {
        if (!env_name_ok(pe)) {
            plan.refusals.push_back({"bad_env", "invalid pass_env variable name: " + pe});
            continue;
        }
        if (plan.ssh_env_stripped && is_ssh_or_credential_env(pe)) {
            plan.refusals.push_back({"ssh_env_refused", "variable " + pe + " is forbidden inside a walled AI"});
            continue;
        }
        keep_env.insert(pe);
    }

    std::vector<std::string> built_env;
    std::set<std::string> seen_env;
    for (const std::string& kv : spec.caller_env) {
        const std::size_t eq = kv.find('=');
        if (eq == std::string::npos) continue;
        const std::string name = kv.substr(0, eq);
        const std::string val = kv.substr(eq + 1);
        if (plan.ssh_env_stripped && is_ssh_or_credential_env(name)) continue;
        if (keep_env.count(name) > 0 || (is_reserve_count_var(name) && pos_int_ok(val))) {
            if (seen_env.insert(name).second) built_env.push_back(kv);
        }
    }
    auto set_env_kv = [&](const std::string& name, const std::string& val) {
        const std::string prefix = name + "=";
        for (std::string& e : built_env) {
            if (e.rfind(prefix, 0) == 0) {
                e = prefix + val;
                return;
            }
        }
        built_env.push_back(prefix + val);
    };
    auto pin_tmp_vars = [&](const std::string& r_tmp) {
        set_env_kv("TMPDIR", r_tmp);
        if (!plan.unwalled) {
            for (const char* alias : {"TMP", "TEMP"}) {
                const std::string pfx = std::string(alias) + "=";
                for (std::string& e : built_env) {
                    if (e.rfind(pfx, 0) == 0) {
                        e = pfx + r_tmp;
                        break;
                    }
                }
            }
        }
    };
    if (!spec.ai_home.empty() && !plan.unwalled) set_env_kv("HOME", real_if_exists(spec.ai_home));
    if (!spec.tmp_dir.empty()) pin_tmp_vars(real_if_exists(spec.tmp_dir));
    if (!spec.ssh_stand_in_dir.empty() && plan.no_ssh) {
        std::string cur_path = "/usr/bin:/bin";
        for (const std::string& e : built_env) {
            if (e.rfind("PATH=", 0) == 0) {
                cur_path = e.substr(5);
                break;
            }
        }
        set_env_kv("PATH", real_if_exists(spec.ssh_stand_in_dir) + ":" + cur_path);
    }
    for (const std::string& kv : spec.explicit_env) {
        const std::size_t eq = kv.find('=');
        if (eq == std::string::npos) continue;
        const std::string name = kv.substr(0, eq);
        if (plan.ssh_env_stripped && is_ssh_or_credential_env(name)) {
            plan.refusals.push_back({"ssh_env_refused", "explicit env " + name + " forbidden inside wall"});
            continue;
        }
        set_env_kv(name, kv.substr(eq + 1));
    }
    if (!spec.tmp_dir.empty() && !plan.unwalled) pin_tmp_vars(real_if_exists(spec.tmp_dir));

    // Ensure every write dir is readable (reads don't carry duplicate copies if unwalled).
    for (const std::string& w : plan.write_dirs) push_unique(plan.read_dirs, w);

    // 7. Wire push_guard if configured.
    if (!spec.push_guard_dir.empty() || spec.require_push_guard) {
        std::string pg_notice;
        RefusalStatus pg = wire_push_guard(spec.push_guard_dir, built_env, plan.read_dirs, pg_notice,
                                           spec.require_push_guard);
        if (!pg.ok) plan.refusals.push_back({pg.code, pg.message});
        if (!pg_notice.empty()) plan.warnings.push_back(pg_notice);
    }

    plan.env = std::move(built_env);
    plan.argv = spec.argv;

    // 8. Check deny vs grant overlaps cleanly (grant-inside-deny and deny-inside-grant on both macOS and Linux).
    if (!plan.unwalled) {
        auto check_grant_list = [&](const std::vector<std::string>& grants, bool allow_builds) {
            for (const std::string& d : plan.deny_dirs) {
                for (const std::string& g : grants) {
                    if (is_implicit_nexus_server_deny(d) && is_nexus_server_carveout(g, allow_builds)) {
                        continue;
                    }
                    if (match_os_under(g, d)) {
                        plan.refusals.push_back(
                            {"grant_inside_deny", "granted path " + g + " lies inside denied dir " + d});
                        break;
                    }
                    if (!is_implicit_nexus_server_deny(d) && !is_inner_deny(d) && match_os_under(d, g)) {
                        plan.refusals.push_back(
                            {"deny_inside", "deny path " + d + " lies inside granted dir " + g +
                                                "; narrow the grant instead of nesting a deny"});
                        break;
                    }
                }
            }
        };
        check_grant_list(plan.read_dirs, true);
        check_grant_list(plan.write_dirs, false);
    }

    if (observer != nullptr) observer->on_step(WallStep::plan_wall, &plan);

    // 9. Pre-flight floor: command/argv root walk check + EnvArgvGuard secret scan.
    const std::string eff_cwd = spec.cwd.empty() ? (spec.ai_home.empty() ? real_if_exists(".") : spec.ai_home) : spec.cwd;
    plan.resolved_cwd = real_if_exists(eff_cwd);
    if (!plan.unwalled && spec.preflight_command) {
        std::vector<std::string> own_dirs;
        for (const auto* granted : {&plan.write_dirs, &plan.read_dirs}) {
            for (const std::string& g : *granted) {
                if (is_nexus_server_carveout(g, false)) own_dirs.push_back(g);
            }
        }
        if (!spec.shell_line_to_check.empty()) {
            RefusalStatus cs = check_command_line(spec.shell_line_to_check, plan.resolved_cwd, spec.ai_home,
                                                  spec.login_home, spec.tmp_dir, spec.core_root, own_dirs);
            if (!cs.ok) plan.refusals.push_back({cs.code, cs.message});
        }
        RefusalStatus as = check_exec_argv(spec.argv, plan.resolved_cwd, spec.ai_home, spec.login_home, spec.tmp_dir,
                                           spec.core_root, own_dirs);
        if (!as.ok) plan.refusals.push_back({as.code, as.message});
    }

    std::vector<SecretFinding> secret_hits;
    if (!EnvArgvGuard::check(spec.scan_argv_for_secrets ? plan.argv : std::vector<std::string>{}, plan.env, detector,
                             secret_hits)) {
        for (const SecretFinding& sf : secret_hits) {
            plan.refusals.push_back({"secret_in_env_or_argv",
                                     "refused to spawn with secret at " + sf.location + " (" + sf.reason + ")"});
        }
    }

    // 10. Resolve command & cwd reachability when argv is provided.
    if (!spec.argv.empty()) {
        std::string spelled, target;
        Refusal cmd_err;
        resolve_command_on_path(spec.argv[0], plan.resolved_cwd, plan.env, spelled, target, cmd_err);
        if (!cmd_err.code.empty()) {
            plan.refusals.push_back(cmd_err);
        } else {
            plan.resolved_command = spelled;
            const std::string bad_spelled = bad_path_chars(host.os, spelled);
            const std::string bad_target = bad_path_chars(host.os, target);
            if (!bad_spelled.empty()) {
                plan.refusals.push_back({"bad_path", "command path " + bad_spelled});
            } else if (!bad_target.empty()) {
                plan.refusals.push_back({"bad_path", "command target " + bad_target});
            } else if (spelled != target) {
                push_unique(plan.link_spellings, spelled);
            }
            if (!plan.unwalled) {
                std::vector<std::string> reach = (host.os == TargetOS::macos) ? darwin_system_roots()
                                                                              : linux_system_roots();
                reach.insert(reach.end(), host.darwin_opt_roots.begin(), host.darwin_opt_roots.end());
                reach.insert(reach.end(), plan.read_dirs.begin(), plan.read_dirs.end());
                reach.insert(reach.end(), plan.write_dirs.begin(), plan.write_dirs.end());
                const bool in_exec_files =
                    std::find(plan.exec_files.begin(), plan.exec_files.end(), target) != plan.exec_files.end();
                if (!under_any(target, reach) && !in_exec_files) {
                    plan.refusals.push_back({"bad_read", target + " is outside system roots and granted read/write dirs"});
                }
                if (!under_any(plan.resolved_cwd, reach)) {
                    plan.refusals.push_back({"outside_cwd", plan.resolved_cwd + " is outside granted wall"});
                }
            }
        }
    }

    if (observer != nullptr) observer->on_step(WallStep::preflight, &plan);

    // 11. Build OS-specific kernel plan even for pure cross-OS unit verification.
    // On both macOS Seatbelt and Linux Landlock, a driver's own_account_home / own_harness_home root
    // and its .config directory stay read-only while only verified non-symlink vendor subdirectories
    // receive write access (preventing folder swaps, .SSH case-fold creation, and self-DoS).
    const std::string r_ai_home_split = spec.ai_home.empty() ? std::string{} : real_if_exists(spec.ai_home);
    auto is_protected_driver_home = [&](const std::string& wd) -> bool {
        if (wd.empty() || eq_os_path(wd, r_ai_home_split)) return false;
        const std::string wd_cmp = (host.os == TargetOS::macos) ? fold_firmlink(wd) : wd;
        for (const std::string& oa : own_account_forms) {
            if (eq_os_path(wd_cmp, oa)) return true;
        }
        for (const std::string& oh : own_harness_forms) {
            if (eq_os_path(wd_cmp, oh)) return true;
        }
        return false;
    };
    auto collect_driver_home_writable_subdirs = [](const std::string& wd) -> std::vector<std::string> {
        auto is_real_non_symlink_dir = [](const std::string& dir_path) -> bool {
#if !defined(_WIN32)
            struct stat st{};
            return ::lstat(dir_path.c_str(), &st) == 0 && !S_ISLNK(st.st_mode) && S_ISDIR(st.st_mode);
#else
            return exists_dir(dir_path);
#endif
        };
        std::vector<std::string> out;
        for (const char* sub : {"/tmp", "/.cache", "/.local", "/room",
                                "/.claude", "/.codex", "/.gemini", "/.grok"}) {
            const std::string sp = wd + sub;
            if (is_real_non_symlink_dir(sp)) out.push_back(sp);
        }
        const std::string cfg_root = wd + "/.config";
        if (is_real_non_symlink_dir(cfg_root)) {
            for (const char* csub : {"/claude", "/codex", "/antigravity", "/gemini", "/grok", "/muse"}) {
                const std::string csp = cfg_root + csub;
                if (is_real_non_symlink_dir(csp)) out.push_back(csp);
            }
        }
        const std::string lib_root = wd + "/Library";
        if (is_real_non_symlink_dir(lib_root)) {
            for (const char* lsub : {"/Caches", "/Application Support", "/Preferences", "/Logs"}) {
                const std::string lsp = lib_root + lsub;
                if (is_real_non_symlink_dir(lsp)) out.push_back(lsp);
            }
        }
        return out;
    };

    if (!plan.unwalled && host.os == TargetOS::macos) {
        std::ostringstream sb;
        sb << "(version 1)\n(deny default (with no-report))\n"
           << "(allow process-fork)\n"
           << "(allow process-info* (target self))\n"
           << "(allow signal (target self) (target children))\n"
           << "(allow sysctl-read)\n"
           // macOS has no wall between the processes of one login here: the kernel never asks the sandbox about
           // KERN_PROCARGS and KERN_PROCARGS2, so a walled program reads the arguments and the environment of any other
           // process of its login (all but the environment of one signed `restrict`, such as Apple's own), whatever
           // this profile says, with no sysctl-read at all too (macOS 27.3 26C5035r, 2026-12-24). No rule is written
           // here for it: it would promise what is not so. The guard is that a secret stands in neither for longer
           // than it must: EnvArgvGuard, and secrets given by descriptor.
           // v1's mach-lookup set (tools/sandbox/darwin.sb.tmpl at v1.0.80): opendirectoryd.libinfo for getpwuid and
           // getaddrinfo, system.logger for os_log, trustd.agent for TLS trust. com.apple.SecurityServer (securityd,
           // the user's Keychain) is left out on purpose, as v1 has since #1823.
           << "(allow mach-lookup\n"
           << "  (global-name \"com.apple.system.opendirectoryd.libinfo\")\n"
           << "  (global-name \"com.apple.system.logger\")\n"
           << "  (global-name \"com.apple.trustd.agent\"))\n"
           << "(allow file-read* (literal \"/\") (literal \"/etc\") (literal \"/tmp\") (literal \"/var\"))\n"
           << "(allow file-read* (literal \"/var/db/xcode_select_link\") "
              "(literal \"/private/var/db/xcode_select_link\"))\n";
        auto sbpl_path_ok = [&](const std::string& path, const char* what) -> bool {
            const std::string bp = bad_path_chars(TargetOS::macos, path);
            if (!bp.empty()) {
                plan.refusals.push_back({"bad_path", std::string(what) + " " + bp});
                return false;
            }
            return true;
        };
        // A loader maps code from executable and library roots. The data roots also have a historical exec rule.
        const std::string_view system_data_roots[] = {
            "/Library/Preferences/com.apple.dt.Xcode.plist", "/private/etc", "/private/var/select", "/private/var/db/timezone", "/dev",
        };
        for (const std::string& sr : darwin_system_roots()) {
            if (sbpl_path_ok(sr, "darwin system root")) {
                sb << "(allow file-read* process-exec* (subpath \"" << sr << "\"))\n";
                if (std::find(std::begin(system_data_roots), std::end(system_data_roots), std::string_view(sr)) ==
                    std::end(system_data_roots)) {
                    sb << "(allow file-map-executable (subpath \"" << sr << "\"))\n";
                }
            }
        }
        // /dev is among the roots, and a terminal there is somebody's: the person's own windows, or one a sign-in's code is
        // typed into, which whoever reads it first would get. A program's own is given back below (WallPolicySpec::terminal).
        sb << "(deny file-read-data (regex #\"^/dev/(ttys|pty)[0-9a-z]+$\"))\n";
        sb << "(allow file-read-metadata (literal \"/System\") (literal \"/System/Volumes\") "
              "(literal \"/System/Volumes/Preboot\") (literal \"/Library\") (literal \"/opt\") "
              "(literal \"/private\") (literal \"/private/var\") (literal \"/private/var/db\") "
              "(literal \"/private/var/run\") (literal \"/private/var/run/com.apple.security.cryptexd\"))\n";
        for (const std::string& opt : host.darwin_opt_roots) {
            if (sbpl_path_ok(opt, "darwin opt root")) {
                sb << "(allow file-read* process-exec* (subpath \"" << opt << "\"))\n"
                   << "(allow file-map-executable (subpath \"" << opt << "\"))\n";
            }
        }
        const std::vector<std::string> link_lits = link_literals_for(plan.link_spellings);
        std::vector<std::string> all_granted = host.darwin_opt_roots;
        all_granted.insert(all_granted.end(), plan.read_dirs.begin(), plan.read_dirs.end());
        all_granted.insert(all_granted.end(), plan.exec_files.begin(), plan.exec_files.end());
        all_granted.insert(all_granted.end(), plan.write_dirs.begin(), plan.write_dirs.end());
        all_granted.insert(all_granted.end(), plan.allow_unix_sockets.begin(), plan.allow_unix_sockets.end());
        all_granted.insert(all_granted.end(), link_lits.begin(), link_lits.end());
        for (const std::string& anc : ancestors_sorted(all_granted)) {
            if (sbpl_path_ok(anc, "ancestor path")) {
                sb << "(allow file-read-metadata (literal \"" << anc << "\"))\n";
            }
        }
        for (std::size_t i = 0; i < plan.read_dirs.size(); ++i) {
            if (sbpl_path_ok(plan.read_dirs[i], "read dir")) {
                sb << "(allow file-read* (subpath (param \"READ" << i << "\")))\n"
                   << "(allow process-exec* (subpath (param \"READ" << i << "\")))\n"
                   << "(allow file-map-executable (subpath (param \"READ" << i << "\")))\n";
                plan.darwin.params.push_back("READ" + std::to_string(i) + "=" + plan.read_dirs[i]);
            }
        }
        for (std::size_t i = 0; i < plan.exec_files.size(); ++i) {
            if (sbpl_path_ok(plan.exec_files[i], "exec file")) {
                sb << "(allow file-read* process-exec* (literal (param \"EXECFILE" << i << "\")))\n"
                   << "(allow file-map-executable (literal (param \"EXECFILE" << i << "\")))\n";
                plan.darwin.params.push_back("EXECFILE" + std::to_string(i) + "=" + plan.exec_files[i]);
            }
        }
        for (const std::string& lk : link_lits) {
            if (sbpl_path_ok(lk, "link spelling")) {
                sb << "(allow file-read* (literal \"" << lk << "\"))\n";
            }
        }
        struct DarwinHomeSub {
            std::size_t idx = 0;
            std::size_t parent_write_idx = 0;
            std::string path;
        };
        std::vector<DarwinHomeSub> darwin_home_subs;
        for (std::size_t i = 0; i < plan.write_dirs.size(); ++i) {
            if (!sbpl_path_ok(plan.write_dirs[i], "write dir")) continue;
            plan.darwin.params.push_back("WRITE" + std::to_string(i) + "=" + plan.write_dirs[i]);
            if (is_protected_driver_home(plan.write_dirs[i])) {
                sb << "(allow file-read* (subpath (param \"WRITE" << i << "\")))\n"
                   << "(allow process-exec* (subpath (param \"WRITE" << i << "\")))\n"
                   << "(allow file-map-executable (subpath (param \"WRITE" << i << "\")))\n";
                for (const std::string& sub : collect_driver_home_writable_subdirs(plan.write_dirs[i])) {
                    if (!sbpl_path_ok(sub, "driver home write subdir")) continue;
                    const std::size_t k = darwin_home_subs.size();
                    darwin_home_subs.push_back({k, i, sub});
                    plan.darwin.params.push_back("HOMESUB" + std::to_string(k) + "=" + sub);
                    sb << "(allow file-read* file-write* (subpath (param \"HOMESUB" << k << "\")))\n"
                       << "(allow process-exec* (subpath (param \"HOMESUB" << k << "\")))\n"
                       << "(allow file-map-executable (subpath (param \"HOMESUB" << k << "\")))\n";
                    if (!plan.no_unix_in_writes) {
                        sb << "(allow network-outbound (subpath (param \"HOMESUB" << k << "\")))\n";
                    }
                }
            } else {
                sb << "(allow file-read* file-write* (subpath (param \"WRITE" << i << "\")))\n"
                   << "(allow process-exec* (subpath (param \"WRITE" << i << "\")))\n"
                   << "(allow file-map-executable (subpath (param \"WRITE" << i << "\")))\n";
                if (!plan.no_unix_in_writes) {
                    sb << "(allow network-outbound (subpath (param \"WRITE" << i << "\")))\n";
                }
            }
        }
        sb << "(allow file-write* (literal \"/dev/null\") (literal \"/dev/tty\"))\n";
        sb << "(allow file-ioctl (literal \"/dev/null\"))\n";
        if (!plan.net_deny) {
            sb << "(allow network-outbound (remote ip) (literal \"/private/var/run/mDNSResponder\"))\n";
        }
        for (std::uint16_t port : plan.net_ports) {
            sb << "(allow network-outbound (remote ip \"localhost:" << port << "\"))\n";
        }
        if (!plan.net_egress_ports.empty()) {
            // Any-host TCP on the egress ports, and the system resolver to name the host (v1's driver profile).
            sb << "(allow network-outbound (literal \"/private/var/run/mDNSResponder\"))\n"
               << "(allow mach-lookup (global-name \"com.apple.dnssd.service\") "
                  "(global-name \"com.apple.SystemConfiguration.configd\"))\n"
               << "(allow file-read* (literal \"/private/etc/hosts\") (literal \"/private/etc/resolv.conf\") "
                  "(literal \"/private/var/run/resolv.conf\"))\n";
            for (std::uint16_t port : plan.net_egress_ports) {
                sb << "(allow network-outbound (remote tcp \"*:" << port << "\"))\n";
            }
        }
        if (!spec.terminal.empty()) {
            const std::string digits = spec.terminal.rfind("/dev/ttys", 0) == 0 ? spec.terminal.substr(9) : std::string();
            if (digits.empty() || digits.find_first_not_of("0123456789") != std::string::npos) {
                plan.refusals.push_back({"bad_terminal", "terminal is not a /dev/ttysN path"});
            } else {
                sb << "(allow file-ioctl file-read* file-write-data (literal \"/dev/tty\") (literal \"" << spec.terminal
                   << "\"))\n";
            }
        }
        for (std::uint16_t port : plan.net_listen_ports) {
            const std::string at = "\"localhost:" + (port == 0 ? std::string("*") : std::to_string(port)) + "\"";
            sb << "(allow network-bind network-inbound (local tcp " << at << "))\n";
            if (port == 0) sb << "(allow network-outbound (remote tcp " << at << "))\n";
        }
        // Seatbelt is last-match-wins:
        // 1) Emit implicit ~/.nexus/server denies first.
        for (std::size_t i = 0; i < plan.deny_dirs.size(); ++i) {
            if (!is_implicit_nexus_server_deny(plan.deny_dirs[i])) continue;
            if (sbpl_path_ok(plan.deny_dirs[i], "deny dir")) {
                sb << "(deny file-read* file-write* process-exec* network-outbound (subpath (param \"DENY" << i << "\")))\n"
                   << "(deny file-map-executable (subpath (param \"DENY" << i << "\")))\n";
                plan.darwin.params.push_back("DENY" + std::to_string(i) + "=" + plan.deny_dirs[i]);
            }
        }
        // 2) Re-allow verified ~/.nexus/server carve-outs (including metadata on ancestor literals and
        //    process-exec* on carved-out binary/home subtrees) before non-implicit denies.
        auto under_non_implicit_deny = [&](const std::string& path) -> bool {
            for (const std::string& d : plan.deny_dirs) {
                if (is_implicit_nexus_server_deny(d)) continue;
                if (match_os_under(path, d)) return true;
            }
            return false;
        };
        auto is_allowed_server_link_literal = [&](const std::string& lk) -> bool {
            if (is_nexus_server_carveout(lk, true)) return true;
            const std::string cand = normalize_login_home_dot_nexus_prefix(lk);
            for (const std::string& lh : login_home_forms) {
                if (!lh.empty() && eq_os_path(cand, lh + "/.nexus/server/current")) return true;
            }
            return false;
        };
        std::vector<std::string> carved_for_ancestors;
        for (std::size_t i = 0; i < plan.read_dirs.size(); ++i) {
            if (is_nexus_server_carveout(plan.read_dirs[i], true) && !under_non_implicit_deny(plan.read_dirs[i])) {
                carved_for_ancestors.push_back(plan.read_dirs[i]);
            }
        }
        for (std::size_t i = 0; i < plan.exec_files.size(); ++i) {
            if (is_nexus_server_carveout(plan.exec_files[i], true) && !is_builds_carveout(plan.exec_files[i]) &&
                !under_non_implicit_deny(plan.exec_files[i])) {
                carved_for_ancestors.push_back(plan.exec_files[i]);
            }
        }
        for (std::size_t i = 0; i < plan.write_dirs.size(); ++i) {
            if (is_nexus_server_carveout(plan.write_dirs[i], false) && !under_non_implicit_deny(plan.write_dirs[i])) {
                carved_for_ancestors.push_back(plan.write_dirs[i]);
            }
        }
        for (const std::string& lk : link_lits) {
            if (is_allowed_server_link_literal(lk) && !under_non_implicit_deny(lk)) {
                carved_for_ancestors.push_back(lk);
            }
        }
        for (const std::string& anc : ancestors_sorted(carved_for_ancestors)) {
            if (!under_non_implicit_deny(anc) && sbpl_path_ok(anc, "carveout ancestor path")) {
                sb << "(allow file-read-metadata (literal \"" << anc << "\"))\n";
            }
        }
        for (const std::string& lk : link_lits) {
            if (is_allowed_server_link_literal(lk) && !under_non_implicit_deny(lk) &&
                sbpl_path_ok(lk, "carveout link spelling")) {
                sb << "(allow file-read* (literal \"" << lk << "\"))\n";
            }
        }
        for (std::size_t i = 0; i < plan.read_dirs.size(); ++i) {
            if (is_nexus_server_carveout(plan.read_dirs[i], true) && !under_non_implicit_deny(plan.read_dirs[i])) {
                sb << "(allow file-read* (subpath (param \"READ" << i << "\")))\n"
                   << "(allow process-exec* (subpath (param \"READ" << i << "\")))\n"
                   << "(allow file-map-executable (subpath (param \"READ" << i << "\")))\n";
            }
        }
        for (std::size_t i = 0; i < plan.exec_files.size(); ++i) {
            if (is_nexus_server_carveout(plan.exec_files[i], true) && !is_builds_carveout(plan.exec_files[i]) &&
                !under_non_implicit_deny(plan.exec_files[i])) {
                sb << "(allow file-read* process-exec* (literal (param \"EXECFILE" << i << "\")))\n"
                   << "(allow file-map-executable (literal (param \"EXECFILE" << i << "\")))\n";
            }
        }
        for (std::size_t i = 0; i < plan.write_dirs.size(); ++i) {
            if (is_nexus_server_carveout(plan.write_dirs[i], false) && !under_non_implicit_deny(plan.write_dirs[i])) {
                if (is_protected_driver_home(plan.write_dirs[i])) {
                    sb << "(allow file-read* (subpath (param \"WRITE" << i << "\")))\n"
                       << "(allow process-exec* (subpath (param \"WRITE" << i << "\")))\n"
                       << "(allow file-map-executable (subpath (param \"WRITE" << i << "\")))\n";
                    for (const DarwinHomeSub& hs : darwin_home_subs) {
                        if (hs.parent_write_idx != i || under_non_implicit_deny(hs.path)) continue;
                        sb << "(allow file-read* file-write* (subpath (param \"HOMESUB" << hs.idx << "\")))\n"
                           << "(allow process-exec* (subpath (param \"HOMESUB" << hs.idx << "\")))\n"
                           << "(allow file-map-executable (subpath (param \"HOMESUB" << hs.idx << "\")))\n";
                        if (!plan.no_unix_in_writes) {
                            sb << "(allow network-outbound (subpath (param \"HOMESUB" << hs.idx << "\")))\n";
                        }
                    }
                } else {
                    sb << "(allow file-read* file-write* (subpath (param \"WRITE" << i << "\")))\n"
                       << "(allow process-exec* (subpath (param \"WRITE" << i << "\")))\n"
                       << "(allow file-map-executable (subpath (param \"WRITE" << i << "\")))\n";
                    if (!plan.no_unix_in_writes) {
                        sb << "(allow network-outbound (subpath (param \"WRITE" << i << "\")))\n";
                    }
                }
            }
        }
        // 3) Deny unlink/rename on every write grant root and every driver home writable subdir root.
        for (std::size_t i = 0; i < plan.write_dirs.size(); ++i) {
            if (sbpl_path_ok(plan.write_dirs[i], "write dir")) {
                sb << "(deny file-write-unlink (literal (param \"WRITE" << i << "\")))\n";
                const std::string folded = fold_firmlink(plan.write_dirs[i]);
                if (folded != plan.write_dirs[i] && sbpl_path_ok(folded, "write dir")) {
                    sb << "(deny file-write-unlink (literal \"" << folded << "\"))\n";
                }
            }
        }
        for (const DarwinHomeSub& hs : darwin_home_subs) {
            sb << "(deny file-write-unlink (literal (param \"HOMESUB" << hs.idx << "\")))\n";
            const std::string folded = fold_firmlink(hs.path);
            if (folded != hs.path && sbpl_path_ok(folded, "driver home write subdir")) {
                sb << "(deny file-write-unlink (literal \"" << folded << "\"))\n";
            }
        }
        // 4) Emit all non-implicit denies and defense-in-depth account-home secret subpaths LAST.
        for (std::size_t i = 0; i < plan.deny_dirs.size(); ++i) {
            if (is_implicit_nexus_server_deny(plan.deny_dirs[i])) continue;
            if (sbpl_path_ok(plan.deny_dirs[i], "deny dir")) {
                sb << "(deny file-read* file-write* process-exec* network-outbound (subpath (param \"DENY" << i << "\")))\n"
                   << "(deny file-map-executable (subpath (param \"DENY" << i << "\")))\n";
                plan.darwin.params.push_back("DENY" + std::to_string(i) + "=" + plan.deny_dirs[i]);
            }
        }
        if (!plan.allow_unix_sockets.empty()) {
            sb << "(allow process-exec file-read* (literal \"/usr/bin/nc\"))\n";
            for (std::size_t i = 0; i < plan.allow_unix_sockets.size(); ++i) {
                if (sbpl_path_ok(plan.allow_unix_sockets[i], "allow unix socket")) {
                    sb << "(allow file-read-metadata network-outbound (literal (param \"SOCK" << i << "\")))\n";
                    plan.darwin.params.push_back("SOCK" + std::to_string(i) + "=" + plan.allow_unix_sockets[i]);
                }
            }
        }
        std::size_t acct_deny_idx = 0;
        for (const std::string& ar : raw_own_roots_for_sbpl) {
            for (const char* sub : {"/.ssh", "/.aws", "/.gnupg", "/.kube", "/.nexus/core", "/.config/nova-secrets", "/.config/nova-bus"}) {
                const std::string dpath = ar + sub;
                if (sbpl_path_ok(dpath, "account secret deny")) {
                    sb << "(deny file-read* file-write* process-exec* network-outbound "
                       << "(subpath (param \"ACCTDENY" << acct_deny_idx << "\")))\n"
                       << "(deny file-map-executable (subpath (param \"ACCTDENY" << acct_deny_idx << "\")))\n";
                    plan.darwin.params.push_back("ACCTDENY" + std::to_string(acct_deny_idx) + "=" + dpath);
                    ++acct_deny_idx;
                }
            }
        }
        // deny_write is path-based, as in v1 (profile.go): renaming an ancestor that lies inside the write grant
        // moves the protected tree out from under the rule (docs/policy.md, "deny_write on macOS").
        for (std::size_t i = 0; i < plan.deny_write.size(); ++i) {
            if (sbpl_path_ok(plan.deny_write[i], "deny write")) {
                sb << "(deny file-write* (subpath (param \"NOWRITE" << i << "\")))\n";
                plan.darwin.params.push_back("NOWRITE" + std::to_string(i) + "=" + plan.deny_write[i]);
            }
        }
        std::vector<std::string> pinned;
        for (const std::string& p : spec.keep_in_place) {
            const std::string clean = trim_trailing_slashes(lexically_clean_posix(p));
            push_unique(pinned, clean);
            if (const std::string real = real_if_exists(clean); !real.empty()) push_unique(pinned, real);
        }
        for (const std::string& d : inner_denies) {
            for (const std::string& g : plan.write_dirs) {
                for (std::string up = d.substr(0, d.rfind('/')); up.size() > g.size() && match_os_under(up, g);
                     up = up.substr(0, up.rfind('/')))
                    push_unique(pinned, up);
            }
        }
        for (std::size_t i = 0; i < pinned.size(); ++i) {
            if (!is_abs(pinned[i]) || !bad_path_chars(host.os, pinned[i]).empty()) {
                plan.refusals.push_back({"bad_keep_in_place", "path cannot be kept in place: " + pinned[i]});
            } else if (sbpl_path_ok(pinned[i], "keep in place")) {
                sb << "(deny file-write-unlink (literal (param \"PIN" << i << "\")))\n";
                plan.darwin.params.push_back("PIN" + std::to_string(i) + "=" + pinned[i]);
            }
        }
        for (std::size_t i = 0; i < plan.deny_sockets.size(); ++i) {
            if (sbpl_path_ok(plan.deny_sockets[i], "deny socket")) {
                sb << "(deny network-outbound (subpath (param \"NOSOCK" << i << "\")))\n";
                plan.darwin.params.push_back("NOSOCK" + std::to_string(i) + "=" + plan.deny_sockets[i]);
            }
        }
        if (plan.no_ssh) {
            sb << "(deny network-outbound (remote ip \"*:22\"))\n"
               << "(deny file-read-data process-exec* file-map-executable "
                  "(literal \"/usr/bin/ssh\") (literal \"/usr/bin/scp\") (literal \"/usr/bin/sftp\") "
                  "(literal \"/usr/bin/slogin\") (literal \"/usr/bin/ssh-add\") (literal \"/usr/bin/ssh-agent\") "
                  "(literal \"/usr/bin/ssh-keygen\") (literal \"/usr/bin/ssh-keyscan\"))\n"
               << "(deny file-read-data (regex #\"/ID_[^/.]*$\"))\n"
               << "(deny file-map-executable (regex #\"/ID_[^/.]*$\"))\n";
        }
        if (spec.allow_gpu) {
            sb << "(allow iokit-open (iokit-user-client-class \"AGXDeviceUserClient\" \"IOSurfaceRootUserClient\"))\n"
               << "(allow mach-lookup (xpc-service-name \"com.apple.MTLCompilerService\" "
                  "\"com.apple.coremedia.videoencoder\" \"com.apple.coremedia.videodecoder\"))\n";
        }
        if (plan.ok()) {
            plan.darwin.profile_text = sb.str();
        } else {
            plan.darwin.profile_text.clear();
            plan.darwin.params.clear();
        }
    } else if (!plan.unwalled && host.os == TargetOS::linux_os) {
        if (!host.landlock_available || host.landlock_abi < 1) {
            plan.refusals.push_back({"no_sandbox", "kernel has no Landlock LSM; cannot enforce wall"});
        } else if (host.landlock_abi < 6) {
            // As v1 (tools/sandbox/rules.go planLinux, abi_too_old): below it nothing keeps a seat's signals inside.
            plan.refusals.push_back({"abi_too_old",
                                     "the wall needs Landlock ABI 6 (kernel 6.12) to keep a command's signals inside it; "
                                     "this kernel reports ABI " + std::to_string(host.landlock_abi)});
        }
        if (!spec.keep_in_place.empty()) {
            plan.refusals.push_back({"keep_in_place_unsupported",
                                     "keep_in_place is not enforced by the Linux wall; refusing to start without it"});
        }
        if (!plan.deny_write.empty()) {
            // Landlock only adds access, so a read-only hole in a write grant would need the grant split by
            // directory entry, and that puts names the AI chose into the plan (PR #1270, third read). Until a safe
            // form exists, the Linux wall refuses deny_write rather than start without it.
            plan.refusals.push_back({"deny_write_unsupported",
                                     "deny_write is not enforced by the Linux wall yet; refusing to start without it"});
        }
        if (!host.seccomp_available) {
            plan.refusals.push_back({"no_seccomp", "kernel has no seccomp filter mode; cannot close unix/ptrace escapes"});
        }
        const int abi = std::min(host.landlock_abi, 8);
        if (plan.no_ssh && !plan.net_deny && abi < 4) {
            plan.refusals.push_back({"ssh_unenforceable",
                                     "no_ssh without net_deny needs Landlock ABI >= 4 (kernel 6.7) to close port 22"});
        }
        if (plan.net_deny && (!plan.net_ports.empty() || !plan.net_egress_ports.empty()) && abi < 4) {
            plan.refusals.push_back({"net_unenforceable", "net_allow and net_egress_tcp ports require Landlock ABI >= 4"});
        }
        plan.linux_plan.abi = abi;
        plan.linux_plan.handled_fs = handled_fs_for_abi(abi);
        if (abi >= 4 && plan.net_deny) {
            plan.linux_plan.handled_net = kNetBindTCP | kNetConnectTCP;
            plan.linux_plan.connect_ports = plan.net_ports;
            for (std::uint16_t ep : plan.net_egress_ports) {
                if (std::find(plan.linux_plan.connect_ports.begin(), plan.linux_plan.connect_ports.end(), ep) ==
                    plan.linux_plan.connect_ports.end()) {
                    plan.linux_plan.connect_ports.push_back(ep);
                }
            }
            plan.linux_plan.bind_ports = plan.net_listen_ports;
            if (std::find(plan.net_listen_ports.begin(), plan.net_listen_ports.end(), 0) != plan.net_listen_ports.end()) {
                if (host.ephemeral_low == 0 || host.ephemeral_high < host.ephemeral_low) {
                    plan.refusals.push_back({"net_unenforceable",
                                             "net_listen_tcp 0 needs the system's ephemeral port range "
                                             "(/proc/sys/net/ipv4/ip_local_port_range), which could not be read"});
                }
                std::vector<std::uint16_t>& to = plan.linux_plan.connect_ports;
                const std::vector<std::uint16_t> named = to;
                for (int p = host.ephemeral_low; p != 0 && p <= host.ephemeral_high; ++p) {
                    const auto port = static_cast<std::uint16_t>(p);
                    if (std::find(named.begin(), named.end(), port) == named.end()) to.push_back(port);
                }
            }
        } else if (abi >= 4 && plan.no_ssh) {
            plan.linux_plan.handled_net = kNetConnectTCP;
            plan.linux_plan.connect_ports.reserve(65534);
            for (int p = 1; p <= 65535; ++p) {
                if (p != 22) plan.linux_plan.connect_ports.push_back(static_cast<std::uint16_t>(p));
            }
        }
        if (abi >= 6) {
            plan.linux_plan.scoped = kScopeAbstractUnix | kScopeSignal;
        }
        const std::uint64_t read_mask = kFsExecute | kFsReadFile | kFsReadDir;
        const std::uint64_t file_mask = (kFsExecute | kFsReadFile | kFsWriteFile | kFsTruncate | kFsIoctlDev) &
                                        plan.linux_plan.handled_fs;
        for (const std::string& lr : linux_system_roots()) {
            plan.linux_plan.rules.push_back({lr, read_mask, false});
        }
        plan.linux_plan.rules.push_back({"/proc/self", read_mask, true});
        for (const std::string& pf : linux_proc_ro_files()) {
            plan.linux_plan.rules.push_back({pf, kFsReadFile, false});
        }
        if (!host.resolver_dir.empty()) {
            plan.linux_plan.rules.push_back({host.resolver_dir, read_mask, false});
        }
        for (const char* rf : {"/dev/zero", "/dev/full", "/dev/random", "/dev/urandom"}) {
            plan.linux_plan.rules.push_back({rf, kFsReadFile, false});
        }
        for (const char* wf : {"/dev/null", "/dev/tty"}) {
            plan.linux_plan.rules.push_back({wf, file_mask, false});
        }
        plan.linux_plan.rules.push_back({"/dev/shm", plan.linux_plan.handled_fs & ~kFsReadDir, false});
        for (const std::string& rd : plan.read_dirs) {
            if (std::find(plan.write_dirs.begin(), plan.write_dirs.end(), rd) == plan.write_dirs.end()) {
                plan.linux_plan.rules.push_back({rd, read_mask, true});
            }
        }
        for (const std::string& ef : plan.exec_files) {
            if (!under_any(ef, plan.read_dirs) && !under_any(ef, plan.write_dirs)) {
                plan.linux_plan.rules.push_back({ef, kFsExecute | kFsReadFile, true});
            }
        }
        for (const std::string& wd : plan.write_dirs) {
            if (is_protected_driver_home(wd)) {
                plan.linux_plan.rules.push_back({wd, read_mask, true});
                for (const std::string& sp : collect_driver_home_writable_subdirs(wd)) {
                    plan.linux_plan.rules.push_back({sp, plan.linux_plan.handled_fs, true});
                }
            } else {
                plan.linux_plan.rules.push_back({wd, plan.linux_plan.handled_fs, true});
            }
        }
        for (const std::string& hf : plan.helper_exec_files) {
            plan.linux_plan.rules.push_back({hf, kFsExecute | kFsReadFile, true});
        }
        plan.linux_plan.keep_fds = std::move(preserve_fds);
        build_seccomp(host.arch, plan.net_deny, !plan.net_ports.empty() || !plan.net_egress_ports.empty(),
                      !plan.net_egress_ports.empty(), !plan.net_listen_ports.empty(), plan.no_ssh, plan.linux_plan);
    }

    // 12. Format WALL audit summary line.
    if (plan.unwalled) {
        plan.wall_line = "WALL unwalled=admin net=open";
    } else {
        std::string line = "WALL";
        if (!plan.read_dirs.empty()) {
            line += " read=";
            for (std::size_t i = 0; i < plan.read_dirs.size(); ++i) line += (i ? "," : "") + plan.read_dirs[i];
        }
        if (!plan.write_dirs.empty()) {
            line += " write=";
            for (std::size_t i = 0; i < plan.write_dirs.size(); ++i) line += (i ? "," : "") + plan.write_dirs[i];
        }
        if (!plan.deny_write.empty()) {
            line += " nowrite=";
            for (std::size_t i = 0; i < plan.deny_write.size(); ++i) line += (i ? "," : "") + plan.deny_write[i];
        }
        line += plan.net_deny ? " net=denied" : " net=open";
        if (!plan.net_egress_ports.empty()) {
            line += " egress=tcp:";
            for (std::size_t i = 0; i < plan.net_egress_ports.size(); ++i) {
                line += (i ? "," : "") + std::to_string(plan.net_egress_ports[i]);
            }
        }
        if (!plan.net_listen_ports.empty()) {
            line += " listen=tcp:";
            for (std::size_t i = 0; i < plan.net_listen_ports.size(); ++i) {
                line += (i ? "," : "") +
                        (plan.net_listen_ports[i] == 0 ? std::string("ephemeral") : std::to_string(plan.net_listen_ports[i]));
            }
        }
        if (plan.no_ssh) line += " ssh=denied";
        plan.wall_line = std::move(line);
    }
    return plan;
}

}  // namespace nexus::app::wall
