// nexus application, layer A7: access domains, PQ-crypto verification, owner key isolation, GitHub floor, auth, redactor.
#include "app/broker/policy.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstring>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <filesystem>
#else
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdlib.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace nexus::app::broker {
namespace {

std::string to_lower(std::string_view s) {
    std::string out(s);
    for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

void wipe_str(std::string& s) {
    if (!s.empty()) {
        volatile char* p = &s[0];
        for (std::size_t i = 0; i < s.size(); ++i) p[i] = '\0';
        s.clear();
    }
}

bool valid_ai_token(std::string_view s) {
    if (s.empty() || s.size() > 64 || !std::isalnum(static_cast<unsigned char>(s.front()))) return false;
    for (const unsigned char c : s) {
        if (!std::isalnum(c) && c != '_' && c != '-' && c != '.') return false;
    }
    return true;
}

std::string upper_secret_ai(std::string_view ai) {
    std::string out;
    out.reserve(ai.size());
    for (const unsigned char c : ai) out.push_back(std::isalnum(c) ? static_cast<char>(std::toupper(c)) : '_');
    return out;
}

bool is_allowed_pq_kex(std::string_view kex) {
    static constexpr std::array<const char*, 7> kAllowed = {
        "x25519mlkem768", "mlkem768x25519", "mlkem768", "mlkem1024",
        "secp256r1mlkem768", "secp384r1mlkem1024", "sntrup761x25519",
    };
    const std::string low = to_lower(kex);
    for (const char* item : kAllowed) if (low == item) return true;
    return false;
}

bool is_allowed_256_aead(std::string_view cipher) {
    static constexpr std::array<const char*, 4> kAllowed = {
        "tls_aes_256_gcm_sha384", "tls_chacha20_poly1305_sha256", "aes_256_gcm", "chacha20_poly1305",
    };
    const std::string low = to_lower(cipher);
    for (const char* item : kAllowed) if (low == item) return true;
    return false;
}

bool has_option(const std::vector<std::string>& argv, std::string_view needle) {
    for (const auto& arg : argv) if (arg == needle) return true;
    return false;
}

std::string strip_token_prefix(std::string_view text, std::string_view prefix) {
    std::string out;
    out.reserve(text.size());
    std::size_t pos = 0;
    while (pos < text.size()) {
        const std::size_t at = text.find(prefix, pos);
        if (at == std::string_view::npos) { out.append(text.substr(pos)); break; }
        out.append(text.substr(pos, at - pos));
        out.append(prefix);
        std::size_t end = at + prefix.size();
        bool saw_tok = false;
        while (end < text.size()) {
            const unsigned char c = static_cast<unsigned char>(text[end]);
            if (std::isalnum(c) || c == '_' || c == '-' || c == '.' || c == '+' || c == '/' || c == '=') {
                saw_tok = true;
                ++end;
            } else {
                break;
            }
        }
        if (saw_tok) out.append("<REDACTED>");
        pos = end;
    }
    return out;
}

void strip_control_and_bidi(std::string& text) {
    std::string clean;
    clean.reserve(text.size());
    std::size_t i = 0;
    while (i < text.size()) {
        const unsigned char b = static_cast<unsigned char>(text[i]);
        if (b < 0x20u) {
            clean.push_back((b == '\n' || b == '\t') ? static_cast<char>(b) : ' ');
            ++i;
            continue;
        }
        if (b == 0x7Fu) { ++i; continue; }
        if (b == 0xC2u && i + 1 < text.size()) {
            const unsigned char b1 = static_cast<unsigned char>(text[i + 1]);
            if (b1 >= 0x80u && b1 <= 0x9Fu) { i += 2; continue; }
        }
        if (b == 0xE2u && i + 2 < text.size()) {
            const unsigned char b1 = static_cast<unsigned char>(text[i + 1]);
            const unsigned char b2 = static_cast<unsigned char>(text[i + 2]);
            if ((b1 == 0x80u && ((b2 == 0x8Eu || b2 == 0x8Fu) || (b2 >= 0xA8u && b2 <= 0xAEu))) ||
                (b1 == 0x81u && (b2 >= 0xA6u && b2 <= 0xA9u))) {
                i += 3;
                continue;
            }
        }
        clean.push_back(static_cast<char>(b));
        ++i;
    }
    text.swap(clean);
}

std::string extract_repo_owner(std::string_view repo) {
    const std::size_t slash = repo.find('/');
    return slash == std::string_view::npos ? std::string() : to_lower(repo.substr(0, slash));
}

// Pure C++17 FIPS 180-4 SHA-256 + RFC 2104 HMAC-SHA256 for server-minted session authentication (F8).
constexpr std::uint32_t rotr32(std::uint32_t x, unsigned n) { return (x >> n) | (x << (32u - n)); }

std::array<std::uint8_t, 32> sha256_digest(const std::uint8_t* data, std::size_t len) {
    static constexpr std::uint32_t k[64] = {
        0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
        0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
        0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
        0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
        0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
        0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
        0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
        0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u,
    };
    std::uint32_t h[8] = {
        0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au, 0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u,
    };
    std::vector<std::uint8_t> msg(data, data + len);
    msg.push_back(0x80u);
    while ((msg.size() % 64u) != 56u) msg.push_back(0x00u);
    const std::uint64_t bit_len = static_cast<std::uint64_t>(len) * 8u;
    for (int i = 7; i >= 0; --i) msg.push_back(static_cast<std::uint8_t>((bit_len >> (i * 8)) & 0xFFu));

    for (std::size_t off = 0; off < msg.size(); off += 64u) {
        std::uint32_t w[64];
        for (int i = 0; i < 16; ++i) {
            const std::size_t j = off + static_cast<std::size_t>(i * 4);
            w[i] = (static_cast<std::uint32_t>(msg[j]) << 24) | (static_cast<std::uint32_t>(msg[j + 1]) << 16) |
                   (static_cast<std::uint32_t>(msg[j + 2]) << 8) | static_cast<std::uint32_t>(msg[j + 3]);
        }
        for (int i = 16; i < 64; ++i) {
            const std::uint32_t s0 = rotr32(w[i - 15], 7) ^ rotr32(w[i - 15], 18) ^ (w[i - 15] >> 3);
            const std::uint32_t s1 = rotr32(w[i - 2], 17) ^ rotr32(w[i - 2], 19) ^ (w[i - 2] >> 10);
            w[i] = w[i - 16] + s0 + w[i - 7] + s1;
        }
        std::uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], hh = h[7];
        for (int i = 0; i < 64; ++i) {
            const std::uint32_t S1 = rotr32(e, 6) ^ rotr32(e, 11) ^ rotr32(e, 25);
            const std::uint32_t ch = (e & f) ^ ((~e) & g);
            const std::uint32_t t1 = hh + S1 + ch + k[i] + w[i];
            const std::uint32_t S0 = rotr32(a, 2) ^ rotr32(a, 13) ^ rotr32(a, 22);
            const std::uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
            const std::uint32_t t2 = S0 + maj;
            hh = g; g = f; f = e; e = d + t1; d = c; c = b; b = a; a = t1 + t2;
        }
        h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e; h[5] += f; h[6] += g; h[7] += hh;
    }
    std::array<std::uint8_t, 32> out{};
    for (int i = 0; i < 8; ++i) {
        out[static_cast<std::size_t>(i * 4)] = static_cast<std::uint8_t>((h[i] >> 24) & 0xFFu);
        out[static_cast<std::size_t>(i * 4 + 1)] = static_cast<std::uint8_t>((h[i] >> 16) & 0xFFu);
        out[static_cast<std::size_t>(i * 4 + 2)] = static_cast<std::uint8_t>((h[i] >> 8) & 0xFFu);
        out[static_cast<std::size_t>(i * 4 + 3)] = static_cast<std::uint8_t>(h[i] & 0xFFu);
    }
    return out;
}

std::string hmac_sha256_hex(std::string_view key, std::string_view msg) {
    std::array<std::uint8_t, 64> kblock{};
    if (key.size() > 64u) {
        const auto kh = sha256_digest(reinterpret_cast<const std::uint8_t*>(key.data()), key.size());
        std::copy(kh.begin(), kh.end(), kblock.begin());
    } else {
        std::memcpy(kblock.data(), key.data(), key.size());
    }
    std::vector<std::uint8_t> inner(64u + msg.size());
    for (std::size_t i = 0; i < 64u; ++i) inner[i] = static_cast<std::uint8_t>(kblock[i] ^ 0x36u);
    if (!msg.empty()) std::memcpy(inner.data() + 64u, msg.data(), msg.size());
    const auto ih = sha256_digest(inner.data(), inner.size());

    std::array<std::uint8_t, 96> outer{};
    for (std::size_t i = 0; i < 64u; ++i) outer[i] = static_cast<std::uint8_t>(kblock[i] ^ 0x5cu);
    std::copy(ih.begin(), ih.end(), outer.begin() + 64u);
    const auto oh = sha256_digest(outer.data(), outer.size());

    volatile std::uint8_t* wk = kblock.data();
    for (std::size_t i = 0; i < kblock.size(); ++i) wk[i] = 0;

    static constexpr char kHex[] = "0123456789abcdef";
    std::string hex;
    hex.reserve(64);
    for (std::uint8_t b : oh) {
        hex.push_back(kHex[(b >> 4) & 0x0Fu]);
        hex.push_back(kHex[b & 0x0Fu]);
    }
    return hex;
}

std::string canonical_caller_claim(const CallerContext& c) {
    auto lp = [](std::string_view s) { return std::to_string(s.size()) + ":" + std::string(s); };
    return "v2-broker-auth|" + lp(c.ai_name) + "|" + lp(c.owner) + "|" + lp(c.workspace_org) + "|" +
           lp(c.bound_account()) + "|" + lp(c.session_id) + "|adm=" + (c.is_admin ? "1" : "0") +
           "|chd=" + (c.is_child ? "1" : "0");
}

bool has_path_component(std::string_view path, std::string_view part) {
    std::size_t pos = 0;
    while (pos <= path.size()) {
        const std::size_t sep = path.find_first_of("/\\", pos);
        const std::string_view tok = path.substr(pos, sep == std::string_view::npos ? std::string_view::npos : sep - pos);
        if (tok == part) return true;
        if (sep == std::string_view::npos) break;
        pos = sep + 1;
    }
    return false;
}

std::string base_program_name(std::string_view p) {
    const std::size_t sep = p.find_last_of("/\\");
    std::string b = to_lower(sep == std::string_view::npos ? p : p.substr(sep + 1));
    if (b.size() > 4 && b.substr(b.size() - 4) == ".exe") b.resize(b.size() - 4);
    return b;
}

bool is_forbidden_exec_basename(std::string_view base) {
    static constexpr std::array<const char*, 46> kBlocked = {
        "sudo", "su", "doas", "pkexec", "dzdo", "pfexec", "run0", "gosu", "chroot", "nsenter", "unshare",
        "mount", "umount", "fusermount", "fusermount3", "passwd", "chsh", "chfn", "newgrp", "gpasswd",
        "usermod", "useradd", "groupmod", "visudo", "chown", "chmod", "chflags", "setfacl", "chattr",
        "launchctl", "systemctl", "service", "security", "dscl", "csrutil", "spctl", "kextload", "kmutil",
        "ssh-agent", "ssh-add", "nexus_broker_host", "nexus_app_host", "nexus-server", "nova-secrets",
        "gdb", "lldb",
    };
    for (const char* b : kBlocked) if (base == b) return true;
    return base == "strace" || base == "dtrace" || base == "ptrace";
}

bool under_dir_prefix(std::string_view path, std::string_view root) {
    if (root.empty()) return false;
    while (root.size() > 1 && root.back() == '/') root.remove_suffix(1);
    if (path == root) return true;
    return path.size() > root.size() && path.substr(0, root.size()) == root && path[root.size()] == '/';
}

bool is_forbidden_cwd_tree(std::string_view canon) {
    if (canon.empty() || canon == "/") return true;
    for (const char* comp : {".ssh", ".gnupg", ".aws", ".kube", ".nexus"}) {
        if (has_path_component(canon, comp)) return true;
    }
    static constexpr std::array<const char*, 13> kBlockedTrees = {
        "/etc", "/private/etc", "/usr", "/bin", "/sbin", "/System", "/Library",
        "/Volumes", "/root", "/proc", "/sys", "/dev", "/boot",
    };
    for (const char* t : kBlockedTrees) if (under_dir_prefix(canon, t)) return true;
    if (canon == "/Users" || canon == "/home" || canon == "/var" || canon == "/private" || canon == "/private/var") {
        return true;
    }
    // Reject bare /Users/<owner> or /home/<owner> root (require a concrete project/tmp subdirectory).
    for (std::string_view prefix : {std::string_view("/Users/"), std::string_view("/home/")}) {
        if (canon.rfind(prefix, 0) == 0) {
            const std::string_view rest = canon.substr(prefix.size());
            if (rest.empty() || rest.find('/') == std::string_view::npos) return true;
        }
    }
    return false;
}

bool has_github_repo_write_grant(const BrokerDirectory& dir, const std::string& ai, std::string_view target_repo) {
    if (target_repo.empty()) return false;
    const auto it = dir.github_write_repos.find(ai);
    if (it == dir.github_write_repos.end()) return false;
    const std::string low_repo = to_lower(target_repo);
    if (it->second.count(low_repo) > 0 || it->second.count("*") > 0) return true;
    const std::string owner = extract_repo_owner(low_repo);
    return !owner.empty() && it->second.count(owner + "/*") > 0;
}

}  // namespace

const char* access_domain_name(AccessDomain domain) {
    return domain == AccessDomain::mas_bandwidth ? "mas-bandwidth" : "robotgamedevelopers";
}

AccessDomain classify_access_domain(std::string_view workspace_org) {
    return workspace_org == "mas-bandwidth" ? AccessDomain::mas_bandwidth : AccessDomain::robotgamedevelopers;
}

bool CallerContext::is_valid() const {
    return valid_ai_token(ai_name) && !owner.empty() && !session_id.empty() && valid_ai_token(bound_account());
}

std::string mint_broker_session_token(std::string_view secret_key, const CallerContext& caller) {
    if (secret_key.size() < 16u || !caller.is_valid()) return {};
    return hmac_sha256_hex(secret_key, canonical_caller_claim(caller));
}

bool verify_broker_session_token(std::string_view secret_key, const CallerContext& caller, std::string_view token_hex) {
    if (secret_key.size() < 16u || token_hex.size() != 64u || !caller.is_valid()) return false;
    const std::string expected = hmac_sha256_hex(secret_key, canonical_caller_claim(caller));
    unsigned char diff = 0;
    for (std::size_t i = 0; i < 64u; ++i) {
        const unsigned char a = static_cast<unsigned char>(std::tolower(static_cast<unsigned char>(token_hex[i])));
        const unsigned char b = static_cast<unsigned char>(expected[i]);
        diff |= static_cast<unsigned char>(a ^ b);
    }
    return diff == 0;
}

bool verify_socket_peer_same_uid(core::platform::native_handle fd, std::string& why) {
    why.clear();
    if (fd == core::platform::invalid_handle) {
        why = "DIAL AUTH REFUSED: invalid socket handle";
        return false;
    }
#if defined(__linux__)
    struct ucred cred {};
    socklen_t len = sizeof(cred);
    if (::getsockopt(static_cast<int>(fd), SOL_SOCKET, SO_PEERCRED, &cred, &len) != 0 || len != sizeof(cred)) {
        why = "DIAL AUTH REFUSED: handle is not a local Unix stream socket with SO_PEERCRED";
        return false;
    }
    if (cred.uid != ::geteuid()) {
        why = "DIAL AUTH REFUSED: socket peer UID does not match broker UID";
        return false;
    }
    return true;
#elif defined(__APPLE__) || defined(__FreeBSD__) || defined(__OpenBSD__) || defined(__NetBSD__)
    uid_t peer_uid = static_cast<uid_t>(-1);
    gid_t peer_gid = static_cast<gid_t>(-1);
    if (::getpeereid(static_cast<int>(fd), &peer_uid, &peer_gid) != 0) {
        why = "DIAL AUTH REFUSED: handle is not a connected local Unix stream socket";
        return false;
    }
    if (peer_uid != ::geteuid()) {
        why = "DIAL AUTH REFUSED: socket peer UID does not match broker UID";
        return false;
    }
    return true;
#elif defined(_WIN32)
    if (GetFileType(reinterpret_cast<HANDLE>(fd)) != FILE_TYPE_PIPE) {
        why = "DIAL AUTH REFUSED: handle is not a local named pipe";
        return false;
    }
    return true;
#else
    return true;
#endif
}

bool validate_secrets_exec_target(const std::string& program, const std::string& cwd,
                                  const std::vector<std::string>& allowed_roots, std::string& out_resolved_cwd,
                                  std::string& why) {
    why.clear();
    out_resolved_cwd.clear();
    if (program.empty() || program.find('\0') != std::string::npos) {
        why = "SEC REFUSED: invalid program path for nexus_secrets exec";
        return false;
    }
    for (const unsigned char c : program) {
        if (c < 0x20u || c == 0x7Fu) { why = "SEC REFUSED: control character in program path"; return false; }
    }
    if (has_path_component(program, "..")) {
        why = "SEC REFUSED: path traversal '..' forbidden in nexus_secrets exec program";
        return false;
    }
    if (is_forbidden_exec_basename(base_program_name(program))) {
        why = "SEC REFUSED: executing privilege-escalation or broker binary '" + program + "' is forbidden";
        return false;
    }
#if !defined(_WIN32)
    struct stat pst {};
    if (::stat(program.c_str(), &pst) == 0) {
        if ((pst.st_mode & (S_ISUID | S_ISGID)) != 0) {
            why = "SEC REFUSED: setuid/setgid executable '" + program + "' is forbidden in nexus_secrets exec";
            return false;
        }
        char real_prog[PATH_MAX];
        if (::realpath(program.c_str(), real_prog) != nullptr &&
            is_forbidden_exec_basename(base_program_name(real_prog))) {
            why = "SEC REFUSED: symlinked privilege-escalation or broker binary '" + program + "' is forbidden";
            return false;
        }
    }
#endif

    const std::string target_cwd = !cwd.empty() ? cwd : (!allowed_roots.empty() ? allowed_roots.front() : std::string());
    if (target_cwd.empty()) return true;
    if (target_cwd.find('\0') != std::string::npos || has_path_component(target_cwd, "..")) {
        why = "SEC REFUSED: invalid or traversal cwd '" + target_cwd + "'";
        return false;
    }
#if !defined(_WIN32)
    if (target_cwd.front() != '/') {
        why = "SEC REFUSED: nexus_secrets exec cwd must be an absolute path";
        return false;
    }
    const int dir_fd = ::open(target_cwd.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (dir_fd < 0) {
        why = (errno == ELOOP || errno == ENOTDIR)
                  ? "SEC REFUSED: nexus_secrets exec cwd cannot be a symlink or non-directory"
                  : ("SEC REFUSED: nexus_secrets exec cwd inaccessible: " + target_cwd);
        return false;
    }
    struct stat fd_st {};
    const bool fstat_ok = (::fstat(dir_fd, &fd_st) == 0);
    ::close(dir_fd);
    char real_buf[PATH_MAX];
    if (!fstat_ok || ::realpath(target_cwd.c_str(), real_buf) == nullptr) {
        why = "SEC REFUSED: failed to canonicalize nexus_secrets exec cwd";
        return false;
    }
    struct stat real_st {};
    if (::stat(real_buf, &real_st) != 0 || real_st.st_dev != fd_st.st_dev || real_st.st_ino != fd_st.st_ino) {
        why = "SEC REFUSED: nexus_secrets exec cwd contains symlink traversal or changed during check";
        return false;
    }
    const std::string canon_cwd(real_buf);
    // Also refuse intermediate symlinks inside any configured allowed_root.
    if (is_forbidden_cwd_tree(canon_cwd)) {
        why = "SEC REFUSED: nexus_secrets exec cwd '" + canon_cwd + "' violates workspace confinement floor";
        return false;
    }
    if (!allowed_roots.empty()) {
        bool in_allowed = false;
        for (const std::string& r : allowed_roots) {
            if (r.empty()) continue;
            char root_buf[PATH_MAX];
            const std::string canon_root = (::realpath(r.c_str(), root_buf) != nullptr) ? std::string(root_buf) : r;
            if (under_dir_prefix(canon_cwd, canon_root)) {
                // Verify no intermediate component between canon_root and target_cwd was a symlink if prefixed by r.
                if (under_dir_prefix(target_cwd, r) && target_cwd.size() > r.size()) {
                    std::size_t pos = r.size();
                    if (target_cwd[pos] == '/') ++pos;
                    bool bad_link = false;
                    while (pos < target_cwd.size()) {
                        const std::size_t sl = target_cwd.find('/', pos);
                        const std::string sub = target_cwd.substr(0, sl);
                        struct stat lst {};
                        if (::lstat(sub.c_str(), &lst) != 0 || S_ISLNK(lst.st_mode)) { bad_link = true; break; }
                        if (sl == std::string::npos) break;
                        pos = sl + 1;
                    }
                    if (bad_link) {
                        why = "SEC REFUSED: symlink component inside workspace cwd is forbidden";
                        return false;
                    }
                }
                in_allowed = true;
                break;
            }
        }
        if (!in_allowed) {
            why = "SEC REFUSED: nexus_secrets exec cwd '" + canon_cwd + "' is outside allowed workspace floor";
            return false;
        }
    }
    out_resolved_cwd = canon_cwd;
    return true;
#else
    std::error_code ec;
    const auto p = std::filesystem::path(target_cwd);
    if (!p.is_absolute() || std::filesystem::is_symlink(p, ec) || !std::filesystem::is_directory(p, ec)) {
        why = "SEC REFUSED: nexus_secrets exec cwd must be an absolute non-symlink directory";
        return false;
    }
    const std::string canon_cwd = std::filesystem::canonical(p, ec).generic_string();
    if (ec || is_forbidden_cwd_tree(canon_cwd)) {
        why = "SEC REFUSED: nexus_secrets exec cwd violates workspace confinement floor";
        return false;
    }
    if (!allowed_roots.empty()) {
        bool ok = false;
        for (const std::string& r : allowed_roots) {
            const std::string cr = std::filesystem::weakly_canonical(std::filesystem::path(r), ec).generic_string();
            if (!ec && under_dir_prefix(canon_cwd, cr)) { ok = true; break; }
        }
        if (!ok) { why = "SEC REFUSED: nexus_secrets exec cwd outside allowed workspace floor"; return false; }
    }
    out_resolved_cwd = canon_cwd;
    return true;
#endif
}

bool verify_pq_tls(const PqTlsSessionInfo& info, std::string& why) {
    why.clear();
    if (!info.peer_verified) { why = "PQ-TLS refused: peer certificate verification required"; return false; }
    if (info.tls_version != "TLSv1.3") {
        why = "PQ-TLS refused: requires TLSv1.3, got '" + info.tls_version + "'";
        return false;
    }
    if (!is_allowed_pq_kex(info.kex)) {
        why = "PQ-TLS refused: classical or unknown key exchange '" + info.kex +
              "' rejected (requires post-quantum hybrid X25519MLKEM768/MLKEM)";
        return false;
    }
    if (!is_allowed_256_aead(info.cipher)) {
        why = "PQ-TLS refused: cipher '" + info.cipher + "' rejected (requires 256-bit AEAD)";
        return false;
    }
    return true;
}

bool verify_pq_ssh_argv(const std::vector<std::string>& argv, std::string& why) {
    why.clear();
    if (!has_option(argv, "/dev/null") || !has_option(argv, "IdentitiesOnly=yes") ||
        !has_option(argv, "BatchMode=yes") || !has_option(argv, "StrictHostKeyChecking=yes") ||
        !has_option(argv, "ForwardAgent=no") || !has_option(argv, "ClearAllForwardings=yes")) {
        why = "PQ-SSH refused: missing mandatory SSH isolation options";
        return false;
    }
    if (!has_option(argv, std::string("KexAlgorithms=") + kPqSshKex)) {
        why = "PQ-SSH refused: missing post-quantum KexAlgorithms";
        return false;
    }
    if (!has_option(argv, std::string("Ciphers=") + kPqSshCiphers)) {
        why = "PQ-SSH refused: missing 256-bit AEAD SSH Ciphers";
        return false;
    }
    return true;
}

bool resolve_ssh_keys(const CallerContext& caller, std::vector<std::string>& out_keys, std::string& why) {
    out_keys.clear();
    why.clear();
    if (!caller.is_valid()) { why = "CREDENTIAL REFUSED: invalid server caller identity"; return false; }
    const std::string tag = upper_secret_ai(caller.ai_name);
    out_keys.push_back("ID_" + tag);
    if (to_lower(caller.owner) == "glenn" && caller.access_domain() == AccessDomain::mas_bandwidth) {
        out_keys.push_back("ID_" + tag + "_MAS");
    }
    return true;
}

namespace {

std::string normalize_repo_target(std::string_view raw) {
    std::string s(raw);
    std::string low = to_lower(s);
    for (std::string_view pfx : {"https://github.com/", "http://github.com/", "github.com/"}) {
        if (low.rfind(pfx, 0) == 0) {
            s.erase(0, pfx.size());
            break;
        }
    }
    while (!s.empty() && s.front() == '/') s.erase(0, 1);
    const std::size_t q = s.find_first_of("?#");
    if (q != std::string::npos) s.erase(q);
    while (!s.empty() && s.back() == '/') s.pop_back();
    const std::size_t s1 = s.find('/');
    if (s1 != std::string::npos) {
        const std::size_t s2 = s.find('/', s1 + 1);
        if (s2 != std::string::npos) s.erase(s2);
    }
    if (s.size() > 4 && to_lower(s.substr(s.size() - 4)) == ".git") s.erase(s.size() - 4);
    return s;
}

bool extract_github_url_repo(std::string_view arg, std::string& out_repo) {
    const std::string low = to_lower(arg);
    std::size_t off = std::string::npos;
    for (std::string_view pfx : {"https://github.com/", "http://github.com/", "github.com/"}) {
        if (low.rfind(pfx, 0) == 0) {
            off = pfx.size();
            break;
        }
    }
    if (off == std::string::npos) return false;
    std::string rest(arg.substr(off));
    const std::size_t q = rest.find_first_of("?#");
    if (q != std::string::npos) rest.erase(q);
    const std::size_t s1 = rest.find('/');
    if (s1 == std::string::npos || s1 == 0) return false;
    const std::size_t s2 = rest.find('/', s1 + 1);
    std::string owner = rest.substr(0, s1);
    std::string repo = (s2 == std::string::npos) ? rest.substr(s1 + 1) : rest.substr(s1 + 1, s2 - s1 - 1);
    if (repo.size() > 4 && to_lower(repo.substr(repo.size() - 4)) == ".git") repo.erase(repo.size() - 4);
    if (owner.empty() || repo.empty()) return false;
    out_repo = owner + "/" + repo;
    return true;
}

bool record_repo_target(std::string_view raw, std::string& out_repo, std::string& err_out) {
    const std::string norm = normalize_repo_target(raw);
    if (norm.empty()) return true;
    if (out_repo.empty()) {
        out_repo = norm;
        return true;
    }
    if (to_lower(out_repo) != to_lower(norm)) {
        err_out = "SEC-02 REFUSED: conflicting repository targets ('" + out_repo + "' vs '" + norm + "')";
        return false;
    }
    return true;
}

bool is_value_long_flag(std::string_view low_flag) {
    static constexpr std::array<const char*, 27> kValFlags = {
        "--title", "--body", "--header", "--json", "--limit", "--state", "--base", "--head",
        "--author", "--assignee", "--label", "--milestone", "--search", "--commit", "--branch",
        "--workflow", "--event", "--status", "--user", "--job", "--hostname", "--ref", "--dir",
        "--pattern", "--comment", "--subject", "--match-head-commit",
    };
    for (const char* f : kValFlags) {
        if (low_flag == f) return true;
    }
    return false;
}

}  // namespace

std::string github_security_floor(const std::vector<std::string>& args, std::string& out_repo, bool& out_writes) {
    out_repo.clear();
    out_writes = false;
    if (args.empty()) return "SEC-02 REFUSED: provide gh subcommand arguments";
    if (!args[0].empty() && args[0][0] == '-') {
        return "SEC-02 REFUSED: leading flag before gh subcommand is not allowed";
    }

    bool saw_explicit_read_method = false;
    bool saw_raw_field = false;
    bool after_double_dash = false;
    std::vector<std::string> positionals;
    std::string repo_err;

    for (std::size_t i = 0; i < args.size(); ++i) {
        const std::string& a = args[i];
        const std::string low = to_lower(a);

        if (!after_double_dash && a == "--") {
            after_double_dash = true;
            continue;
        }

        if (!after_double_dash && a.size() >= 2 && a[0] == '-' && a[1] == '-') {
            const std::size_t eq = a.find('=');
            const std::string flag = (eq == std::string::npos) ? low : low.substr(0, eq);
            const bool has_eq = (eq != std::string::npos);
            auto take_val = [&]() -> std::string {
                if (has_eq) return a.substr(eq + 1);
                return (i + 1 < args.size()) ? args[++i] : std::string{};
            };

            if (flag == "--web" || flag == "--editor") {
                return "SEC-02 REFUSED: interactive flag " + a + " is not allowed";
            }
            if (flag == "--input" || flag == "--body-file" || flag == "--field" || flag == "--notes-file" ||
                flag == "--recover" || flag == "--attach") {
                return "SEC-02 REFUSED: file/env reading flag " + a + " is blocked (pass inline values)";
            }
            if (flag == "--raw-field") {
                saw_raw_field = true;
                (void)take_val();
                continue;
            }
            if (flag == "--repo") {
                const std::string val = take_val();
                if (!record_repo_target(val, out_repo, repo_err)) return repo_err;
                continue;
            }
            if (flag == "--method") {
                const std::string method = to_lower(take_val());
                if (!method.empty()) {
                    if (method == "get" || method == "head") saw_explicit_read_method = true;
                    else out_writes = true;
                }
                continue;
            }
            if (flag == "--jq" || flag == "--template") {
                const std::string expr = take_val();
                if (to_lower(expr).find("env") != std::string::npos) {
                    return "SEC-02 REFUSED: " + flag + " expression cannot inspect env";
                }
                continue;
            }
            if (!has_eq && is_value_long_flag(flag) && i + 1 < args.size()) {
                ++i;
            }
            continue;
        }

        if (!after_double_dash && a.size() >= 2 && a[0] == '-' && a[1] != '-') {
            for (std::size_t j = 1; j < a.size(); ++j) {
                const char ch = a[j];
                auto take_short_val = [&]() -> std::string {
                    if (j + 1 < a.size()) return a.substr(j + 1);
                    return (i + 1 < args.size()) ? args[++i] : std::string{};
                };
                if (ch == 'w' || ch == 'e') {
                    return "SEC-02 REFUSED: interactive flag " + a + " is not allowed";
                }
                if (ch == 'F' || ch == 'T') {
                    return "SEC-02 REFUSED: file/env reading flag " + a + " is blocked (pass inline values)";
                }
                if (ch == 'q' || ch == 't') {
                    const std::string expr = take_short_val();
                    if (to_lower(expr).find("env") != std::string::npos) {
                        return "SEC-02 REFUSED: --jq expression cannot inspect env";
                    }
                    break;
                }
                if (ch == 'R') {
                    const std::string val = take_short_val();
                    if (!record_repo_target(val, out_repo, repo_err)) return repo_err;
                    break;
                }
                if (ch == 'X') {
                    const std::string method = to_lower(take_short_val());
                    if (!method.empty()) {
                        if (method == "get" || method == "head") saw_explicit_read_method = true;
                        else out_writes = true;
                    }
                    break;
                }
                if (ch == 'f') {
                    saw_raw_field = true;
                    (void)take_short_val();
                    break;
                }
                if (ch == 'H' || ch == 'L' || ch == 'b' || ch == 'B' || ch == 'l' || ch == 'a' || ch == 'm' ||
                    ch == 's' || ch == 'S') {
                    (void)take_short_val();
                    break;
                }
            }
            continue;
        }

        positionals.push_back(a);
        std::string url_repo;
        if (extract_github_url_repo(a, url_repo)) {
            if (!record_repo_target(url_repo, out_repo, repo_err)) return repo_err;
        }
    }

    if (positionals.empty()) return "SEC-02 REFUSED: provide gh subcommand arguments";

    static constexpr std::array<const char*, 12> kBlockedTop = {
        "auth", "config", "secret", "variable", "ssh-key", "gpg-key",
        "codespace", "extension", "extensions", "ext", "alias", "gist",
    };
    const std::string cmd0 = to_lower(positionals[0]);
    for (const char* b : kBlockedTop) {
        if (cmd0 == b) {
            return "SEC-02 REFUSED: gh " + positionals[0] + " cannot run via broker because it reaches credentials or config";
        }
    }

    if (positionals.size() >= 2) {
        const std::string cmd1 = to_lower(positionals[1]);
        const std::string pair = cmd0 + " " + cmd1;
        static constexpr std::array<const char*, 17> kBlockedPairs = {
            "pr checkout", "issue develop", "run download", "release download", "release verify-asset",
            "release delete", "repo clone", "repo fork", "repo sync", "repo create", "repo edit",
            "repo rename", "repo archive", "repo delete", "repo deploy-key", "repo autolink", "repo set-default",
        };
        for (const char* bp : kBlockedPairs) {
            if (pair == bp) return "SEC-02 REFUSED: gh " + pair + " is disallowed in central broker mode";
        }
        static constexpr std::array<const char*, 19> kWriteVerbs = {
            "create", "merge", "close", "reopen", "edit", "comment", "review", "rerun", "cancel", "delete",
            "upload", "run", "enable", "disable", "lock", "unlock", "ready", "revert", "update-branch",
        };
        for (const char* wv : kWriteVerbs) {
            if (cmd1 == wv) out_writes = true;
        }
    }

    if (cmd0 == "api") {
        if (saw_raw_field && !saw_explicit_read_method) out_writes = true;
        if (positionals.size() >= 2) {
            std::string ep = positionals[1];
            while (!ep.empty() && ep.front() == '/') ep.erase(0, 1);
            const std::string ep_low = to_lower(ep);
            if (ep_low == "graphql" || ep_low.rfind("graphql/", 0) == 0 || ep_low.rfind("graphql?", 0) == 0) {
                return "SEC-02 REFUSED: gh api graphql is disallowed in central broker mode";
            }
            if (ep_low.rfind("repos/", 0) == 0) {
                const std::string_view rest(ep.data() + 6, ep.size() - 6);
                const std::size_t s1 = rest.find('/');
                if (s1 != std::string_view::npos) {
                    const std::string ep_repo(rest.substr(0, rest.find('/', s1 + 1)));
                    if (!record_repo_target(ep_repo, out_repo, repo_err)) return repo_err;
                }
            } else if (ep_low.rfind("orgs/", 0) == 0) {
                const std::string_view rest(ep.data() + 5, ep.size() - 5);
                const std::size_t s1 = rest.find('/');
                const std::string org(s1 == std::string_view::npos ? rest : rest.substr(0, s1));
                if (!org.empty()) {
                    if (!record_repo_target(org + "/*", out_repo, repo_err)) return repo_err;
                }
            }
        }
    }
    return {};
}

bool is_nova_bridge_tool_name(std::string_view tool_name) {
    static constexpr std::array<const char*, 12> kBridgeTools = {
        "nexus_tools", "nexus_bus_send", "nexus_bus_status", "nexus_cairn",
        "nexus_config", "nexus_registry", "nexus_sprint", "nexus_fleet",
        "nexus_reserve", "nexus_sandbox", "nexus_roadmap", "nexus_go_cache_clean",
    };
    for (const char* t : kBridgeTools) if (tool_name == t) return true;
    return false;
}

DefaultPolicyEvaluator::DefaultPolicyEvaluator(BrokerDirectory dir) : dir_(std::move(dir)) {}

PolicyDecision DefaultPolicyEvaluator::evaluate(const PolicyQuery& query) const {
    PolicyDecision dec;
    dec.domain = query.caller.access_domain();

    if (!query.caller.is_valid()) {
        dec.allowed = false;
        dec.reason = "POLICY REFUSED: invalid server caller identity";
        return dec;
    }

    if (query.tool == "nexus_health" || query.tool == "nexus_version" || query.tool == "nexus_own") {
        dec.capability = query.tool.substr(6) + (query.action.empty() ? "" : "." + query.action);
        dec.allowed = true;
    } else if (query.tool == "nexus_secrets") {
        dec.capability = "secrets." + query.action;
        if (query.action == "exec") {
            if (!query.caller.is_admin || query.caller.is_child) {
                dec.allowed = false;
                dec.reason = "SEC REFUSED (v2-secrets-exec-scope): nexus_secrets exec is allowed only for "
                             "non-child admin AIs; use brokered tools (nexus_ssh, nexus_github, nexus_bsky, "
                             "nexus_mail, nexus_discord) instead.";
                return dec;
            }
            if (query.arguments.is_object() && !query.arguments.object_val.empty()) {
                const JsonValue* ov = query.arguments.find("only");
                if (ov == nullptr || !ov->is_array() || ov->array_val.empty()) {
                    dec.allowed = false;
                    dec.reason = "SEC REFUSED: nexus_secrets exec requires non-empty only array of secret names";
                    return dec;
                }
                const JsonValue* cv = query.arguments.find("command");
                if (cv != nullptr && cv->is_array() && !cv->array_val.empty() && cv->array_val[0].is_string()) {
                    std::string cwd, resolved, why;
                    query.arguments.get_string("cwd", cwd);
                    if (!validate_secrets_exec_target(cv->array_val[0].string_val, cwd, dir_.allowed_workspace_roots,
                                                      resolved, why)) {
                        dec.allowed = false;
                        dec.reason = why;
                        return dec;
                    }
                }
            }
            dec.allowed = true;
        } else if (query.action == "set") {
            if (query.caller.is_child) {
                dec.allowed = false;
                dec.reason = "refused: child subagents cannot open interactive vault secret prompt";
                return dec;
            }
            dec.allowed = true;
        } else if (query.action == "grant" || query.action == "seat add" || query.action == "seat remove" ||
                   query.action == "init") {
            if (!query.caller.is_admin || query.caller.is_child) {
                dec.allowed = false;
                dec.reason = "SEC REFUSED: nexus_secrets " + query.action + " requires non-child admin AI";
                return dec;
            }
            dec.allowed = true;
        } else if (query.action == "names" || query.action == "seat list") {
            dec.allowed = true;
        } else {
            dec.allowed = false;
            dec.reason = "SEC REFUSED: unknown nexus_secrets action '" + query.action + "'";
            return dec;
        }
    } else if (query.tool == "nexus_session_open") {
        dec.capability = "session.open";
        if (query.caller.is_child) {
            dec.allowed = false;
            dec.reason = "SEC REFUSED: child subagents cannot open secondary top-level sessions";
            return dec;
        }
        dec.allowed = true;
    } else if (query.tool == "nexus_ssh") {
        dec.capability = "ssh." + query.action;
        std::string why;
        if (!resolve_ssh_keys(query.caller, dec.key_names, why)) {
            dec.allowed = false;
            dec.reason = why;
            return dec;
        }
        const auto it = dir_.ssh_hosts.find(query.target);
        if (it == dir_.ssh_hosts.end()) {
            dec.allowed = false;
            dec.reason = "SSH REFUSED: unknown fleet host '" + query.target + "'";
            return dec;
        }
        if (it->second.domain == AccessDomain::mas_bandwidth &&
            (dec.domain != AccessDomain::mas_bandwidth || to_lower(query.caller.owner) != "glenn")) {
            dec.allowed = false;
            dec.reason = "SSH REFUSED: host '" + query.target + "' requires owner glenn in mas-bandwidth domain "
                         "(current domain=" + std::string(access_domain_name(dec.domain)) + ")";
            return dec;
        }
        dec.allowed = true;
    } else if (query.tool == "nexus_github") {
        dec.capability = query.writes ? ("github.write." + query.action) : ("github." + query.action);
        const std::string repo_owner = extract_repo_owner(query.target);
        if (repo_owner == "mas-bandwidth" &&
            (dec.domain != AccessDomain::mas_bandwidth || to_lower(query.caller.owner) != "glenn")) {
            dec.allowed = false;
            dec.reason = "SEC-02 REFUSED: repository '" + query.target +
                         "' requires owner glenn in mas-bandwidth domain";
            return dec;
        }
        if (query.writes) {
            const bool admin_ok = query.caller.is_admin && !query.caller.is_child;
            const bool ai_grant = !query.caller.is_child && (dir_.github_write_ais.count(query.caller.ai_name) > 0);
            const bool repo_grant = !query.caller.is_child &&
                                    has_github_repo_write_grant(dir_, query.caller.ai_name, query.target);
            if (!admin_ok && !ai_grant && !repo_grant) {
                dec.allowed = false;
                dec.reason = "SEC-02 REFUSED: mutating nexus_github command requires non-child admin seat, "
                             "github.write grant, or allowed owner/repo write rule";
                return dec;
            }
        }
        if (!dir_.github_secret_name.empty()) dec.key_names.push_back(dir_.github_secret_name);
        dec.allowed = true;
    } else if (query.tool == "nexus_bsky") {
        dec.capability = "bsky." + query.action;
        const auto it = dir_.bsky_accounts.find(query.caller.ai_name);
        if (it == dir_.bsky_accounts.end()) {
            dec.allowed = false;
            dec.reason = "BSKY REFUSED: no Bluesky account configured for AI '" + query.caller.ai_name + "'";
            return dec;
        }
        dec.key_names.push_back(it->second.secret_name);
        dec.allowed = true;
    } else if (query.tool == "nexus_mail") {
        dec.capability = "mail." + query.action;
        const auto it = dir_.mail_accounts.find(query.caller.ai_name);
        if (it == dir_.mail_accounts.end()) {
            dec.allowed = false;
            dec.reason = "MAIL REFUSED: no Mox mailbox configured for AI '" + query.caller.ai_name + "'";
            return dec;
        }
        dec.key_names.push_back(it->second.secret_name);
        dec.allowed = true;
    } else if (query.tool == "nexus_discord") {
        dec.capability = "discord." + query.action;
        const auto it = dir_.discord_accounts.find(query.caller.ai_name);
        if (it == dir_.discord_accounts.end()) {
            dec.allowed = false;
            dec.reason = "DISCORD REFUSED: no Discord bot configured for AI '" + query.caller.ai_name + "'";
            return dec;
        }
        dec.key_names.push_back(it->second.secret_name);
        dec.allowed = true;
    } else if (dir_.enable_host_nova_bridge && is_nova_bridge_tool_name(query.tool)) {
        dec.capability = "bridge." + query.tool + (query.action.empty() ? "" : "." + query.action);
        if (query.tool == "nexus_cairn" && query.caller.is_child &&
            (query.action == "open" || query.action == "append")) {
            dec.allowed = false;
            dec.reason = "SEC REFUSED: child subagents cannot open or append session cairns";
            return dec;
        }
        dec.allowed = true;
    } else {
        dec.capability = "unknown." + query.tool;
        dec.allowed = false;
        dec.reason = "POLICY REFUSED: unknown or unconfigured broker tool '" + query.tool + "'";
        return dec;
    }

    if (hook_ != nullptr && dec.allowed) {
        const PolicyDecision hook_dec = hook_->evaluate(query);
        if (!hook_dec.allowed) {
            dec.allowed = false;
            dec.reason = hook_dec.reason.empty() ? "POLICY REFUSED by Starlark rule" : hook_dec.reason;
            return dec;
        }
    }
    return dec;
}

DefaultSecretRedactor::~DefaultSecretRedactor() {
    std::lock_guard<std::mutex> lock(mu_);
    for (std::string& s : secrets_) wipe_str(s);
    secrets_.clear();
}

void DefaultSecretRedactor::register_secret(std::string value) {
    if (value.empty()) return;
    std::lock_guard<std::mutex> lock(mu_);
    if (std::find(secrets_.begin(), secrets_.end(), value) == secrets_.end()) {
        secrets_.push_back(std::move(value));
        std::sort(secrets_.begin(), secrets_.end(),
                  [](const std::string& a, const std::string& b) { return a.size() > b.size(); });
    }
}

std::string DefaultSecretRedactor::redact(std::string_view input) const {
    std::string out(input);
    {
        std::lock_guard<std::mutex> lock(mu_);
        for (const std::string& sec : secrets_) {
            if (sec.empty()) continue;
            std::size_t pos = 0;
            while ((pos = out.find(sec, pos)) != std::string::npos) {
                out.replace(pos, sec.size(), "<REDACTED>");
                pos += 10;
            }
        }
    }
    out = strip_token_prefix(out, "Bearer ");
    out = strip_token_prefix(out, "Basic ");
    for (const char* prefix : {"ghp_", "gho_", "ghu_", "ghs_", "github_pat_", "NXKEY-SECRET-V2-"}) {
        out = strip_token_prefix(out, prefix);
    }
    strip_control_and_bidi(out);
    return out;
}

}  // namespace nexus::app::broker
