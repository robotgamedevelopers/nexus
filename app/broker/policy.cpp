// nexus application, layer A7: access domains, PQ-crypto verification, owner key isolation, GitHub floor, auth, redactor.
#include "app/broker/policy.h"
#include "app/broker/github_api_rule.h"
#include "app/wall/nexus_dirs.h"

#include "app/broker/board_tools.h"
#include "app/broker/ssh_fleet.h"

#include "app/common/ai_name.h"
#include "crypto/pq_sign.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstring>
#include <filesystem>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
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
    return ai_name::windows_alias_reason(s) == nullptr;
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

void strip_control_and_bidi_impl(std::string& text) {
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

// HMAC-SHA256 for server-minted session authentication (F8) is core/crypto's, the one copy in nexus; the digest is
// hex-encoded here and core's buffer wiped. Empty when core answers anything but 32 bytes.
std::string hmac_sha256_hex(std::string_view key, std::string_view msg) {
    ::nexus::core::crypto::Bytes mac = ::nexus::core::crypto::hmac_sha256(
        reinterpret_cast<const std::uint8_t*>(key.data()), key.size(),
        reinterpret_cast<const std::uint8_t*>(msg.data()), msg.size());
    std::string hex;
    if (mac.size() == 32u) {
        static constexpr char kHex[] = "0123456789abcdef";
        hex.reserve(64);
        for (std::uint8_t b : mac) {
            hex.push_back(kHex[(b >> 4) & 0x0Fu]);
            hex.push_back(kHex[b & 0x0Fu]);
        }
    }
    ::nexus::core::crypto::wipe_bytes(mac.data(), mac.size());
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
    for (const char* comp : {".ssh", ".gnupg", ".aws", ".kube"}) {
        if (has_path_component(canon, comp)) return true;
    }
    for (const std::string_view own : wall::kNexusDirs) {
        if (has_path_component(canon, std::string(own).c_str())) return true;
    }
    static constexpr std::array<const char*, 12> kBlockedTrees = {
        "/etc", "/private/etc", "/usr", "/bin", "/sbin", "/System", "/Library",
        "/root", "/proc", "/sys", "/dev", "/boot",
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
    if (expected.size() != 64u) return false;  // a digest failed: refuse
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

std::string ssh_copy_win_norm(std::string p) {
    for (char& c : p) if (c == '\\') c = '/';
    if (p.rfind("//?/UNC/", 0) == 0) p = "//" + p.substr(8);
    else if (p.rfind("//?/", 0) == 0) p = p.substr(4);
    while (p.size() > 1 && p.back() == '/' && !(p.size() == 3 && p[1] == ':')) p.pop_back();
    return p;
}

namespace {

// The canonical path of an existing file or dir, following links: realpath, or the final path on Windows.
bool ssh_copy_canon_existing_any(const std::string& p, std::string& out) {
#if !defined(_WIN32)
    char buf[PATH_MAX];
    if (::realpath(p.c_str(), buf) == nullptr) return false;
    out = buf;
    return true;
#else
    std::error_code ec;
    const std::filesystem::path c = std::filesystem::canonical(std::filesystem::u8path(p), ec);
    if (ec) return false;
    out = ssh_copy_win_norm(c.u8string());
    return !out.empty();
#endif
}

// Whether climbing above `p` would leave the volume it names: a filesystem root, a drive root, or a UNC share root
// (//srv/share), whose parent is no place to resolve a missing tree from.
bool ssh_copy_is_volume_root(const std::string& p) {
    if (p.empty() || p == "/") return true;
    if (p.size() <= 3 && p.size() >= 2 && p[1] == ':') return true;
#if defined(_WIN32)
    if (p.rfind("//", 0) == 0) {
        const std::size_t srv_end = p.find('/', 2);
        if (srv_end == std::string::npos) return true;
        return p.find('/', srv_end + 1) == std::string::npos;
    }
#endif
    return false;
}

}  // namespace

std::string ssh_copy_fence_canon(const std::string& path) {
#if defined(_WIN32)
    const std::string given = ssh_copy_win_norm(path);
#else
    std::string given = path;
    while (given.size() > 1 && given.back() == '/') given.pop_back();
#endif
    if (given.empty()) return {};
    // Climb to the deepest ancestor that exists, keeping the names below it.
    std::vector<std::string> missing;  // deepest first
    std::string cur = given;
    std::string base;
    for (;;) {
        if (ssh_copy_canon_existing_any(cur, base)) break;
        base.clear();
        if (ssh_copy_is_volume_root(cur)) break;
        const std::size_t slash = cur.find_last_of('/');
        if (slash == std::string::npos) break;
        std::string parent = cur.substr(0, slash);
        if (parent.empty() || (parent.size() == 2 && parent[1] == ':')) parent += '/';
        missing.push_back(cur.substr(slash + 1));
        cur = std::move(parent);
    }
    std::string out;
    if (base.empty()) {
        out = given;  // nothing of it exists: fenced as given
    } else {
        out = base;
        for (auto it = missing.rbegin(); it != missing.rend(); ++it) {
            const std::string& comp = *it;
            if (comp.empty() || comp == ".") continue;
            if (comp == "..") {
                const std::size_t slash = out.find_last_of('/');
                if (slash != std::string::npos && !ssh_copy_is_volume_root(out)) {
                    out.erase(slash == 0 || (slash == 2 && out[1] == ':') ? slash + 1 : slash);
                }
                continue;
            }
            if (out.back() != '/') out += '/';
            out += comp;
        }
    }
#if defined(_WIN32)
    out = ssh_copy_win_norm(out);
#else
    while (out.size() > 1 && out.back() == '/') out.pop_back();
#endif
    return to_lower(out);
}

namespace {

// A copy root must be a concrete project or work dir: never a filesystem root, a home dir or the dir of homes, a
// system tree, a credential dir or .nexus itself (an AI's work dir below .nexus is fine).
bool ssh_copy_root_too_broad(std::string_view canon) {
    std::string low = to_lower(canon);
    while (low.size() > 1 && low.back() == '/') low.pop_back();
    if (low.empty() || low == "/") return true;
    if (low.size() <= 3 && low.size() >= 2 && low[1] == ':') return true;  // "c:" or "c:/"
    for (const char* comp : {".ssh", ".gnupg", ".aws", ".kube", ".git"}) {
        if (has_path_component(low, comp)) return true;
    }
    const std::size_t last = low.find_last_of('/');
    const std::string_view leaf = std::string_view(low).substr(last == std::string::npos ? 0 : last + 1);
    if (wall::is_nexus_dir_name(leaf) || leaf == "vault") return true;
    for (const char* t : {"/etc", "/private/etc", "/usr", "/bin", "/sbin", "/system", "/library", "/root", "/proc",
                          "/sys", "/dev", "/boot"}) {
        if (under_dir_prefix(low, t)) return true;
    }
    for (const char* t : {"/users", "/home", "/var", "/private", "/private/var", "/tmp", "/private/tmp", "/volumes"}) {
        if (low == t) return true;
    }
    // A bare home dir (/Users/<x>, /home/<x>, C:/Users/<x>), or a Windows system tree.
    std::string_view rest = low;
    if (rest.size() >= 2 && rest[1] == ':') rest.remove_prefix(2);
    for (std::string_view prefix : {std::string_view("/users/"), std::string_view("/home/")}) {
        if (rest.rfind(prefix, 0) == 0) {
            const std::string_view tail = rest.substr(prefix.size());
            if (tail.empty() || tail.find('/') == std::string_view::npos) return true;
        }
    }
    if (rest == "/users" || under_dir_prefix(rest, "/windows") || under_dir_prefix(rest, "/programdata")) return true;
    return false;
}

// The deny floor below a copy root, every component (not just the first match), compared without case.
bool ssh_copy_rel_forbidden(std::string_view rel) {
    std::vector<std::string> comps;
    std::size_t pos = 0;
    while (pos <= rel.size()) {
        const std::size_t sep = rel.find_first_of("/\\", pos);
        comps.push_back(to_lower(rel.substr(pos, sep == std::string_view::npos ? std::string_view::npos : sep - pos)));
        if (sep == std::string_view::npos) break;
        pos = sep + 1;
    }
    for (std::size_t i = 0; i < comps.size(); ++i) {
        const std::string& c = comps[i];
        if (c.empty() || c == "." || c == "..") return true;
        if (c == ".git" || c == ".claude" || c == ".mcp.json" || c == ".ssh" || c == ".gnupg" || c == ".aws" || c == ".kube" ||
            wall::is_nexus_dir_name(c) || c == "vault") {
            return true;
        }
        if (c == ".config" && i + 1 < comps.size() && (comps[i + 1] == "nova-bus" || comps[i + 1] == "nova-secrets")) {
            return true;
        }
    }
    return false;
}

#if !defined(_WIN32)
// SshCopyRoot::no_link: `canon` is the directory `path` names itself, in the folder it is in, and this login's.
bool ssh_copy_root_is_itself(const std::string& path, const std::string& canon) {
    std::string p = path;
    while (p.size() > 1 && p.back() == '/') p.pop_back();
    const std::size_t cut = p.rfind('/');
    char up[PATH_MAX];
    struct stat st {};
    return cut != std::string::npos && cut != 0 && ::realpath(p.substr(0, cut).c_str(), up) != nullptr &&
           std::string(up) + p.substr(cut) == canon && ::stat(canon.c_str(), &st) == 0 && st.st_uid == ::geteuid();
}
#endif

// Picks the most specific canonical root holding canon_target and fills out; refuses the root itself as a target.
bool ssh_copy_place(const std::string& canon_target, const std::vector<std::string>& canon_roots, bool fold_case,
                    SshCopyLocalTarget& out, std::string& why) {
    const std::string cmp_target = fold_case ? to_lower(canon_target) : canon_target;
    const std::string* best = nullptr;
    for (const std::string& cr : canon_roots) {
        const std::string cmp_root = fold_case ? to_lower(cr) : cr;
        if (under_dir_prefix(cmp_target, cmp_root) && (best == nullptr || cr.size() > best->size())) best = &cr;
    }
    if (best == nullptr) {
        why = "SEC REFUSED: nexus_ssh copy local path escapes allowed_workspace_roots";
        return false;
    }
    std::string root = *best;
    while (root.size() > 1 && root.back() == '/') root.pop_back();
    if (canon_target.size() <= root.size() + 1) {
        why = "SEC REFUSED: nexus_ssh copy local path must name a file below its workspace root";
        return false;
    }
    std::string rel = canon_target.substr(root.size() + 1);
    for (char& c : rel) if (c == '\\') c = '/';
    if (ssh_copy_rel_forbidden(rel)) {
        why = "SEC REFUSED: nexus_ssh copy path violates workspace confinement floor";
        return false;
    }
    out.root = std::move(root);
    out.rel = std::move(rel);
    out.resolved = canon_target;
    return true;
}

// A root is fenced off when it overlaps a protected tree (either contains the other), compared by canonical path and
// without case; the only pass is a root inside the exempt dir, where the exempt dir itself lies inside that tree.
bool ssh_copy_root_fenced(const std::string& canon_root, const SshCopyFence& fence) {
#if defined(_WIN32)
    std::string r = to_lower(ssh_copy_win_norm(canon_root));
#else
    std::string r = canon_root;
    while (r.size() > 1 && r.back() == '/') r.pop_back();
    r = to_lower(r);
#endif
    const std::string e = fence.exempt.empty() ? std::string() : ssh_copy_fence_canon(fence.exempt);
    const std::string t = fence.exempt_temp.empty() ? std::string() : ssh_copy_fence_canon(fence.exempt_temp);
    const auto passes = [&r](const std::string& own, const std::string& tree) {
        return !own.empty() && own != tree && under_dir_prefix(own, tree) && under_dir_prefix(r, own);
    };
    for (const std::string& raw : fence.protected_trees) {
        if (raw.empty()) continue;
        const std::string p = ssh_copy_fence_canon(raw);
        if (!under_dir_prefix(r, p) && !under_dir_prefix(p, r)) continue;
        if (passes(e, p) || passes(t, p)) continue;
        if (std::any_of(fence.exempt_harness_temps.begin(), fence.exempt_harness_temps.end(),
                        [&](const std::string& own) { return passes(ssh_copy_fence_canon(own), p); })) {
            continue;
        }
        return true;
    }
    return false;
}

// A caller's own root must canonicalise to a dir named exactly the caller (same bytes, same case): "emma." that
// Windows resolves to emma's dir, or "Emma" that a case-insensitive volume resolves to it, is no root. Roots that are
// not a caller's own (own_name empty) pass.
bool ssh_copy_own_leaf_matches(std::string_view canon_root, const std::string& own_name) {
    if (own_name.empty()) return true;
    std::string_view r = canon_root;
    while (r.size() > 1 && (r.back() == '/' || r.back() == '\\')) r.remove_suffix(1);
    const std::size_t sep = r.find_last_of("/\\");
    const std::string_view leaf = sep == std::string_view::npos ? r : r.substr(sep + 1);
    return leaf == own_name;
}

}  // namespace

std::vector<SshCopyRoot> ssh_copy_roots_for(const BrokerDirectory& dir, const CallerContext& caller) {
    std::vector<SshCopyRoot> roots;
    if (!dir.ai_work_root_base.empty() && valid_ai_token(caller.ai_name) && caller.ai_name != "." &&
        caller.ai_name.find("..") == std::string::npos) {
        std::string base = dir.ai_work_root_base;
        while (base.size() > 1 && (base.back() == '/' || base.back() == '\\')) base.pop_back();
        const std::string own = base + "/" + caller.ai_name;
        std::string works = dir.resolve_ai_project_dir ? dir.resolve_ai_project_dir(caller) : std::string();
        while (works.size() > 1 && works.back() == '/') works.pop_back();
        if (!works.empty() && works != own) roots.push_back(SshCopyRoot{works, true, true});
        roots.push_back(SshCopyRoot{own, true, true, caller.ai_name});
        if (std::string temp = dir.resolve_ai_temp_dir ? dir.resolve_ai_temp_dir(caller) : std::string(); !temp.empty()) {
            roots.push_back(SshCopyRoot{std::move(temp), true, true, caller.ai_name});
        }
        for (std::string& temp : dir.resolve_harness_temp_dirs ? dir.resolve_harness_temp_dirs(caller) : std::vector<std::string>{}) {
            roots.push_back(SshCopyRoot{std::move(temp), true, true});
            roots.back().no_link = true;
        }
    }
    for (const std::string& r : dir.allowed_workspace_roots) {
        if (!r.empty()) roots.push_back(SshCopyRoot{r, true, false});
    }
    return roots;
}

SshCopyFence ssh_copy_fence_for(const BrokerDirectory& dir, const CallerContext& caller) {
    SshCopyFence f;
    f.protected_trees = dir.protected_trees;
    if (dir.resolve_ai_kept_out) f.kept_out = dir.resolve_ai_kept_out(caller);
    // The caller's own places, by its name: the server's work dir for it, then its temporary directory.
    for (const SshCopyRoot& r : ssh_copy_roots_for(dir, caller)) {
        if (r.no_link) {
#if !defined(_WIN32)
            char real[PATH_MAX];
            if (::realpath(r.path.c_str(), real) == nullptr || !ssh_copy_root_is_itself(r.path, real)) continue;
#endif
            f.exempt_harness_temps.push_back(r.path);
        }
        if (r.own_name != caller.ai_name) continue;
        (f.exempt.empty() ? f.exempt : f.exempt_temp) = r.path;
    }
    return f;
}

static bool find_ssh_copy_local_path(const std::string& raw_path, bool is_copy_to, const std::vector<SshCopyRoot>& roots,
                                     SshCopyLocalTarget& out, std::string& why, const SshCopyFence& fence,
                                     std::string_view remote);

bool validate_ssh_copy_local_path(const std::string& raw_path, bool is_copy_to, const std::vector<SshCopyRoot>& roots,
                                  SshCopyLocalTarget& out, std::string& why, const SshCopyFence& fence,
                                  std::string_view remote) {
    if (!find_ssh_copy_local_path(raw_path, is_copy_to, roots, out, why, fence, remote)) return false;
    const std::string at = ssh_copy_fence_canon(out.resolved);
    const std::string root = ssh_copy_fence_canon(out.root);
    for (const std::string& kept : fence.kept_out) {
        // One that holds the whole root (the server's own directory, with the AI's work directory in it) is what the wall
        // makes that exception to; the fence above has judged it.
        const std::string k = kept.empty() ? std::string() : ssh_copy_fence_canon(kept);
        if (k.empty() || !under_dir_prefix(k, root) || !under_dir_prefix(at, k)) continue;
        out = SshCopyLocalTarget{};
        why = "SEC REFUSED: this AI's wall keeps it out of that place";
        return false;
    }
    return true;
}

static bool find_ssh_copy_local_path(const std::string& raw_path, bool is_copy_to, const std::vector<SshCopyRoot>& roots,
                                     SshCopyLocalTarget& out, std::string& why, const SshCopyFence& fence,
                                     std::string_view remote) {
    why.clear();
    out = SshCopyLocalTarget{};
    // Only the roots that grant this copy's access take part: a read-only root is never a copy_from destination.
    std::vector<std::string> allowed_roots;
    for (const SshCopyRoot& r : roots) {
        allowed_roots.push_back((is_copy_to ? r.read : r.write) ? r.path : std::string());
    }
    if (std::all_of(allowed_roots.begin(), allowed_roots.end(), [](const std::string& r) { return r.empty(); })) {
        why = "SEC REFUSED: no nexus_ssh copy root grants this access (copy_from writes only the caller's own "
              "work dir)";
        return false;
    }
    if (raw_path.empty() || raw_path.front() == '-' || raw_path.find('\0') != std::string::npos) {
        why = "SEC REFUSED: invalid local path for nexus_ssh copy";
        return false;
    }
    for (const unsigned char c : raw_path) {
        if (c < 0x20u || c == 0x7Fu) {
            why = "SEC REFUSED: control character in local path for nexus_ssh copy";
            return false;
        }
    }
    if (has_path_component(raw_path, "..") || has_path_component(raw_path, ".git")) {
        why = "SEC REFUSED: '..' and '.git' forbidden in nexus_ssh copy local path";
        return false;
    }

#if !defined(_WIN32)
    // Roots keep their order (the caller's own first) and stay aligned with allowed_roots: a relative path lands in
    // the first configured root or is refused, never in whichever root happens to exist.
    std::vector<std::string> canon_roots;
    std::string first_root;
    for (std::size_t i = 0; i < allowed_roots.size(); ++i) {
        const std::string& r = allowed_roots[i];
        if (r.empty()) continue;
        char rbuf[PATH_MAX];
        if (::realpath(r.c_str(), rbuf) == nullptr) continue;
        struct stat rst {};
        if (::stat(rbuf, &rst) != 0 || !S_ISDIR(rst.st_mode) || ssh_copy_root_too_broad(rbuf) ||
            ssh_copy_root_fenced(rbuf, fence) || !ssh_copy_own_leaf_matches(rbuf, roots[i].own_name) ||
            (roots[i].no_link && !ssh_copy_root_is_itself(r, rbuf))) {
            continue;
        }
        if (i == 0) first_root = rbuf;
        canon_roots.emplace_back(rbuf);
    }
    if (canon_roots.empty()) {
        why = "SEC REFUSED: no valid canonical allowed_workspace_roots for nexus_ssh copy";
        return false;
    }
    if (raw_path.front() != '/' && first_root.empty()) {
        why = "SEC REFUSED: relative nexus_ssh copy path but the caller's own workspace root is unavailable";
        return false;
    }
    std::string candidate = (raw_path.front() == '/') ? raw_path : (first_root + "/" + raw_path);
    // v1 target_folder (broker_tools.py:684-705): a folder takes the file under the remote file's own name.
    struct stat dir_st {};
    if (!is_copy_to && !remote.empty() &&
        (candidate.back() == '/' || (::stat(candidate.c_str(), &dir_st) == 0 && S_ISDIR(dir_st.st_mode)))) {
        while (!remote.empty() && remote.back() == '/') remote.remove_suffix(1);
        const std::size_t cut = remote.rfind('/');
        const std::string_view name = cut == std::string_view::npos ? remote : remote.substr(cut + 1);
        const bool plain = std::all_of(name.begin(), name.end(), [](unsigned char c) { return c >= 0x20u && c != 0x7Fu; });
        if (name.empty() || name == "." || name == ".." || name == "~" || !plain) {
            why = "The remote path names no file: give the file's name in path.";
            return false;
        }
        while (!candidate.empty() && candidate.back() == '/') candidate.pop_back();
        candidate += "/" + std::string(name);
    }

    std::string canon_target;
    if (is_copy_to) {
        char tbuf[PATH_MAX];
        if (::realpath(candidate.c_str(), tbuf) == nullptr) {
            why = "SEC REFUSED: copy_to source path does not exist or cannot be canonicalized";
            return false;
        }
        canon_target = tbuf;
    } else {
        struct stat lst {};
        if (::lstat(candidate.c_str(), &lst) == 0 && S_ISLNK(lst.st_mode)) {
            why = "SEC REFUSED: copy_from destination cannot overwrite a symlink";
            return false;
        }
        const std::size_t slash = candidate.rfind('/');
        if (slash == std::string::npos || slash + 1 >= candidate.size()) {
            why = "SEC REFUSED: copy_from destination must name a file inside an allowed workspace";
            return false;
        }
        std::string parent = (slash == 0) ? "/" : candidate.substr(0, slash);
        const std::string fname = candidate.substr(slash + 1);
        if (fname.empty() || fname == "." || fname == ".." || fname == "~" || fname == ".git") {
            why = "SEC REFUSED: invalid copy_from destination filename";
            return false;
        }
        // The deepest folder on the way that is there; what is below it is made when the file is (v1 _deepest_folder,
        // broker_tools.py:732-751). A name that is there and leads nowhere (a link to nothing) is not one to make.
        char pbuf[PATH_MAX];
        std::string missing;
        while (::realpath(parent.c_str(), pbuf) == nullptr) {
            const bool gone = errno == ENOENT;
            struct stat there {};
            const std::size_t up = parent.rfind('/');
            if (!gone || up == std::string::npos || up + 1 > parent.size() || ::lstat(parent.c_str(), &there) == 0) {
                why = "SEC REFUSED: the folder of the copy_from destination cannot be made: something on its way is not a "
                      "folder";
                return false;
            }
            const std::string name = parent.substr(up + 1);
            if (name == "~") {  // no shell reads this path: a folder of that name is not what was meant
                why = "SEC REFUSED: '~' names no folder in a copy_from destination: give the path from your work directory, "
                      "or the whole path";
                return false;
            }
            if (!name.empty() && name != ".") missing = "/" + name + missing;
            parent = up == 0 ? "/" : parent.substr(0, up);
        }
        struct stat pst {};
        if (::stat(pbuf, &pst) != 0 || !S_ISDIR(pst.st_mode)) {
            why = "SEC REFUSED: copy_from destination parent is not a directory";
            return false;
        }
        canon_target = (std::string(pbuf) == "/" ? std::string() : std::string(pbuf)) + missing + "/" + fname;
    }
    return ssh_copy_place(canon_target, canon_roots, false, out, why);
#else
    auto norm_win = [](std::string p) -> std::string { return ssh_copy_win_norm(std::move(p)); };
    auto to_wide = [](const std::string& u8) -> std::wstring {
        if (u8.empty()) return {};
        const int n = MultiByteToWideChar(CP_UTF8, 0, u8.data(), static_cast<int>(u8.size()), nullptr, 0);
        if (n <= 0) return {};
        std::wstring w(static_cast<std::size_t>(n), L'\0');
        MultiByteToWideChar(CP_UTF8, 0, u8.data(), static_cast<int>(u8.size()), w.data(), n);
        return w;
    };
    auto to_utf8 = [](const std::wstring& w) -> std::string {
        if (w.empty()) return {};
        const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
        if (n <= 0) return {};
        std::string u8(static_cast<std::size_t>(n), '\0');
        WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), u8.data(), n, nullptr, nullptr);
        return u8;
    };
    auto canon_existing = [&](const std::string& p, bool require_dir, std::string& out_c) -> bool {
        const std::wstring wp = to_wide(p);
        if (wp.empty()) return false;
        const DWORD attr = GetFileAttributesW(wp.c_str());
        if (attr == INVALID_FILE_ATTRIBUTES) return false;
        if ((attr & FILE_ATTRIBUTE_REPARSE_POINT) != 0) return false;
        if (require_dir && (attr & FILE_ATTRIBUTE_DIRECTORY) == 0) return false;
        HANDLE h = CreateFileW(wp.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                               nullptr, OPEN_EXISTING,
                               FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
        if (h == INVALID_HANDLE_VALUE) return false;
        wchar_t buf[32768];
        const DWORD len = GetFinalPathNameByHandleW(h, buf, static_cast<DWORD>(std::size(buf)), FILE_NAME_NORMALIZED);
        CloseHandle(h);
        if (len == 0 || len >= std::size(buf)) return false;
        out_c = norm_win(to_utf8(std::wstring(buf, len)));
        return !out_c.empty();
    };

    std::vector<std::string> canon_roots;
    std::string first_root;
    for (std::size_t i = 0; i < allowed_roots.size(); ++i) {
        const std::string& r = allowed_roots[i];
        std::string cr;
        if (r.empty() || !canon_existing(r, true, cr) || ssh_copy_root_too_broad(cr) ||
            ssh_copy_root_fenced(cr, fence) || !ssh_copy_own_leaf_matches(cr, roots[i].own_name)) {
            continue;
        }
        if (i == 0) first_root = cr;
        canon_roots.push_back(std::move(cr));
    }
    if (canon_roots.empty()) {
        why = "SEC REFUSED: no valid canonical allowed_workspace_roots for nexus_ssh copy";
        return false;
    }
    const std::string norm_raw = norm_win(raw_path);
    const bool is_abs = (norm_raw.size() >= 2 && norm_raw[1] == ':') || norm_raw.rfind("//", 0) == 0;
    if (!is_abs && first_root.empty()) {
        why = "SEC REFUSED: relative nexus_ssh copy path but the caller's own workspace root is unavailable";
        return false;
    }
    const std::string candidate = is_abs ? norm_raw : (first_root + "/" + norm_raw);

    std::string canon_target;
    if (is_copy_to) {
        if (!canon_existing(candidate, false, canon_target)) {
            why = "SEC REFUSED: copy_to source path does not exist, is a reparse point, or cannot be canonicalized";
            return false;
        }
    } else {
        const std::wstring wc = to_wide(candidate);
        const DWORD attr = wc.empty() ? INVALID_FILE_ATTRIBUTES : GetFileAttributesW(wc.c_str());
        if (attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
            why = "SEC REFUSED: copy_from destination cannot overwrite a symlink or reparse point";
            return false;
        }
        const std::size_t slash = candidate.rfind('/');
        if (slash == std::string::npos || slash + 1 >= candidate.size()) {
            why = "SEC REFUSED: copy_from destination must name a file inside an allowed workspace";
            return false;
        }
        const std::string parent = candidate.substr(0, slash);
        const std::string fname = candidate.substr(slash + 1);
        if (fname.empty() || fname == "." || fname == ".." || fname == ".git" ||
            fname.find(':') != std::string::npos) {
            why = "SEC REFUSED: invalid copy_from destination filename";
            return false;
        }
        std::string canon_parent;
        if (!canon_existing(parent, true, canon_parent)) {
            why = "SEC REFUSED: copy_from destination parent directory does not exist or is a reparse point";
            return false;
        }
        canon_target = canon_parent + "/" + fname;
    }
    return ssh_copy_place(canon_target, canon_roots, true, out, why);
#endif
}

bool validate_secrets_exec_target(const std::string& program, const std::string& cwd,
                                  const std::vector<std::string>& own_dirs, std::string& out_cwd, std::string& why) {
    namespace fs = std::filesystem;
    why.clear();
    out_cwd.clear();
    std::error_code ec;
    if (program.empty()) { why = "SEC REFUSED: invalid program path for nexus_secrets exec"; return false; }
    for (const unsigned char c : program) {
        if (c < 0x20u || c == 0x7Fu) { why = "SEC REFUSED: control character in program path"; return false; }
    }
    if (has_path_component(program, "..")) {
        why = "SEC REFUSED: path traversal '..' forbidden in nexus_secrets exec program";
        return false;
    }
    const fs::path real_program = fs::canonical(program, ec);
    if (is_forbidden_exec_basename(base_program_name(program)) ||
        (!ec && is_forbidden_exec_basename(base_program_name(real_program.generic_string())))) {
        why = "SEC REFUSED: executing privilege-escalation or broker binary '" + program + "' is forbidden";
        return false;
    }
    const fs::file_status mode = fs::status(program, ec);
    if (!ec && (mode.permissions() & (fs::perms::set_uid | fs::perms::set_gid)) != fs::perms::none) {
        why = "SEC REFUSED: setuid/setgid executable '" + program + "' is forbidden in nexus_secrets exec";
        return false;
    }

    if (cwd.empty()) return true;
    if (cwd.find('\0') != std::string::npos || !fs::path(cwd).is_absolute() || !fs::is_directory(cwd, ec)) {
        why = "SECRETS EXEC REFUSED reason=other: the working directory \"" + cwd + "\" is not an absolute directory";
        return false;
    }
    const std::string real_cwd = has_path_component(cwd, "..") ? std::string() : fs::canonical(cwd, ec).generic_string();
    if (ec || real_cwd.empty()) {
        why = "SEC REFUSED: invalid or traversal cwd '" + cwd + "'";
        return false;
    }
    bool own = false;
    for (const std::string& dir : own_dirs) {
        if (dir.empty()) continue;
        const std::string real_dir = fs::canonical(dir, ec).generic_string();
        if (ec || real_dir == "/" || !under_dir_prefix(real_cwd, real_dir)) continue;
        // Where it lies is no matter; a credential directory inside it still is (it may be the login's home).
        own = own || !is_forbidden_cwd_tree("/own" + real_cwd.substr(real_dir.size()));
    }
    if (!own && is_forbidden_cwd_tree(real_cwd)) {
        why = "SEC REFUSED: nexus_secrets exec cwd '" + real_cwd + "' is a system or credential directory";
        return false;
    }
    out_cwd = real_cwd;
    return true;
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

std::string select_ssh_key_algorithms(std::string_view preferred, const std::set<std::string>& supported) {
    std::string out;
    std::size_t pos = 0;
    while (pos < preferred.size()) {
        const std::size_t comma = preferred.find(',', pos);
        const std::string_view tok =
            (comma == std::string_view::npos) ? preferred.substr(pos) : preferred.substr(pos, comma - pos);
        if (!tok.empty() && supported.count(std::string(tok)) > 0) {
            if (!out.empty()) out.push_back(',');
            out.append(tok.data(), tok.size());
        }
        if (comma == std::string_view::npos) break;
        pos = comma + 1;
    }
    return out.empty() ? std::string(kFallbackSshHostKeys) : out;
}

namespace {

bool valid_key_alg_option(const std::vector<std::string>& argv, std::string_view prefix) {
    std::set<std::string> allowed;
    const std::string_view pref(kPqSshHostKeys);
    std::size_t pos = 0;
    while (pos < pref.size()) {
        const std::size_t comma = pref.find(',', pos);
        const std::string_view tok =
            (comma == std::string_view::npos) ? pref.substr(pos) : pref.substr(pos, comma - pos);
        if (!tok.empty()) allowed.emplace(tok);
        if (comma == std::string_view::npos) break;
        pos = comma + 1;
    }
    for (const auto& a : argv) {
        if (a.size() <= prefix.size() || std::string_view(a.data(), prefix.size()) != prefix) continue;
        const std::string_view val(a.data() + prefix.size(), a.size() - prefix.size());
        bool saw_any = false, saw_ed25519 = false;
        std::size_t vp = 0;
        while (vp < val.size()) {
            const std::size_t c = val.find(',', vp);
            const std::string_view t = (c == std::string_view::npos) ? val.substr(vp) : val.substr(vp, c - vp);
            if (t.empty() || allowed.count(std::string(t)) == 0) return false;
            saw_any = true;
            if (t == "ssh-ed25519") saw_ed25519 = true;
            if (c == std::string_view::npos) break;
            vp = c + 1;
        }
        if (saw_any && saw_ed25519) return true;
    }
    return false;
}

}  // namespace

bool verify_pq_ssh_argv(const std::vector<std::string>& argv, std::string& why) {
    why.clear();
    // IdentityFile=none, or the broker run's own key file (row 1.12 part 5: the token the walled runner fills), and then
    // never an agent.
    const bool key_ok = has_option(argv, "IdentityFile=none") ||
                        (has_option(argv, std::string("IdentityFile=") + kBrokerKeyFileToken) &&
                         has_option(argv, "IdentityAgent=none"));
    if (!has_option(argv, "/dev/null") || !has_option(argv, "IdentitiesOnly=yes") || !key_ok || !has_option(argv, "BatchMode=yes") ||
        !has_option(argv, "StrictHostKeyChecking=yes") || !has_option(argv, "ForwardAgent=no") ||
        !has_option(argv, "ClearAllForwardings=yes")) {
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
    if (!valid_key_alg_option(argv, "HostKeyAlgorithms=") ||
        !valid_key_alg_option(argv, "PubkeyAcceptedAlgorithms=")) {
        why = "PQ-SSH refused: missing validated SSH key algorithm constraints";
        return false;
    }
    return true;
}

bool holds_mas_domain(const CallerContext& caller, std::string_view mas_owner) {
    return !mas_owner.empty() && to_lower(caller.owner) == to_lower(mas_owner) &&
           caller.access_domain() == AccessDomain::mas_bandwidth;
}

bool resolve_ssh_keys(const CallerContext& caller, std::string_view mas_owner, std::vector<std::string>& out_keys,
                      std::string& why) {
    out_keys.clear();
    why.clear();
    if (!caller.is_valid()) { why = "CREDENTIAL REFUSED: invalid server caller identity"; return false; }
    const std::string tag = upper_secret_ai(caller.ai_name);
    out_keys.push_back("ID_" + tag);
    if (holds_mas_domain(caller, mas_owner)) {
        out_keys.push_back("ID_" + tag + "_MAS");
    }
    return true;
}

namespace {

bool is_valid_gh_slug(std::string_view s) {
    if (s.empty() || s == "." || s == "..") return false;
    for (unsigned char c : s) {
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
              c == '.' || c == '_' || c == '-')) {
            return false;
        }
    }
    return true;
}

bool parse_strict_repo_flag(std::string_view raw, std::string& out_repo) {
    out_repo.clear();
    std::string s(raw);
    const std::string low = to_lower(s);
    if (low.rfind("https://github.com/", 0) == 0) {
        s.erase(0, 19);
    } else if (low.rfind("github.com/", 0) == 0) {
        s.erase(0, 11);
    } else if (s.find("://") != std::string::npos) {
        return false;
    }
    if (s.empty() || s.front() == '/' || s.find_first_of("?#") != std::string::npos) return false;
    const std::size_t slash = s.find('/');
    if (slash == std::string::npos || s.find('/', slash + 1) != std::string::npos) return false;
    std::string owner = s.substr(0, slash);
    std::string repo = s.substr(slash + 1);
    if (repo.size() > 4 && to_lower(repo.substr(repo.size() - 4)) == ".git") repo.erase(repo.size() - 4);
    if (!is_valid_gh_slug(owner) || !is_valid_gh_slug(repo)) return false;
    out_repo = owner + "/" + repo;
    return true;
}

bool extract_github_url_repo(std::string_view arg, std::string& out_repo, std::string& err_out) {
    out_repo.clear();
    const std::string low = to_lower(arg);
    std::size_t off = std::string::npos;
    if (low.rfind("https://github.com/", 0) == 0) {
        off = 19;
    } else if (low.rfind("github.com/", 0) == 0) {
        off = 11;
    } else if (low.rfind("https://", 0) == 0 || low.rfind("http://", 0) == 0 || arg.rfind("//", 0) == 0) {
        err_out = "SEC-02 REFUSED: non-github.com URL argument is not allowed";
        return false;
    } else {
        return true;
    }
    std::string rest(arg.substr(off));
    const std::size_t q = rest.find_first_of("?#");
    if (q != std::string::npos) rest.erase(q);
    const std::size_t s1 = rest.find('/');
    if (s1 == std::string::npos || s1 == 0) {
        err_out = "SEC-02 REFUSED: malformed github.com URL argument";
        return false;
    }
    const std::size_t s2 = rest.find('/', s1 + 1);
    std::string owner = rest.substr(0, s1);
    std::string repo = (s2 == std::string::npos) ? rest.substr(s1 + 1) : rest.substr(s1 + 1, s2 - s1 - 1);
    if (repo.size() > 4 && to_lower(repo.substr(repo.size() - 4)) == ".git") repo.erase(repo.size() - 4);
    if (!is_valid_gh_slug(owner) || !is_valid_gh_slug(repo)) {
        err_out = "SEC-02 REFUSED: invalid owner/repo in github.com URL argument";
        return false;
    }
    out_repo = owner + "/" + repo;
    return true;
}

bool record_repo_target(const std::string& norm, std::string& out_repo, std::string& err_out) {
    if (norm.empty()) return true;
    if (out_repo.empty()) {
        out_repo = norm;
        return true;
    }
    // A repository of the owner the call already names whole: the wider one stands.
    const std::string owner = to_lower(norm.substr(0, norm.find('/') + 1));
    if (to_lower(out_repo) == owner + "*") return true;
    if (to_lower(out_repo) != to_lower(norm)) {
        err_out = "SEC-02 REFUSED: conflicting repository targets ('" + out_repo + "' vs '" + norm + "')";
        return false;
    }
    return true;
}

// A whole owner's repositories (gh search --owner, repo list, `user:` and `org:` in a search): "<owner>/*". Beside a named
// repository it may only be that repository's owner, which is what every rule on a read is about.
bool record_owner_target(const std::string& owner, std::string& out_repo, std::string& err_out) {
    if (!is_valid_gh_slug(owner)) {
        err_out = "SEC-02 REFUSED: invalid owner '" + owner + "' (one owner's name)";
        return false;
    }
    if (out_repo.empty()) {
        out_repo = owner + "/*";
        return true;
    }
    if (to_lower(out_repo.substr(0, out_repo.find('/'))) != to_lower(owner)) {
        err_out = "SEC-02 REFUSED: conflicting repository targets ('" + out_repo + "' vs '" + owner + "/*')";
        return false;
    }
    return true;
}

// Text that goes into a GitHub search query. Its own words widen what it reaches: GitHub joins every repo:, user: and org:
// as "any of", and an OR or a group takes words out of their filter. A plain qualifier is a target of the call, its scope;
// one that is negated or stands in quotes may be nothing to GitHub, so it is no scope, and its owner is still one the
// caller must be allowed (`also`).
bool record_search_targets(const std::string& text, std::string& out_repo, std::vector<std::string>& also,
                           std::string& err_out) {
    const std::string low = to_lower(text);
    // Bytes past ASCII are boundaries: GitHub may split at a space this code does not know.
    const auto word_char = [&low](std::size_t i) {
        const unsigned char c = static_cast<unsigned char>(low[i]);
        return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_';
    };
    const auto space = [](char c) { return std::isspace(static_cast<unsigned char>(c)) != 0; };
    // What gh or this broker adds after the words stands on its own: no open quote, and nothing that would take it in.
    if (std::count(low.begin(), low.end(), '"') % 2 != 0) {
        err_out = "SEC-02 REFUSED: a gh search's quotes must close in the same argument";
        return false;
    }
    if (low.find('\\') != std::string::npos) {
        err_out = "SEC-02 REFUSED: a gh search takes no backslash";
        return false;
    }
    std::size_t last = low.size();
    while (last > 0 && space(low[last - 1])) --last;
    if (last > 0 && (low[last - 1] == ':' || low[last - 1] == '-')) {
        err_out = "SEC-02 REFUSED: a gh search does not end in '-' or ':'";
        return false;
    }
    std::set<std::string> others;
    bool quoted = false;
    std::string before;  // the word before
    for (std::size_t i = 0; i < low.size(); ++i) {
        if (low[i] == '"') quoted = !quoted;
        if (low[i] == '(' || low[i] == ')') {
            err_out = "SEC-02 REFUSED: a gh search takes no parentheses";
            return false;
        }
        if (!word_char(i) || (i > 0 && word_char(i - 1))) continue;
        std::size_t end = i;
        while (end < low.size() && word_char(end)) ++end;
        const std::string word = low.substr(i, end - i);
        const std::string prior = std::exchange(before, word);
        if (word == "or") {
            err_out = "SEC-02 REFUSED: a gh search takes no OR; make a call for each";
            return false;
        }
        std::size_t colon = end;
        while (colon < low.size() && space(low[colon])) ++colon;
        if (colon >= low.size() || low[colon] != ':') continue;
        const bool repo = word == "repo" || word == "repository";
        const bool owner = word == "user" || word == "org" || word == "owner" || word == "organization";
        if (word == "enterprise") {
            err_out = "SEC-02 REFUSED: a gh search takes no enterprise:";
            return false;
        }
        if (!repo && !owner) continue;
        std::size_t at = colon + 1;
        while (at < text.size() && (space(text[at]) || text[at] == '"' || text[at] == '\'')) ++at;
        std::size_t stop = at;
        while (stop < text.size() && !space(text[stop]) && text[stop] != '"' && text[stop] != '\'' &&
               static_cast<unsigned char>(text[stop]) < 0x80) {
            ++stop;
        }
        const std::string value = text.substr(at, stop - at);
        const bool plain = (word == "repo" || word == "user" || word == "org") && colon == end && at == colon + 1 &&
                           (i == 0 || space(low[i - 1])) && prior != "not" && !quoted;
        std::string norm = value + "/*";
        if (owner ? !is_valid_gh_slug(value) : !parse_strict_repo_flag(value, norm)) {
            err_out = "SEC-02 REFUSED: invalid " + word + ": '" + value + "' in a gh search (must be " +
                      (owner ? "<owner>)" : "<owner>/<repo>)");
            return false;
        }
        if (!plain) {
            others.insert(to_lower(norm));
        } else if (!(owner ? record_owner_target(value, out_repo, err_out) : record_repo_target(norm, out_repo, err_out))) {
            return false;
        }
    }
    if (before == "not") {
        err_out = "SEC-02 REFUSED: a gh search does not end in NOT";
        return false;
    }
    also.insert(also.end(), others.begin(), others.end());
    return true;
}

// A field's name as gh reads one: a word, then any number of [word] or []. Of another gh makes what it can (`q[` is q).
bool plain_field_name(const std::string& key) {
    std::size_t i = 0;
    const auto word = [&key, &i] {
        const std::size_t from = i;
        while (i < key.size() && (std::isalnum(static_cast<unsigned char>(key[i])) != 0 || key[i] == '_')) ++i;
        return i > from;
    };
    if (!word()) return false;
    while (i < key.size()) {
        if (key[i++] != '[') return false;
        (void)word();
        if (i >= key.size() || key[i++] != ']') return false;
    }
    return true;
}

std::string percent_decoded(const std::string& s) {
    std::string out;
    const auto hex = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        const char l = static_cast<char>(c | 0x20);
        return l >= 'a' && l <= 'f' ? l - 'a' + 10 : -1;
    };
    for (std::size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '%' && i + 2 < s.size() && hex(s[i + 1]) >= 0 && hex(s[i + 2]) >= 0) {
            out.push_back(static_cast<char>(hex(s[i + 1]) * 16 + hex(s[i + 2])));
            i += 2;
        } else {
            out.push_back(s[i] == '+' ? ' ' : s[i]);
        }
    }
    return out;
}

// v1 jq_reads_the_environment: $ENV, or env as a word of its own (not `.environment`, `$envelope` or `.env`).
bool reads_environment(const std::string& expression) {
    const auto word = [](char c) { return std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '_'; };
    for (const std::string_view name : {std::string_view("$ENV"), std::string_view("env")}) {
        for (std::size_t at = expression.find(name); at != std::string::npos; at = expression.find(name, at + 1)) {
            const std::size_t end = at + name.size();
            if (end < expression.size() && word(expression[end])) continue;
            if (name == "env" && at > 0 && (word(expression[at - 1]) || expression[at - 1] == '.' || expression[at - 1] == '$')) continue;
            return true;
        }
    }
    return false;
}

struct GhFlagSpec {
    const char* long_name;
    char short_name;
    bool takes_value;
};

struct GhCmdSpec {
    const char* cmd;
    const char* sub;
    bool writes;
};

bool find_gh_flag(std::string_view cmd0, std::string_view sub, std::string_view long_flag, char short_flag,
                  GhFlagSpec& out) {
    auto scan = [&](const GhFlagSpec* tbl, std::size_t n) -> bool {
        for (std::size_t i = 0; i < n; ++i) {
            if (!long_flag.empty() && tbl[i].long_name != nullptr && long_flag == tbl[i].long_name) {
                out = tbl[i];
                return true;
            }
            if (short_flag != 0 && tbl[i].short_name == short_flag) {
                out = tbl[i];
                return true;
            }
        }
        return false;
    };

    if (cmd0 == "api") {
        static constexpr GhFlagSpec kApiFlags[] = {
            {"--method", 'X', true}, {"--raw-field", 'f', true},
            {"--jq", 'q', true}, {"--template", 't', true}, {"--include", 'i', false},
            {"--paginate", 0, false}, {"--slurp", 0, false}, {"--silent", 0, false}, {"--verbose", 0, false},
        };
        return scan(kApiFlags, sizeof(kApiFlags) / sizeof(kApiFlags[0]));
    }

    static constexpr GhFlagSpec kCommonFlags[] = {
        {"--repo", 'R', true}, {"--json", 0, true}, {"--jq", 'q', true},
        {"--template", 't', true}, {"--limit", 'L', true},
    };
    if (scan(kCommonFlags, sizeof(kCommonFlags) / sizeof(kCommonFlags[0]))) return true;

    // A letter or word that is a switch in one pr command and takes a value in another: read as gh reads it for this
    // one, or the word after a switch would pass unchecked as its value.
    if (cmd0 == "pr" && sub == "review") {
        static constexpr GhFlagSpec kReviewFlags[] = {
            {"--comment", 'c', false}, {"--approve", 'a', false}, {"--request-changes", 'r', false}, {"--body", 'b', true},
        };
        return scan(kReviewFlags, sizeof(kReviewFlags) / sizeof(kReviewFlags[0]));
    }
    if (cmd0 == "pr" && sub == "merge") {
        static constexpr GhFlagSpec kMergeFlags[] = {
            {"--merge", 'm', false}, {"--rebase", 'r', false}, {"--squash", 's', false}, {"--delete-branch", 'd', false},
            {"--auto", 0, false}, {"--disable-auto", 0, false}, {"--admin", 0, false}, {"--body", 'b', true},
            {"--subject", 't', true}, {"--match-head-commit", 0, true},
        };
        return scan(kMergeFlags, sizeof(kMergeFlags) / sizeof(kMergeFlags[0]));
    }
    if (cmd0 == "pr") {
        static constexpr GhFlagSpec kPrFlags[] = {
            {"--state", 's', true}, {"--base", 'B', true}, {"--head", 'H', true}, {"--author", 'A', true},
            {"--assignee", 'a', true}, {"--label", 'l', true}, {"--search", 'S', true}, {"--title", 0, true},
            {"--body", 'b', true}, {"--comment", 0, true}, {"--reviewer", 'r', true}, {"--milestone", 'm', true},
            {"--subject", 0, true}, {"--match-head-commit", 0, true}, {"--add-label", 0, true},
            {"--remove-label", 0, true}, {"--add-reviewer", 0, true}, {"--remove-reviewer", 0, true},
            {"--add-assignee", 0, true}, {"--remove-assignee", 0, true},
            {"--draft", 'd', false}, {"--ready", 0, false}, {"--undo", 0, false}, {"--squash", 0, false},
            {"--merge", 0, false}, {"--rebase", 0, false}, {"--auto", 0, false}, {"--admin", 0, false},
            {"--delete-branch", 0, false}, {"--approve", 0, false}, {"--request-changes", 0, false},
            {"--comments", 'c', false}, {"--required", 0, false}, {"--fail-fast", 0, false},
            {"--watch", 0, false}, {"--name-only", 0, false}, {"--patch", 0, false},
        };
        return scan(kPrFlags, sizeof(kPrFlags) / sizeof(kPrFlags[0]));
    }
    if (cmd0 == "issue") {
        static constexpr GhFlagSpec kIssueFlags[] = {
            {"--state", 's', true}, {"--author", 'A', true}, {"--assignee", 'a', true}, {"--label", 'l', true},
            {"--milestone", 'm', true}, {"--search", 'S', true}, {"--title", 0, true}, {"--body", 'b', true},
            {"--comment", 0, true}, {"--reason", 'r', true}, {"--add-label", 0, true}, {"--remove-label", 0, true},
            {"--add-assignee", 0, true}, {"--remove-assignee", 0, true}, {"--comments", 'c', false},
        };
        return scan(kIssueFlags, sizeof(kIssueFlags) / sizeof(kIssueFlags[0]));
    }
    if (cmd0 == "run") {
        static constexpr GhFlagSpec kRunFlags[] = {
            {"--branch", 'b', true}, {"--workflow", 0, true}, {"--commit", 'c', true}, {"--event", 0, true},
            {"--status", 's', true}, {"--user", 'u', true}, {"--job", 'j', true},
            {"--log", 0, false}, {"--log-failed", 0, false}, {"--verbose", 'v', false},
            {"--exit-status", 0, false}, {"--failed", 0, false}, {"--debug", 'd', false},
        };
        return scan(kRunFlags, sizeof(kRunFlags) / sizeof(kRunFlags[0]));
    }
    if (cmd0 == "workflow") {
        static constexpr GhFlagSpec kWfFlags[] = {
            {"--ref", 'r', true}, {"--raw-field", 'f', true}, {"--all", 'a', false}, {"--yaml", 'y', false},
        };
        return scan(kWfFlags, sizeof(kWfFlags) / sizeof(kWfFlags[0]));
    }
    if (cmd0 == "release") {
        static constexpr GhFlagSpec kRelFlags[] = {
            {"--exclude-drafts", 0, false}, {"--exclude-pre-releases", 0, false},
        };
        return scan(kRelFlags, sizeof(kRelFlags) / sizeof(kRelFlags[0]));
    }
    if (cmd0 == "repo") {
        static constexpr GhFlagSpec kRepoFlags[] = {
            {"--branch", 'b', true}, {"--visibility", 0, true}, {"--language", 'l', true}, {"--topic", 0, true},
            {"--source", 0, false}, {"--fork", 0, false}, {"--archived", 0, false}, {"--no-archived", 0, false},
        };
        return scan(kRepoFlags, sizeof(kRepoFlags) / sizeof(kRepoFlags[0]));
    }
    if (cmd0 == "label") {
        static constexpr GhFlagSpec kLabelFlags[] = {
            {"--search", 'S', true}, {"--sort", 0, true}, {"--order", 0, true}, {"--name", 'n', true},
            {"--description", 'd', true}, {"--color", 'c', true}, {"--force", 'f', false},
        };
        return scan(kLabelFlags, sizeof(kLabelFlags) / sizeof(kLabelFlags[0]));
    }
    if (cmd0 == "search") {
        static constexpr GhFlagSpec kSearchFlags[] = {
            {"--owner", 0, true}, {"--state", 0, true}, {"--author", 0, true}, {"--assignee", 0, true},
            {"--label", 0, true}, {"--sort", 0, true}, {"--order", 0, true}, {"--match", 0, true},
            {"--language", 0, true}, {"--archived", 0, false}, {"--draft", 0, false}, {"--merged", 0, false},
        };
        return scan(kSearchFlags, sizeof(kSearchFlags) / sizeof(kSearchFlags[0]));
    }
    return false;
}

// Which flags take the next word, by command and subcommand (v1.0.80 broker_tools.py GH_VALUE_LONG, GH_VALUE_SHORT_ALWAYS,
// GH_VALUE_SHORT_CONTEXT, GH_BOOL_SHORT_EXCEPTIONS): the reading must be gh's own, or a --repo that gh takes is a value
// here (`pr merge -m --repo x/y`: -m is a switch there, and the milestone of `pr list -m`).
bool gh_long_takes_value(std::string_view flag, std::string_view cmd, std::string_view sub) {
    static const std::set<std::string_view> all = {
        "--repo", "--jq", "--template", "--body", "--notes", "--raw-field", "--method", "--title", "--base", "--head",
        "--label", "--milestone", "--project", "--reviewer", "--assignee", "--author", "--author-email", "--subject",
        "--match-head-commit", "--reason", "--app", "--limit", "--search", "--state", "--color", "--interval",
        "--add-assignee", "--add-label", "--add-project", "--add-reviewer", "--remove-assignee", "--remove-label",
        "--remove-project", "--remove-reviewer", "--mention", "--branch", "--commit", "--created", "--event", "--status",
        "--user", "--workflow", "--job", "--attempt", "--ref", "--discussion-category", "--notes-start-tag", "--target",
        "--tag", "--order", "--extension", "--filename", "--language", "--match", "--owner", "--size", "--sort", "--topic",
        "--updated", "--visibility", "--author-date", "--author-name", "--committer", "--committer-date",
        "--committer-email", "--committer-name", "--hash", "--parent", "--tree", "--closed", "--commenter",
        "--interactions", "--involves", "--mentions", "--reactions", "--team-mentions", "--checks", "--merged-at",
        "--review", "--review-requested", "--reviewed-by", "--followers", "--forks", "--good-first-issues",
        "--help-wanted-issues", "--include-forks", "--license", "--number-topics", "--stars", "--description", "--name",
        "--key", "--exclude", "--org"};
    if (flag == "--json") return !(cmd == "workflow" && sub == "run");
    if (flag == "--comment") return (cmd == "pr" || cmd == "issue") && (sub == "close" || sub == "reopen");
    if (flag == "--comments") return cmd == "search" && (sub == "issues" || sub == "prs");
    return all.count(flag) != 0;
}

bool gh_short_takes_value(char c, std::string_view cmd, std::string_view sub) {
    const auto at = [cmd, sub](std::string_view want_cmd, std::initializer_list<std::string_view> subs) {
        return cmd == want_cmd && std::find(subs.begin(), subs.end(), sub) != subs.end();
    };
    if (std::string_view("AbBFHjklLnoOqRStTuX").find(c) != std::string_view::npos) return true;
    switch (c) {
        case 'a': return at("pr", {"create", "edit", "list"}) || at("issue", {"create", "edit", "list"}) || at("run", {"view"});
        case 'c':
            return at("pr", {"close", "reopen"}) || at("issue", {"close", "reopen"}) || at("run", {"list"}) ||
                   at("label", {"create", "edit"});
        case 'd': return at("label", {"create", "edit"});
        case 'f': return cmd == "api" || at("workflow", {"run"});
        case 'i': return at("pr", {"checks"}) || at("run", {"watch"});
        case 'm':
        case 's': return !at("pr", {"merge"});
        case 'p': return cmd != "release";
        case 'r': return !at("pr", {"merge", "review"});
        default: return false;
    }
}

// The switches an AI's work needs that the tables above do not name.
bool gh_more_switch(std::string_view flag, std::string_view cmd) {
    static const std::set<std::string_view> all = {"--yes", "--compact", "--all", "--force", "--disable-auto", "--draft",
                                                   "--no-maintainer-edit", "--include-prs", "--locked", "--no-assignee",
                                                   "--no-label", "--no-milestone", "--no-project", "--edit-last",
                                                   "--remove-milestone"};
    static const std::set<std::string_view> release = {"--prerelease", "--generate-notes", "--verify-tag", "--notes-from-tag",
                                                       "--fail-on-no-commits", "--latest", "--clobber"};
    return all.count(flag) != 0 || (cmd == "release" && release.count(flag) != 0);
}

// One flag as gh reads it after `cmd sub`. False: not offered (a file's contents, a browser or editor, another host, or
// not known here).
bool read_gh_flag(std::string_view cmd, std::string_view sub, const std::string& flag, char letter, GhFlagSpec& out) {
    if (cmd == "api") {
        if (flag == "--header" || letter == 'H') {
            out = {"--header", 'H', true};
            return true;
        }
        if (flag == "--cache" || flag == "--preview" || letter == 'p') {
            out = {letter == 'p' ? "--preview" : nullptr, letter, true};
            return true;
        }
        return find_gh_flag(cmd, sub, flag, letter, out);
    }
    if (letter != 0) {
        const bool pr_create = cmd == "pr" && sub == "create";
        if (letter == 'w' || letter == 'e' || letter == 'F' || (letter == 'T' && pr_create)) return false;
        const bool takes = gh_short_takes_value(letter, cmd, sub);
        const char* name = letter == 'R' ? "--repo" : letter == 'S' ? "--search" : letter == 'q' ? "--jq"
                         : letter == 'H' && cmd == "pr" ? "--head"
                         : letter == 't' && cmd != "release" && sub != "create" && sub != "edit" && sub != "merge" && sub != "revert" ? "--template"
                         : letter == 'o' && cmd == "status" ? "--org" : letter == 'f' ? "--raw-field" : nullptr;
        const bool known = find_gh_flag(cmd, sub, {}, letter, out) ||
                           (cmd == "release" && ((sub == "create" && (letter == 'd' || letter == 'p')) || letter == 'y')) ||
                           (letter == 'a' && ((cmd == "run" && sub == "list") || (cmd == "cache" && sub == "delete")));
        if (!known && !takes) return false;
        out = {takes ? name : nullptr, letter, takes};
        return true;
    }
    static const std::set<std::string_view> refused = {"--input", "--body-file", "--field", "--notes-file", "--recover",
                                                       "--attach", "--web", "--editor", "--hostname", "--method"};
    if (refused.count(flag) != 0 || (flag == "--template" && cmd == "pr" && sub == "create")) return false;
    const bool takes = gh_long_takes_value(flag, cmd, sub);
    if (!takes && !find_gh_flag(cmd, sub, flag, 0, out) && !gh_more_switch(flag, cmd)) return false;
    out = {nullptr, 0, takes};
    return true;
}

bool is_allowed_top_cmd(std::string_view cmd0) {
    static constexpr std::array<const char*, 11> kAllowedTop = {
        "pr", "issue", "run", "workflow", "release", "repo", "label", "search", "api", "cache", "status",
    };
    for (const char* c : kAllowedTop) {
        if (cmd0 == c) return true;
    }
    return false;
}

bool lookup_allowed_subcmd(std::string_view cmd0, std::string_view cmd1, bool& out_writes) {
    static constexpr GhCmdSpec kAllowedCmds[] = {
        {"pr", "list", false}, {"pr", "view", false}, {"pr", "status", false}, {"pr", "checks", false},
        {"pr", "diff", false}, {"pr", "create", true}, {"pr", "edit", true}, {"pr", "comment", true},
        {"pr", "review", true}, {"pr", "merge", true}, {"pr", "close", true}, {"pr", "reopen", true},
        {"pr", "ready", true}, {"pr", "update-branch", true}, {"pr", "revert", true},
        {"issue", "list", false}, {"issue", "view", false}, {"issue", "status", false},
        {"issue", "create", true}, {"issue", "edit", true}, {"issue", "comment", true},
        {"issue", "close", true}, {"issue", "reopen", true},
        {"run", "list", false}, {"run", "view", false}, {"run", "watch", false},
        {"run", "rerun", true}, {"run", "cancel", true},
        {"workflow", "list", false}, {"workflow", "view", false},
        {"workflow", "run", true}, {"workflow", "enable", true}, {"workflow", "disable", true},
        {"release", "list", false}, {"release", "view", false},
        {"repo", "list", false}, {"repo", "view", false},
        {"label", "list", false}, {"label", "create", true}, {"label", "edit", true},
        {"pr", "lock", true}, {"pr", "unlock", true},
        {"issue", "delete", true}, {"issue", "lock", true}, {"issue", "unlock", true}, {"issue", "pin", true},
        {"issue", "unpin", true}, {"issue", "transfer", true},
        {"run", "delete", true}, {"label", "delete", true}, {"label", "clone", true},
        {"release", "create", true}, {"release", "edit", true}, {"release", "delete-asset", true},
        {"release", "verify", false}, {"repo", "gitignore", false}, {"repo", "license", false},
        {"cache", "list", false}, {"cache", "delete", true},
        {"search", "issues", false}, {"search", "prs", false}, {"search", "repos", false},
        {"search", "commits", false}, {"search", "code", false},
    };
    for (const auto& e : kAllowedCmds) {
        if (cmd0 == e.cmd && cmd1 == e.sub) {
            out_writes = e.writes;
            return true;
        }
    }
    return false;
}

}  // namespace

std::string github_security_floor(const std::vector<std::string>& args, std::string& out_repo, bool& out_writes,
                                  std::vector<std::string>* out_also) {
    std::vector<std::string> dropped;
    std::vector<std::string>& also = out_also != nullptr ? *out_also : dropped;
    also.clear();
    out_repo.clear();
    out_writes = false;
    if (args.empty()) return "SEC-02 REFUSED: provide gh subcommand arguments";
    if (!args[0].empty() && args[0][0] == '-') {
        return "SEC-02 REFUSED: leading flag before gh subcommand is not allowed";
    }

    const std::string cmd0 = to_lower(args[0]);
    if (!is_allowed_top_cmd(cmd0)) {
        return "SEC-02 REFUSED: gh " + args[0] + " is not in the broker allowlist";
    }

    bool after_double_dash = false;
    std::vector<std::string> positionals;
    positionals.push_back(args[0]);
    std::string repo_err;

    // The subcommand, once it has been read: gh reads a flag after it by its own table.
    const auto subcommand = [&]() { return positionals.size() > 1 ? to_lower(positionals[1]) : std::string(); };
    // Before the subcommand is known, whether a flag takes the next word is not, and a word taken for the subcommand here
    // may be a flag's value to gh (`issue -c view close 5` closes an issue): only --repo, one thing everywhere, may come
    // first. `api` and `status` have no subcommand.
    const bool has_subcommand = cmd0 != "api" && cmd0 != "status";
    std::string api_method;
    std::map<std::string, std::string> api_fields;
    const auto early_flag = [&cmd0](const std::string& flag) {
        return "SEC-02 REFUSED: give the gh " + cmd0 + " subcommand before " + flag;
    };
    auto handle_flag_value = [&](const GhFlagSpec& spec, const std::string& flag, const std::string& val) -> std::string {
        const std::string lname = !flag.empty() ? flag : spec.long_name != nullptr ? std::string(spec.long_name) : std::string();
        if (lname == "--repo") {
            std::string norm;
            if (!parse_strict_repo_flag(val, norm)) {
                return "SEC-02 REFUSED: invalid --repo target '" + val + "' (must be <owner>/<repo>)";
            }
            if (!record_repo_target(norm, out_repo, repo_err)) return repo_err;
            return {};
        }
        if (lname == "--method") {
            const std::string m = to_lower(val);
            if (m == "get" || m == "head" || m == "post" || m == "put" || m == "patch" || m == "delete") {
                api_method = val;
                for (char& c : api_method) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
                return {};
            }
            return "SEC-02 REFUSED: unsupported HTTP method '" + val + "' for gh api";
        }
        if (lname == "--raw-field") {
            const std::size_t eq = val.find('=');
            if (cmd0 == "api") {
                const std::string key = val.substr(0, eq);
                if (!plain_field_name(key)) return "SEC-02 REFUSED: gh api: '" + key + "' is no field's name";
                if (api_fields.count(key) != 0 && key.back() == ']') return {};  // one more of a list
                if (api_fields.count(key) != 0) return "SEC-02 REFUSED: gh api: give " + key + " once";
                api_fields[key] = eq == std::string::npos ? std::string() : val.substr(eq + 1);
            }
            return {};
        }
        if (lname == "--header") {
            // A header may name another method, or another caller.
            if (to_lower(val).rfind("accept:", 0) == 0) return {};
            return "SEC-02 REFUSED: gh api: the header offered is Accept";
        }
        if (cmd0 == "status" && lname == "--org") {
            if (!record_owner_target(val, out_repo, repo_err)) return repo_err;
            return {};
        }
        if (cmd0 == "search" && lname == "--owner") {
            if (!record_owner_target(val, out_repo, repo_err)) return repo_err;
            return {};
        }
        if (lname == "--head" && cmd0 == "pr" && val.find(':') != std::string::npos) {
            const std::string of = val.substr(0, val.find(':'));  // <owner>:<branch>, a fork's
            if (!is_valid_gh_slug(of)) return "SEC-02 REFUSED: invalid --head '" + val + "'";
            also.push_back(of + "/*");
            if (subcommand() != "list") return {};
        }
        // `gh search` and a filtered `pr list` or `issue list` build one search query of their flags' values.
        if (lname != "--json" && lname != "--jq" && lname != "--template" &&
            (cmd0 == "search" || ((cmd0 == "pr" || cmd0 == "issue" || cmd0 == "label") && subcommand() == "list"))) {
            if (!record_search_targets(val, out_repo, also, repo_err)) return repo_err;
            return {};
        }
        if (lname == "--jq" || lname == "--template") {
            if (reads_environment(val)) {
                return "SEC-02 REFUSED: " + lname + " expression cannot inspect env";
            }
            return {};
        }
        return {};
    };

    for (std::size_t i = 1; i < args.size(); ++i) {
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
            GhFlagSpec spec{};
            if (has_subcommand && positionals.size() < 2 && flag != "--repo") return early_flag(flag);
            if (flag == "--latest" && has_eq && cmd0 == "release") continue;
            if (!read_gh_flag(cmd0, subcommand(), flag, 0, spec)) {
                return "SEC-02 REFUSED: flag " + flag + " is not allowed for gh " + cmd0;
            }
            if (!spec.takes_value) {
                if (has_eq && low.substr(eq + 1) != "true" && low.substr(eq + 1) != "false") {
                    return "SEC-02 REFUSED: boolean flag " + flag + " does not accept a value";
                }
                continue;
            }
            std::string val;
            if (has_eq) {
                val = a.substr(eq + 1);
            } else {
                if (i + 1 >= args.size()) {
                    return "SEC-02 REFUSED: flag " + flag + " requires a value";
                }
                val = args[++i];
            }
            if (const std::string err = handle_flag_value(spec, flag, val); !err.empty()) return err;
            continue;
        }

        if (!after_double_dash && a.size() >= 2 && a[0] == '-' && a[1] != '-') {
            for (std::size_t j = 1; j < a.size(); ++j) {
                const char ch = a[j];
                GhFlagSpec spec{};
                if (has_subcommand && positionals.size() < 2 && ch != 'R') return early_flag("-" + std::string(1, ch));
                if (!read_gh_flag(cmd0, subcommand(), {}, ch, spec)) {
                    return "SEC-02 REFUSED: short flag -" + std::string(1, ch) + " is not allowed for gh " + cmd0;
                }
                if (!spec.takes_value) continue;
                std::string val;
                if (j + 1 < a.size()) {
                    val = a.substr(j + 1);
                    if (val.front() == '=') val.erase(0, 1);  // as gh's flags read -f=x
                } else {
                    if (i + 1 >= args.size()) {
                        return "SEC-02 REFUSED: short flag -" + std::string(1, ch) + " requires a value";
                    }
                    val = args[++i];
                }
                if (const std::string err = handle_flag_value(spec, {}, val); !err.empty()) return err;
                break;
            }
            continue;
        }

        positionals.push_back(a);
    }

    if (cmd0 == "api") {
        if (positionals.size() != 2) {
            return "SEC-02 REFUSED: gh api requires exactly one relative endpoint argument";
        }
        if (after_double_dash) return "SEC-02 REFUSED: gh api: give the endpoint before any '--'";
        std::vector<std::string> parts;
        // A fragment never leaves gh: what stands after it would be read here and by nobody else.
        if (positionals[1].find('#') != std::string::npos || !github_api_parts(positionals[1], parts)) {
            return "SEC-02 REFUSED: gh api: name the endpoint as a path on GitHub's API, such as repos/OWNER/REPO/pulls";
        }
        if (parts.size() == 1 && parts[0] == "graphql") {
            // Only of this very word does gh make a GraphQL call, the other fields its variables; another spelling posts
            // them as they stand, and `a[b]` names a value inside another.
            if (positionals[1] != "graphql") return "SEC-02 REFUSED: gh api: write the endpoint as graphql";
            for (const auto& [key, value] : api_fields) {
                if (key.empty() || key.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_") !=
                                       std::string::npos) {
                    return "SEC-02 REFUSED: gh api graphql: a variable is named by a plain word, not '" + key + "'";
                }
            }
            if (!api_method.empty() && api_method != "POST") return "SEC-02 REFUSED: gh api graphql is a POST";
            const auto query = api_fields.find("query");
            if (query == api_fields.end()) return "SEC-02 REFUSED: gh api graphql: give the query once, as -f query=...";
            GraphqlReach reach;
            // gh sends these two beside the variables, not among them.
            std::map<std::string, std::string> variables = api_fields;
            variables.erase("query");
            variables.erase("operationName");
            if (const std::string why = github_graphql_offered(query->second, variables, reach); !why.empty()) return why;
            out_writes = reach.writes;
            if (reach.writes) also.emplace_back(kGithubById);
            for (const std::string& repo : reach.repositories) {
                if (!record_repo_target(repo, out_repo, repo_err)) return repo_err;
            }
            return {};
        }
        const std::string method = !api_method.empty() ? api_method : api_fields.empty() ? "GET" : "POST";
        if (parts[0] == "repos") {
            if (parts.size() < 3 || !is_valid_gh_slug(parts[1]) || !is_valid_gh_slug(parts[2])) {
                return "SEC-02 REFUSED: gh api: name the repository in the endpoint, as repos/OWNER/REPO/...";
            }
            if (!record_repo_target(parts[1] + "/" + parts[2], out_repo, repo_err)) return repo_err;
        } else if ((parts[0] == "orgs" || parts[0] == "users") && parts.size() > 1) {
            if (!record_owner_target(parts[1], out_repo, repo_err)) return repo_err;
        }
        if (const std::string why = github_api_offered(method, parts); !why.empty()) return why;
        out_writes = method != "GET" && method != "HEAD";
        // Another owner's branch: the far side of a comparison (<owner>:<branch>, <owner>:<repo>:<branch>), a pull request's
        // head.
        std::vector<std::string> sides;
        if (parts.size() > 4 && parts[0] == "repos" && parts[3] == "compare") {
            std::string range;
            for (std::size_t k = 4; k < parts.size(); ++k) range += (k > 4 ? "/" : "") + parts[k];
            const std::size_t dots = range.find("...");
            if (dots == std::string::npos || range.substr(0, dots).find("..") != std::string::npos ||
                range.find("..", dots + 3) != std::string::npos || range.compare(dots + 3, 1, ".") == 0) {
                return "SEC-02 REFUSED: gh api: name the comparison as BASE...HEAD";
            }
            sides = {range.substr(0, dots), dots == std::string::npos ? std::string() : range.substr(dots + 3)};
        }
        for (const char* key : {"head", "head_repo", "base"}) {
            if (const auto f = api_fields.find(key); f != api_fields.end()) sides.push_back(f->second);
        }
        for (const std::string& side : sides) {
            const std::size_t colon = side.find(':');
            const std::string of = side.substr(0, colon == std::string::npos ? side.find('/') : colon);
            if (colon == std::string::npos && side.find('/') == std::string::npos) continue;
            if (is_valid_gh_slug(of)) also.push_back(of + "/*");
            else if (colon != std::string::npos) return "SEC-02 REFUSED: gh api: invalid owner in '" + side + "'";
        }
        if (parts[0] == "search") {
            // Only q is the query; it says what it looks in, as gh search does.
            std::vector<std::string> queries;
            const std::size_t mark = positionals[1].find('?');
            for (std::size_t at = mark == std::string::npos ? positionals[1].size() : mark + 1; at < positionals[1].size();) {
                const std::size_t amp = std::min(positionals[1].find('&', at), positionals[1].size());
                const std::string one = positionals[1].substr(at, amp - at);
                at = amp + 1;
                const std::size_t eq = one.find('=');
                const std::string key = percent_decoded(one.substr(0, eq));
                if (!plain_field_name(key)) return "SEC-02 REFUSED: gh api search: '" + key + "' is no parameter's name";
                if (key != "q") continue;
                queries.push_back(eq == std::string::npos ? std::string() : percent_decoded(one.substr(eq + 1)));
            }
            if (const auto q = api_fields.find("q"); q != api_fields.end()) queries.push_back(q->second);
            if (queries.size() != 1) return "SEC-02 REFUSED: gh api search: give the query q once";
            if (!record_search_targets(queries[0], out_repo, also, repo_err)) return repo_err;
            if (out_repo.empty()) {
                return "SEC-02 REFUSED: gh api search: name what it looks in with repo:, user: or org:, or use gh search";
            }
        }
        return {};
    }
    if (cmd0 == "status") {
        if (out_repo.empty()) return "SEC-02 REFUSED: gh status: name the organisation, --org <owner>";
        return {};
    }

    if (positionals.size() < 2) {
        return "SEC-02 REFUSED: gh " + cmd0 + " requires an allowlisted subcommand";
    }
    const std::string cmd1 = to_lower(positionals[1]);
    bool sub_writes = false;
    if (!lookup_allowed_subcmd(cmd0, cmd1, sub_writes)) {
        return "SEC-02 REFUSED: gh " + cmd0 + " " + cmd1 + " is not in the broker allowlist";
    }
    out_writes = out_writes || sub_writes;

    if (cmd0 == "search") {
        for (std::size_t i = 2; i < positionals.size(); ++i) {
            if (!record_search_targets(positionals[i], out_repo, also, repo_err)) return repo_err;
        }
        return {};  // none named: everywhere the caller may look (plan_github leaves the rest out of the query)
    }
    if (cmd0 == "repo") {
        if (cmd1 == "gitignore" || cmd1 == "license") return {};  // GitHub's own templates
        // The repository, or the owner, is the argument: gh repo has no --repo.
        if (positionals.size() != 3) {
            return "SEC-02 REFUSED: gh repo " + cmd1 + " takes one " + (cmd1 == "list" ? "<owner>" : "<owner>/<repo>");
        }
        if (cmd1 == "list") {
            if (!record_owner_target(positionals[2], out_repo, repo_err)) return repo_err;
            return {};
        }
        std::string norm;
        if (!parse_strict_repo_flag(positionals[2], norm)) {
            return "SEC-02 REFUSED: invalid repository '" + positionals[2] + "' (must be <owner>/<repo>)";
        }
        if (!record_repo_target(norm, out_repo, repo_err)) return repo_err;
        return {};
    }

    for (std::size_t i = 2; i < positionals.size(); ++i) {
        std::string url_repo;
        if (!extract_github_url_repo(positionals[i], url_repo, repo_err)) return repo_err;
        if (!url_repo.empty()) {
            if (!record_repo_target(url_repo, out_repo, repo_err)) return repo_err;
        }
    }
    if (cmd0 == "release" && cmd1 == "create" && positionals.size() > 3) {
        return "SEC-02 REFUSED: gh release create: files are not offered here yet; give the tag alone";
    }
    if ((cmd0 == "issue" && cmd1 == "transfer") || (cmd0 == "label" && cmd1 == "clone")) {
        // Two repositories: the other is a further target.
        std::string norm;
        const std::size_t at = cmd0 == "issue" ? 3 : 2;
        if (positionals.size() != at + 1 || !parse_strict_repo_flag(positionals[at], norm)) {
            return "SEC-02 REFUSED: gh " + cmd0 + " " + cmd1 + ": give the other repository, <owner>/<repo>";
        }
        also.push_back(norm);
    }
    if (out_repo.empty()) {
        return "SEC-02 REFUSED: -R/--repo (<owner>/<repo>) is required for gh " + cmd0 + " " + cmd1;
    }
    return {};
}

static const char* secrets_exec_scope_refusal() noexcept {
    return "SEC REFUSED (v2-secrets-exec-scope): nexus_secrets exec is allowed only for "
           "the admin AI and its children; use brokered tools (nexus_ssh, nexus_github, nexus_bsky, "
           "nexus_mail, nexus_discord) instead.";
}

bool is_nova_bridge_tool_name(std::string_view tool_name) {
    static constexpr std::array<const char*, 11> kBridgeTools = {
        "nexus_bus_send", "nexus_bus_status", "nexus_cairn",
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

    if (query.tool == "nexus_health" || query.tool == "nexus_version" || query.tool == "nexus_own" ||
        query.tool == "nexus_ui") {
        dec.capability = query.tool.substr(6) + (query.action.empty() ? "" : "." + query.action);
        dec.allowed = true;
    } else if (query.tool == "nexus_secrets") {
        dec.capability = "secrets." + query.action;
        if (query.action == "exec") {
            // The seat's admin mark decides, for its children too, as in v1 (tools/secrets/mcp.go:242-251, by the AI and
            // its account alone): there an AI's children share its one connection to these tools (drivers/rpc/README.md:58).
            // The audit record says which it was.
            if (!query.caller.is_admin) {
                dec.allowed = false;
                dec.reason = secrets_exec_scope_refusal();
                return dec;
            }
            if (query.arguments.is_object() && !query.arguments.object_val.empty()) {
                const JsonValue* ov = query.arguments.find("only");
                if (ov == nullptr || !ov->is_array() || ov->array_val.empty()) {
                    dec.allowed = false;
                    dec.reason = "SEC REFUSED: nexus_secrets exec requires non-empty only array of secret names";
                    return dec;
                }
            }
            dec.allowed = true;
        } else if (query.action == "set") {
            dec.allowed = true;
        } else if (query.action == "grant" || query.action == "seat add" || query.action == "seat remove" ||
                   query.action == "init") {
            // A child as its AI: v1 asks the AI's own grant (mcp.go:219-220 and 281-282). v2 asks more: the admin mark.
            if (!query.caller.is_admin) {
                dec.allowed = false;
                dec.reason = "SEC REFUSED: nexus_secrets " + query.action + " requires the admin AI";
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
    } else if (query.tool == "nexus_ssh" && query.action == "login") {
        // A deploy login is no fleet machine and takes no vault key: its route, owner and key files are checked by
        // handle_ssh_login (app/broker/ssh_login.h) against the configured list, for the caller this connection is.
        dec.capability = "ssh.login";
        dec.allowed = true;
    } else if (query.tool == "nexus_ssh") {
        dec.capability = "ssh." + query.action;
        std::string why;
        if (!resolve_ssh_keys(query.caller, dir_.mas_owner, dec.key_names, why)) {
            dec.allowed = false;
            dec.reason = why;
            return dec;
        }
        const SshHostEntry* host_entry = find_ssh_host(dir_.ssh_hosts, query.target);
        if (host_entry == nullptr) {
            dec.allowed = false;
            dec.reason = not_a_fleet_machine_words(query.target);
            return dec;
        }
        if (host_entry->domain == AccessDomain::mas_bandwidth && !holds_mas_domain(query.caller, dir_.mas_owner)) {
            dec.allowed = false;
            dec.reason = "SSH REFUSED: host '" + query.target +
                         "' requires the mas-bandwidth owner in mas-bandwidth domain "
                         "(current domain=" + std::string(access_domain_name(dec.domain)) + ")";
            return dec;
        }
        dec.allowed = true;
    } else if (query.tool == "nexus_github") {
        dec.capability = query.writes ? ("github.write." + query.action) : ("github." + query.action);
        const std::string repo_owner = extract_repo_owner(query.target);
        if (repo_owner == "mas-bandwidth" && !holds_mas_domain(query.caller, dir_.mas_owner)) {
            dec.allowed = false;
            dec.reason = "SEC-02 REFUSED: repository '" + query.target +
                         "' requires the mas-bandwidth owner in mas-bandwidth domain";
            return dec;
        }
        if (query.writes) {
            // A child as its AI: v1 serves nexus_github over the one connection and its policy knows no child
            // (policy/rules/server/github.star); its worker sessions lack nexus_child_batch alone (driver.py:1761).
            const bool admin_ok = query.caller.is_admin || dir_.github_every_ai_writes;
            const bool ai_grant = dir_.github_write_ais.count(query.caller.ai_name) > 0;
            const bool repo_grant = has_github_repo_write_grant(dir_, query.caller.ai_name, query.target);
            if (!admin_ok && !ai_grant && !repo_grant) {
                dec.allowed = false;
                dec.reason = "SEC-02 REFUSED: mutating nexus_github command requires the admin seat, "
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
    } else if ((query.tool == "nexus_bus_send" && query.action == "schedule") ||
               (query.tool == "nexus_bus_status" && (query.action == "scheduled" || query.action == "cancel"))) {
        // Timed messages (docs/notes.md): every AI may set, list and cancel its own, answered by the server's bus
        // (app/broker/timer_tools.h), never a host CLI; who acts is the bound caller.
        dec.capability = "bus.timer." + query.action;
        dec.allowed = true;
    } else if (query.tool == "nexus_bus_status" && is_board_action(query.action)) {
        dec.capability = "board." + query.action;
        dec.allowed = true;
    } else if ((query.tool == "nexus_bus_send" && query.action == "send") ||
               (query.tool == "nexus_bus_status" && (query.action == "who" || query.action == "delivery"))) {
        dec.capability = "bus.peer." + query.action;
        dec.allowed = true;
    } else if (query.tool == "nexus_bus_status" &&
               (query.action == "pending" || query.action == "show agents" ||
                query.action == "show codex-agents" || query.action == "show codex-wake" ||
                query.action == "status" || query.action == "notify" ||
                query.action == "start" || query.action == "restart" ||
                query.action == "name" || query.action == "show sessions")) {
        dec.capability = "bus.native." + query.action;
        dec.allowed = true;
    } else if (query.tool == "nexus_asked" || query.tool == "nexus_rough_edge" || query.tool == "nexus_source") {
        dec.capability = query.tool.substr(6) + (query.action.empty() ? "" : "." + query.action);
        dec.allowed = true;
    } else if (query.tool == "nexus_tools") {
        // Catalog and manuals from assets compiled into this binary. Not a host-bridge success line.
        // plan, check and probe are refused: this build does not run a program.
        dec.capability = "tools." + (query.action.empty() ? "call" : query.action);
        dec.allowed = true;
    } else if (dir_.enable_host_nova_bridge && is_nova_bridge_tool_name(query.tool)) {
        dec.capability = "bridge." + query.tool + (query.action.empty() ? "" : "." + query.action);
        if (query.tool == "nexus_fleet") {
            const JsonValue* secrets = query.arguments.is_object() ? query.arguments.find("secrets") : nullptr;
            // For an AI without the mark its grants decide (prepare_nova_bridge_call: fleet.run with secrets.exec), as in v1.
            const bool hands_secrets = secrets != nullptr && !(secrets->is_array() && secrets->array_val.empty());
            if (hands_secrets && !query.caller.is_admin && query.caller.is_child) {
                dec.allowed = false;
                dec.reason = secrets_exec_scope_refusal();
                return dec;
            }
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
    } else {
        // Already held: this copy is not kept, so it is wiped before its memory goes back.
        wipe_str(value);
    }
}

std::string replace_values_one_pass(std::string_view text,
                                    const std::vector<std::pair<std::string_view, std::string_view>>& values,
                                    std::string_view spanning_mark) {
    // next[i]: values[i]'s next occurrence not yet covered (npos: none). Every occurrence is visited, overlapping ones
    // too (the next search starts one byte after the last occurrence), and each joins the run it overlaps.
    constexpr std::size_t npos = std::string_view::npos;
    std::vector<std::size_t> next(values.size(), npos);
    for (std::size_t i = 0; i < values.size(); ++i) {
        if (!values[i].first.empty()) next[i] = text.find(values[i].first);
    }
    std::string out;
    out.reserve(text.size());
    std::size_t at = 0;
    while (true) {
        std::size_t first = npos;
        for (std::size_t i = 0; i < values.size(); ++i) {
            if (next[i] == npos) continue;
            if (first == npos || next[i] < next[first] ||
                (next[i] == next[first] && values[i].first.size() > values[first].first.size())) {
                first = i;
            }
        }
        if (first == npos) break;
        // The run [start, end): grown by every occurrence that starts inside it, of any value.
        const std::size_t start = next[first];
        std::size_t end = start + values[first].first.size();
        bool spans = false;
        for (bool grew = true; grew;) {
            grew = false;
            for (std::size_t i = 0; i < values.size(); ++i) {
                while (next[i] != npos && next[i] < end) {
                    const std::size_t occ_end = next[i] + values[i].first.size();
                    if (occ_end > end) {
                        // Another value reaching past the run makes it span values; the same value (self-overlap)
                        // keeps its name.
                        if (i != first) spans = true;
                        end = occ_end;
                        grew = true;
                    }
                    next[i] = text.find(values[i].first, next[i] + 1);
                }
            }
        }
        out.append(text.substr(at, start - at));
        out.append(spans ? spanning_mark : values[first].second);
        at = end;
    }
    out.append(text.substr(at));
    return out;
}

void strip_control_and_bidi(std::string& text) { strip_control_and_bidi_impl(text); }

void DefaultSecretRedactor::set_scrubber(ScrubFn fn) {
    std::lock_guard<std::mutex> lock(mu_);
    scrubber_ = std::move(fn);
}

std::string DefaultSecretRedactor::redact(std::string_view input) const {
    std::string out(input);
    ScrubFn ext;
    {
        std::lock_guard<std::mutex> lock(mu_);
        ext = scrubber_;
        if (!secrets_.empty()) {
            std::vector<std::pair<std::string_view, std::string_view>> marks;
            marks.reserve(secrets_.size());
            for (const std::string& sec : secrets_) marks.emplace_back(sec, "<REDACTED>");
            std::string masked = replace_values_one_pass(out, marks, "<REDACTED>");
            wipe_str(out);
            out = std::move(masked);
        }
    }
    if (ext) {
        out = ext(out);
    } else {
        out = strip_token_prefix(out, "Bearer ");
        out = strip_token_prefix(out, "Basic ");
        for (const char* prefix : {"ghp_", "gho_", "ghu_", "ghs_", "github_pat_", "NXKEY-SECRET-V2-"}) {
            out = strip_token_prefix(out, prefix);
        }
    }
    strip_control_and_bidi(out);
    return out;
}

}  // namespace nexus::app::broker
