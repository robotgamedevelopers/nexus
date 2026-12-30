#include "app/engine/walled_runner.h"
#include "app/wall/kept_out.h"

#include "app/engine/process_tree.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cerrno>
#include <cstring>
#include <filesystem>
#include <limits>
#include <shared_mutex>
#include <sstream>

#if !defined(_WIN32)
#include <fcntl.h>
#include <poll.h>
#if defined(__linux__)
#include <sys/mman.h>
#include <sys/syscall.h>
#endif
#include <pwd.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace nexus::app::engine {

namespace {

namespace fs = std::filesystem;
using core::platform::Code;
using core::platform::Status;

bool has_nul(std::string_view sv) noexcept {
    return sv.find('\0') != std::string_view::npos;
}

std::string ascii_lower_copy(std::string_view sv) {
    std::string out(sv);
    for (char& ch : out) {
        if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
    }
    return out;
}

bool is_valid_single_segment(std::string_view s) noexcept {
    if (s.empty() || s.size() > 128 || s == "." || s == "..") return false;
    if (has_nul(s)) return false;
    for (char ch : s) {
        if (ch == '/' || ch == '\\' || ch == ':' || static_cast<unsigned char>(ch) < 0x20) {
            return false;
        }
    }
    return true;
}

bool is_valid_env_identifier(std::string_view name) noexcept {
    if (name.empty() || name.size() > 256 || has_nul(name)) return false;
    const unsigned char c0 = static_cast<unsigned char>(name[0]);
    if (!((c0 >= 'A' && c0 <= 'Z') || (c0 >= 'a' && c0 <= 'z') || c0 == '_')) return false;
    for (std::size_t i = 1; i < name.size(); ++i) {
        const unsigned char c = static_cast<unsigned char>(name[i]);
        if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_')) {
            return false;
        }
    }
    return true;
}

bool starts_with(std::string_view s, std::string_view prefix) noexcept {
    return s.size() >= prefix.size() && s.substr(0, prefix.size()) == prefix;
}

bool is_forbidden_untrusted_env_name(std::string_view name) noexcept {
    if (starts_with(name, "LD_") || starts_with(name, "DYLD_")) return true;
    static constexpr std::array<std::string_view, 17> kBlocked = {
        "SSH_AUTH_SOCK", "SSH_AGENT_PID", "SSH_CONNECTION", "SSH_CLIENT", "SSH_TTY",
        "GIT_ASKPASS", "SSH_ASKPASS", "SSH_ASKPASS_REQUIRE", "GIT_SSH", "GIT_SSH_COMMAND",
        "GIT_CREDENTIALS", "BASH_ENV", "ENV", "PROMPT_COMMAND", "IFS", "CDPATH", "GLOBIGNORE",
    };
    for (std::string_view b : kBlocked) {
        if (name == b) return true;
    }
    return false;
}

bool is_forbidden_secret_env_name(std::string_view name) noexcept {
    if (is_forbidden_untrusted_env_name(name)) return true;
    static constexpr std::array<std::string_view, 6> kReserved = {
        "PATH", "HOME", "TMPDIR", "TMP", "TEMP", "NEXUS_CORE_HOME",
    };
    for (std::string_view r : kReserved) {
        if (name == r) return true;
    }
    return false;
}

bool is_allowed_walled_untrusted_env_name(std::string_view name) noexcept {
    static constexpr std::array<std::string_view, 11> kAllowed = {
        "LANG", "LC_ALL", "LC_CTYPE", "TERM", "TZ",
        "NO_COLOR", "CLICOLOR", "FORCE_COLOR",
        "ASAN_OPTIONS", "UBSAN_OPTIONS", "TSAN_OPTIONS",
    };
    for (std::string_view a : kAllowed) {
        if (name == a) return true;
    }
    return false;
}

std::string normalize_clean_path(const fs::path& p) {
    std::string s = p.lexically_normal().generic_string();
    while (s.size() > 1 && s.back() == '/') s.pop_back();
    return s;
}

std::string canonical_or_weak(const std::string& raw) {
    if (raw.empty() || has_nul(raw)) return {};
    std::error_code ec;
    fs::path cp = fs::weakly_canonical(fs::path(raw), ec);
    if (ec || cp.empty()) cp = fs::path(raw).lexically_normal();
    return normalize_clean_path(cp);
}

bool is_root_path(std::string_view clean) noexcept {
    if (clean.empty() || clean == "/") return true;
    if (clean.size() == 2 && std::isalpha(static_cast<unsigned char>(clean[0])) && clean[1] == ':') return true;
    if (clean.size() == 3 && std::isalpha(static_cast<unsigned char>(clean[0])) && clean[1] == ':' &&
        clean[2] == '/') {
        return true;
    }
    return false;
}

bool is_same_or_under(std::string_view child, std::string_view root) noexcept {
    if (child.empty() || root.empty()) return false;
    if (root == "/") return starts_with(child, "/");
    if (child == root) return true;
    return child.size() > root.size() && starts_with(child, root) && child[root.size()] == '/';
}

bool overlaps_either_way(std::string_view a, std::string_view b) noexcept {
    return is_same_or_under(a, b) || is_same_or_under(b, a);
}

bool has_sensitive_path_segment(std::string_view clean) noexcept {
    static constexpr std::array<std::string_view, 8> kMarkers = {
        "/.ssh", "/.gnupg", "/.aws", "/.nexus/core", "/.config/nova-secrets",
        "/.config/nova-bus", "/Keychains", "/Library/LaunchAgents",
    };
    for (std::string_view m : kMarkers) {
        std::size_t pos = clean.find(m);
        while (pos != std::string_view::npos) {
            const std::size_t end = pos + m.size();
            if (end == clean.size() || clean[end] == '/') return true;
            pos = clean.find(m, pos + 1);
        }
    }
    return false;
}

std::vector<std::string> detect_login_homes(const std::string& account_home) {
    std::vector<std::string> homes;
    auto add_home = [&](const std::string& h) {
        const std::string c = canonical_or_weak(h);
        if (!c.empty() && !is_root_path(c) && std::find(homes.begin(), homes.end(), c) == homes.end()) {
            homes.push_back(c);
        }
    };
    if (!account_home.empty()) add_home(account_home);
    std::string env_home;
    if (core::platform::environment_value("HOME", env_home) && !env_home.empty()) add_home(env_home);
#if defined(_WIN32)
    std::string win_home;
    if (core::platform::environment_value("USERPROFILE", win_home) && !win_home.empty()) add_home(win_home);
#else
    // Many runs start at once, each on a worker: getpwuid answers all of them in one buffer.
    struct passwd entry{};
    struct passwd* pw = nullptr;
    std::vector<char> names(16384);
    int err = 0;
    while ((err = ::getpwuid_r(::geteuid(), &entry, names.data(), names.size(), &pw)) == ERANGE && names.size() < (1u << 20)) {
        names.resize(names.size() * 2);
    }
    if (err == 0 && pw != nullptr && pw->pw_dir != nullptr) add_home(pw->pw_dir);
#endif
    return homes;
}

Status check_personal_and_core_floor(std::string_view clean_path,
                                     bool is_write,
                                     const std::string& state_dir_clean,
                                     std::string_view seat_name,
                                     const std::vector<std::string>& login_homes,
                                     const std::vector<std::string>& keep_out_clean) {
    if (clean_path.empty() || is_root_path(clean_path)) {
        return Status{Code::invalid, 0, "wall refused: root or empty directory cannot be granted"};
    }
    if (is_same_or_under(clean_path, "/proc") || is_same_or_under(clean_path, "/sys") ||
        is_same_or_under(clean_path, "/dev")) {
        return Status{Code::invalid, 0, "wall refused: kernel virtual filesystem cannot be granted"};
    }
    if (has_sensitive_path_segment(clean_path)) {
        return Status{Code::invalid, 0, "wall refused: sensitive credential or core path refused"};
    }

    std::string env_core_home;
    if (core::platform::environment_value("NEXUS_CORE_HOME", env_core_home) && !env_core_home.empty()) {
        const std::string ch = canonical_or_weak(env_core_home);
        if (!ch.empty()) {
            if (is_same_or_under(clean_path, ch) || (is_write && overlaps_either_way(clean_path, ch))) {
                return Status{Code::invalid, 0, "wall refused: NEXUS_CORE_HOME cannot be granted"};
            }
        }
    }

    for (const std::string& ko : keep_out_clean) {
        if (!ko.empty() && is_same_or_under(clean_path, ko)) {
            return Status{Code::invalid, 0, "wall refused: path lies inside seat keep_out floor"};
        }
    }

    static constexpr std::array<std::string_view, 14> kPersonalFolders = {
        "/Documents", "/Desktop", "/Downloads", "/Movies", "/Music", "/Pictures", "/Photos",
        "/Library/Mail", "/Library/Messages", "/Library/Safari", "/Library/Cookies",
        "/Library/Calendars", "/Library/Contacts", "/Library/Keychains",
    };
    for (const std::string& home : login_homes) {
        if (is_write && clean_path == home) {
            return Status{Code::invalid, 0, "wall refused: login/account home root cannot be writable"};
        }
        const std::string core_dir = home + "/.nexus/core";
        if (is_same_or_under(clean_path, core_dir) || (is_write && overlaps_either_way(clean_path, core_dir))) {
            return Status{Code::invalid, 0, "wall refused: ~/.nexus/core floor refused"};
        }
        for (std::string_view sub : kPersonalFolders) {
            const std::string personal = home + std::string(sub);
            if (is_same_or_under(clean_path, personal)) {
                return Status{Code::invalid, 0, "wall refused: personal protected folder cannot be granted"};
            }
        }
    }

    auto check_server_tree = [&](const std::string& srv_root) -> Status {
        if (srv_root.empty()) return Status{};
        if (clean_path == srv_root) {
            return Status{Code::invalid, 0, "wall refused: server state_dir root cannot be granted"};
        }
        static constexpr std::array<std::string_view, 8> kServerFloors = {
            "/vault", "/store", "/audit", "/link", "/bus", "/harness", "/harness-accounts", "/nexus-config",
        };
        for (std::string_view sf : kServerFloors) {
            const std::string floor_dir = srv_root + std::string(sf);
            if (overlaps_either_way(clean_path, floor_dir)) {
                return Status{Code::invalid, 0, "wall refused: server state floor cannot be granted"};
            }
        }
        const std::string work_root = srv_root + "/work";
        if (is_same_or_under(clean_path, work_root)) {
            const std::string own_work = work_root + "/" + std::string(seat_name);
            if (!is_same_or_under(clean_path, own_work)) {
                return Status{Code::invalid, 0, "wall refused: cannot access another seat's work directory"};
            }
        }
        const std::string ais_root = srv_root + "/ais";
        if (is_same_or_under(clean_path, ais_root)) {
            const std::string own_ai = ais_root + "/" + std::string(seat_name);
            if (!is_same_or_under(clean_path, own_ai)) {
                return Status{Code::invalid, 0, "wall refused: cannot access another seat's directory"};
            }
        }
        const std::string accounts_root = srv_root + "/accounts";
        if (is_same_or_under(clean_path, accounts_root)) {
            const std::string own_acc = accounts_root + "/" + std::string(seat_name);
            if (!is_same_or_under(clean_path, own_acc)) {
                return Status{Code::invalid, 0, "wall refused: cannot access another seat's account directory"};
            }
        }
        const std::string tmp_root = srv_root + "/tmp";
        if (is_same_or_under(clean_path, tmp_root)) {
            const std::string own_tmp = tmp_root + "/" + std::string(seat_name);
            if (!is_same_or_under(clean_path, own_tmp)) {
                return Status{Code::invalid, 0, "wall refused: cannot access shared or sibling tmp directory"};
            }
        }
        return Status{};
    };

    if (!state_dir_clean.empty()) {
        if (Status s = check_server_tree(state_dir_clean); !s.ok()) return s;
        if (Status s = check_server_tree(state_dir_clean + "/server"); !s.ok()) return s;
    }
    for (const std::string& home : login_homes) {
        if (Status s = check_server_tree(home + "/.nexus/server"); !s.ok()) return s;
    }
    return Status{};
}

struct VerifiedRoot {
    fs::path raw_norm;
    std::string canonical;
};

// Walks `named` as the system resolves it, one link at a time. False when it follows a symbolic link that lies in one of
// `writes` (one the AI may have made or moved), or more links than any system follows; else true, with where it ends.
bool resolve_past(const std::string& named, const std::vector<std::string>& writes, fs::path& end) {
    std::vector<fs::path> rest;  // the components still to walk, the next one last
    const auto push = [&rest](const fs::path& p) {
        std::vector<fs::path> parts;
        for (const fs::path& c : p.relative_path()) parts.push_back(c);
        rest.insert(rest.end(), parts.rbegin(), parts.rend());
    };
    end = fs::path(named).root_path();  // always free of links
    push(fs::path(named));
    for (int links = 0; !rest.empty();) {
        const fs::path part = rest.back();
        rest.pop_back();
        if (part.empty() || part == ".") continue;
        if (part == "..") {
            end = end.parent_path();
            continue;
        }
        std::error_code ec;
        const fs::path next = end / part;
        const fs::path target = fs::read_symlink(next, ec);
        if (ec) {  // not a link
            end = next;
            continue;
        }
        const std::string dir = normalize_clean_path(end);
        if (++links > 40 ||
            std::any_of(writes.begin(), writes.end(), [&](const std::string& w) { return is_same_or_under(dir, w); })) {
            return false;
        }
        if (target.is_absolute()) end = target.root_path();
        push(target);
    }
    return true;
}

bool path_is_leaf_symlink(const fs::path& p) {
#if !defined(_WIN32)
    struct stat st{};
    if (::lstat(p.c_str(), &st) == 0) {
        return S_ISLNK(st.st_mode);
    }
    return false;
#else
    std::error_code ec;
    return fs::is_symlink(fs::symlink_status(p, ec));
#endif
}

bool has_symlink_inside_root(const fs::path& cand_raw, const VerifiedRoot& root) {
    fs::path cur = cand_raw.lexically_normal();
    while (!cur.empty()) {
        if (path_is_leaf_symlink(cur)) return true;
        const std::string cur_norm = normalize_clean_path(cur);
        if (cur_norm == normalize_clean_path(root.raw_norm) || cur_norm == root.canonical) {
            break;
        }
        const fs::path parent = cur.parent_path();
        if (parent == cur) break;
        cur = parent;
    }
    return false;
}

Status confine_requested_path(const std::string& raw_requested,
                              const std::vector<VerifiedRoot>& allowed_roots,
                              bool is_write,
                              const std::string& state_dir_clean,
                              std::string_view seat_name,
                              const std::vector<std::string>& login_homes,
                              const std::vector<std::string>& keep_out_clean,
                              std::string& out_canonical) {
    if (raw_requested.empty() || has_nul(raw_requested)) {
        return Status{Code::invalid, 0, "wall refused: empty or NUL path"};
    }
    const fs::path req_path(raw_requested);
    if (!req_path.is_absolute()) {
        return Status{Code::invalid, 0, "wall refused: requested path must be absolute"};
    }
    if (path_is_leaf_symlink(req_path)) {
        return Status{Code::invalid, 0, "wall refused: symlink path rejected"};
    }
    const std::string canon = canonical_or_weak(raw_requested);
    if (canon.empty()) {
        return Status{Code::invalid, 0, "wall refused: path canonicalization failed"};
    }

    const VerifiedRoot* matched_root = nullptr;
    for (const VerifiedRoot& r : allowed_roots) {
        if (is_same_or_under(canon, r.canonical)) {
            matched_root = &r;
            break;
        }
    }
    if (matched_root == nullptr) {
        return Status{Code::invalid, 0, "wall refused: requested path widens outside seat roots"};
    }
    if (has_symlink_inside_root(req_path, *matched_root)) {
        return Status{Code::invalid, 0, "wall refused: symlink component inside seat root rejected"};
    }
    if (Status fs_st = check_personal_and_core_floor(
            canon, is_write, state_dir_clean, seat_name, login_homes, keep_out_clean);
        !fs_st.ok()) {
        return fs_st;
    }
    out_canonical = canon;
    return Status{};
}

void set_or_replace_env(std::vector<std::string>& env, std::string_view name, std::string_view value) {
    std::string kv;
    kv.reserve(name.size() + 1 + value.size());
    kv.append(name);
    kv.push_back('=');
    kv.append(value);
    for (std::string& entry : env) {
        const std::size_t eq = entry.find('=');
        if (eq == name.size() && std::string_view(entry).substr(0, eq) == name) {
            vault::wipe_memory(entry.data(), entry.size());
            entry = std::move(kv);
            return;
        }
    }
    env.push_back(std::move(kv));
}

#if !defined(_WIN32)
struct EnvBufferWiper {
    std::vector<std::string>& env;
    ~EnvBufferWiper() {
        for (std::string& s : env) {
            if (!s.empty()) {
                vault::wipe_memory(s.data(), s.size());
                s.clear();
            }
        }
    }
};
#endif

struct PreparedFdCloser {
    std::vector<int> fds;
    PreparedFdCloser() = default;
    explicit PreparedFdCloser(std::vector<int> init) : fds(std::move(init)) {}
    PreparedFdCloser(const PreparedFdCloser&) = delete;
    PreparedFdCloser& operator=(const PreparedFdCloser&) = delete;
    PreparedFdCloser(PreparedFdCloser&& other) noexcept : fds(std::move(other.fds)) { other.fds.clear(); }
    PreparedFdCloser& operator=(PreparedFdCloser&& other) noexcept {
        if (this != &other) {
            close_all();
            fds = std::move(other.fds);
            other.fds.clear();
        }
        return *this;
    }
    ~PreparedFdCloser() { close_all(); }

    void close_all() noexcept {
#if !defined(_WIN32)
        for (int fd : fds) {
            if (fd >= 3) ::close(fd);
        }
#endif
        fds.clear();
    }
};

// A BrokerOwned run's scratch directory: removed once, when the program has ended (the worker calls remove()), or
// when the run is dropped without running (the destructor). remove_all never follows a link the program left there.
struct ScratchDirOwner {
    std::string dir;
    std::atomic<bool> removed{false};
    explicit ScratchDirOwner(std::string d) : dir(std::move(d)) {}
    ScratchDirOwner(const ScratchDirOwner&) = delete;
    ScratchDirOwner& operator=(const ScratchDirOwner&) = delete;
    ~ScratchDirOwner() { remove(); }
    void remove() noexcept {
        if (dir.empty() || removed.exchange(true)) return;
        std::error_code ec;
        fs::remove_all(fs::path(dir), ec);
    }
};

bool is_tcp_port_token(std::string_view tok) noexcept {
    if (tok.empty() || tok.size() > 5) return false;
    unsigned v = 0;
    for (const char c : tok) {
        if (c < '0' || c > '9') return false;
        v = v * 10U + static_cast<unsigned>(c - '0');
    }
    return v >= 1U && v <= 65535U;
}

#if !defined(_WIN32)
// A directory this process owns, not a link, writable by no one else.
bool is_private_owned_dir(const std::string& path) {
    struct stat st{};
    return ::lstat(path.c_str(), &st) == 0 && S_ISDIR(st.st_mode) && st.st_uid == ::geteuid() &&
           (st.st_mode & 0022) == 0;
}
#endif

// Makes <broker_root>/runs/<seat>-XXXXXX (0700) for one BrokerOwned run.
Status make_broker_scratch(const std::string& broker_clean, const std::string& seat, std::string& out_dir) {
    out_dir.clear();
#if defined(_WIN32)
    (void)broker_clean;
    (void)seat;
    return Status{Code::invalid, 0, "broker wall refused: no broker wall on this platform"};
#else
    if (!is_private_owned_dir(broker_clean)) {
        return Status{Code::invalid, 0, "broker wall refused: broker_root must be a private directory this server owns"};
    }
    const std::string runs = broker_clean + "/runs";
    if (::mkdir(runs.c_str(), 0700) != 0 && errno != EEXIST) {
        return Status{Code::os, errno, "broker wall refused: cannot make the broker's runs directory"};
    }
    if (!is_private_owned_dir(runs)) {
        return Status{Code::invalid, 0, "broker wall refused: the broker's runs directory is not private"};
    }
    std::string tmpl = runs + "/" + seat + "-XXXXXX";
    if (::mkdtemp(tmpl.data()) == nullptr) {
        return Status{Code::os, errno, "broker wall refused: cannot make the run's scratch directory"};
    }
    (void)::chmod(tmpl.c_str(), 0700);
    out_dir = canonical_or_weak(tmpl);
    return Status{};
#endif
}

std::vector<std::string> build_scrubbed_unwalled_env(const std::vector<std::string>& server_env) {
    std::vector<std::string> out;
    auto copy_safe_from_process = [&](const char* key, const char* fallback) {
        std::string val;
        if (core::platform::environment_value(key, val) && !val.empty() && !has_nul(val)) {
            set_or_replace_env(out, key, val);
        } else if (fallback != nullptr) {
            set_or_replace_env(out, key, fallback);
        }
    };
#if defined(_WIN32)
    copy_safe_from_process("SystemRoot", nullptr);
    copy_safe_from_process("PATH", nullptr);
    copy_safe_from_process("TEMP", nullptr);
    copy_safe_from_process("TMP", nullptr);
#else
    copy_safe_from_process("PATH", "/usr/local/bin:/usr/bin:/bin:/usr/sbin:/sbin");
    copy_safe_from_process("HOME", nullptr);
    copy_safe_from_process("TMPDIR", "/tmp");
    copy_safe_from_process("USER", nullptr);
    copy_safe_from_process("LOGNAME", nullptr);
    copy_safe_from_process("LANG", "C.UTF-8");
#endif
    for (const std::string& kv : server_env) {
        const std::size_t eq = kv.find('=');
        if (eq != std::string::npos && eq > 0 && !has_nul(kv)) {
            const std::string_view name = std::string_view(kv).substr(0, eq);
            // An askpass that asks nobody is no way in: it is what keeps the login's own from putting up a dialog.
            const bool asks_nobody = kv == "GIT_ASKPASS=/usr/bin/false" || kv == "SSH_ASKPASS=/usr/bin/false";
            if (asks_nobody || !is_forbidden_untrusted_env_name(name)) {
                set_or_replace_env(out, name, std::string_view(kv).substr(eq + 1));
            }
        }
    }
    return out;
}

Status verify_trusted_helper_directory_path(const fs::path& raw_dir, std::string& out_canonical) {
    if (raw_dir.empty() || has_nul(raw_dir.string())) {
        return Status{Code::invalid, 0, "pinned helper dir: empty or NUL path"};
    }
    if (!raw_dir.is_absolute()) {
        return Status{Code::invalid, 0, "pinned helper dir: path must be absolute"};
    }
    if (path_is_leaf_symlink(raw_dir)) {
        return Status{Code::invalid, 0, "pinned helper dir: directory cannot be a symlink"};
    }
    std::error_code ec;
    const fs::path canon_path = fs::canonical(raw_dir, ec);
    if (ec || canon_path.empty()) {
        return Status{Code::not_found, 0, "pinned helper dir: directory does not exist"};
    }
    const std::string canon_str = normalize_clean_path(canon_path);
    if (is_root_path(canon_str)) {
        return Status{Code::invalid, 0, "pinned helper dir: root directory refused"};
    }
#if !defined(_WIN32)
    struct stat st{};
    if (::lstat(canon_path.c_str(), &st) != 0 || !S_ISDIR(st.st_mode)) {
        return Status{Code::invalid, 0, "pinned helper dir: not a real directory"};
    }
    const uid_t euid = ::geteuid();
    if (st.st_uid != euid && st.st_uid != 0) {
        return Status{Code::invalid, 0, "pinned helper dir: untrusted directory owner"};
    }
    if ((st.st_mode & (S_IWGRP | S_IWOTH)) != 0) {
        return Status{Code::invalid, 0, "pinned helper dir: directory is group- or world-writable"};
    }
#else
    if (!fs::is_directory(canon_path, ec)) {
        return Status{Code::invalid, 0, "pinned helper dir: not a directory"};
    }
#endif
    out_canonical = canon_str;
    return Status{};
}

class ChainedStreamScrubber {
public:
    // `shapes` false: an AI's own command, whose output is its files and diffs: only known secrets go.
    ChainedStreamScrubber(const vault::Redactor* per_run, const vault::Redactor* shared, bool shapes) {
        if (per_run != nullptr) per_run_stream_ = std::make_unique<vault::StreamRedactor>(*per_run);
        if (shared != nullptr) shared_stream_ = std::make_unique<vault::StreamRedactor>(*shared, shapes);
    }

    std::string feed(std::string_view chunk) {
        if (per_run_stream_ && shared_stream_) {
            std::string mid = per_run_stream_->feed(chunk);
            std::string out = shared_stream_->feed(mid);
            if (!mid.empty()) vault::wipe_memory(mid.data(), mid.size());
            return out;
        }
        if (per_run_stream_) return per_run_stream_->feed(chunk);
        if (shared_stream_) return shared_stream_->feed(chunk);
        return std::string(chunk);
    }

    std::string finish() {
        if (per_run_stream_ && shared_stream_) {
            std::string mid = per_run_stream_->finish();
            std::string out;
            if (!mid.empty()) {
                out = shared_stream_->feed(mid);
                vault::wipe_memory(mid.data(), mid.size());
            }
            out += shared_stream_->finish();
            return out;
        }
        if (per_run_stream_) return per_run_stream_->finish();
        if (shared_stream_) return shared_stream_->finish();
        return {};
    }

private:
    std::unique_ptr<vault::StreamRedactor> per_run_stream_;
    std::unique_ptr<vault::StreamRedactor> shared_stream_;
};

std::string scrub_one_shot(std::string_view input,
                           const vault::Redactor* per_run,
                           const vault::Redactor* shared) {
    if (per_run != nullptr && shared != nullptr) {
        std::string mid = per_run->scrub(input);
        std::string out = shared->scrub(mid);
        if (!mid.empty()) vault::wipe_memory(mid.data(), mid.size());
        return out;
    }
    if (per_run != nullptr) return per_run->scrub(input);
    if (shared != nullptr) return shared->scrub(input);
    return std::string(input);
}

// Row 1.12 part 5: puts a broker run's key where its argv names it. Linux: a memfd (close-on-exec in this process,
// mapped to prepared.key_fd at spawn) written whole, 0600, then sealed against any change; ssh opens it again through
// /dev/fd/<n> as often as it reads the key, each time from its start. Elsewhere: a new 0600 file in the scratch
// directory, never over anything, removed with the directory when the run ends.
Status place_broker_key(WalledPreparedSpawn& prepared, const vault::SecretBytes& key, core::platform::Handle& out) {
#if defined(__linux__)
    if (prepared.key_fd < 3) return Status{Code::invalid, 0, "the run has no key descriptor"};
    const int fd = static_cast<int>(::syscall(SYS_memfd_create, "nexus-ssh-key", MFD_CLOEXEC | MFD_ALLOW_SEALING));
    if (fd < 0) return Status{Code::os, errno, "memfd_create for the run's key failed"};
    core::platform::Handle h(fd);
    std::size_t done = 0;
    while (done < key.size()) {
        const ssize_t n = ::write(fd, key.data() + done, key.size() - done);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return Status{Code::os, errno, "the run's key could not be written"};
        done += static_cast<std::size_t>(n);
    }
    if (::fchmod(fd, 0600) != 0) return Status{Code::os, errno, "the run's key could not be made 0600"};
    if (::fcntl(fd, F_ADD_SEALS, F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_WRITE | F_SEAL_SEAL) != 0) {
        return Status{Code::os, errno, "the run's key could not be sealed"};
    }
    prepared.key_parent_fd = fd;
    out = std::move(h);
    return Status{};
#elif !defined(_WIN32)
    (void)out;
    if (prepared.key_file.empty()) return Status{Code::invalid, 0, "the run has no key file"};
    const int fd = ::open(prepared.key_file.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (fd < 0) return Status{Code::os, errno, "the run's key file could not be made"};
    core::platform::Handle h(fd);
    std::size_t done = 0;
    while (done < key.size()) {
        const ssize_t n = ::write(fd, key.data() + done, key.size() - done);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return Status{Code::os, errno, "the run's key file could not be written"};
        done += static_cast<std::size_t>(n);
    }
    return Status{};
#else
    (void)prepared;
    (void)key;
    (void)out;
    return Status{Code::invalid, 0, "a broker key is not available on this platform"};
#endif
}

// One of a broker run's secret files (WalledRunRequest::BrokerSecretFile): new, this login's alone, never through a link.
Status place_secret_file(const std::string& scratch, const WalledRunRequest::BrokerSecretFile& f) {
    const std::string path = scratch + "/" + f.file;
    // In three pieces: put together, the value would be in memory nobody wipes.
    const std::string_view pieces[] = {f.before, f.value.view_utf8(), f.after};
#if !defined(_WIN32)
    const int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (fd < 0) return Status{Code::os, errno, "the run's file " + f.file + " could not be made"};
    core::platform::Handle h(fd);
    for (std::string_view piece : pieces) {
        while (!piece.empty()) {
            const ssize_t n = ::write(fd, piece.data(), piece.size());
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) return Status{Code::os, errno, "the run's file " + f.file + " could not be written"};
            piece.remove_prefix(static_cast<std::size_t>(n));
        }
    }
    return Status{};
#else
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    for (const std::string_view piece : pieces) out.write(piece.data(), static_cast<std::streamsize>(piece.size()));
    out.close();
    return out ? Status{} : Status{Code::os, 0, "the run's file " + f.file + " could not be written"};
#endif
}

class DefaultOsWalledProcessBackend final : public WalledProcessBackend {
public:
    Status execute(const WalledPreparedSpawn& prepared,
                   const std::vector<std::pair<std::string, vault::SecretBytes>>& injected_secrets,
                   std::uint64_t deadline_ms,
                   const std::atomic<bool>& cancel_requested,
                   const WalledBackendCallbacks& callbacks,
                   WalledBackendOutcome& out) override {
        out = WalledBackendOutcome{};
        bool spawned_notified = false;
        auto notify_spawned_once = [&]() {
            if (!spawned_notified) {
                spawned_notified = true;
                if (callbacks.on_spawned) callbacks.on_spawned();
            }
        };
        struct SpawnCleanupGuard {
            decltype(notify_spawned_once)& fn;
            ~SpawnCleanupGuard() { fn(); }
        } spawn_cleanup_guard{notify_spawned_once};
#if defined(_WIN32)
        (void)prepared;
        (void)injected_secrets;
        (void)deadline_ms;
        (void)cancel_requested;
        notify_spawned_once();
        return Status{Code::invalid, 0, "wall refused: no walled process runner on this platform"};
#else
        if (cancel_requested.load(std::memory_order_acquire)) {
            out.cancelled = true;
            return Status{};
        }

        core::platform::Handle null_h;
        core::platform::Handle in_read;
        core::platform::Handle in_write;
        if (prepared.stdin_data.empty()) {
            const int dev_null = ::open("/dev/null", O_RDONLY | O_CLOEXEC);
            if (dev_null < 0) {
                return Status{Code::os, errno, "open /dev/null failed"};
            }
            null_h.reset(dev_null);
        } else {
            int in_fds[2] = {-1, -1};
            if (::pipe(in_fds) != 0) {
                return Status{Code::os, errno, "pipe(stdin) failed"};
            }
            for (int i = 0; i < 2; ++i) {
                const int fl = ::fcntl(in_fds[i], F_GETFD);
                if (fl >= 0) (void)::fcntl(in_fds[i], F_SETFD, fl | FD_CLOEXEC);
            }
            const int wfl = ::fcntl(in_fds[1], F_GETFL);
            if (wfl >= 0) (void)::fcntl(in_fds[1], F_SETFL, wfl | O_NONBLOCK);
#if defined(F_SETNOSIGPIPE)
            (void)::fcntl(in_fds[1], F_SETNOSIGPIPE, 1);
#endif
            in_read.reset(in_fds[0]);
            in_write.reset(in_fds[1]);
        }

        auto make_cloexec_pipe = [](int fds[2]) -> bool {
            if (::pipe(fds) != 0) return false;
            for (int i = 0; i < 2; ++i) {
                const int fl = ::fcntl(fds[i], F_GETFD);
                if (fl >= 0) (void)::fcntl(fds[i], F_SETFD, fl | FD_CLOEXEC);
            }
            const int rfl = ::fcntl(fds[0], F_GETFL);
            if (rfl >= 0) (void)::fcntl(fds[0], F_SETFL, rfl | O_NONBLOCK);
            return true;
        };

        int out_fds[2] = {-1, -1};
        if (!make_cloexec_pipe(out_fds)) {
            return Status{Code::os, errno, "pipe(stdout) failed"};
        }
        core::platform::Handle out_read(out_fds[0]);
        core::platform::Handle out_write(out_fds[1]);

        int err_fds[2] = {-1, -1};
        if (!prepared.one_stream && !make_cloexec_pipe(err_fds)) {
            return Status{Code::os, errno, "pipe(stderr) failed"};
        }
        core::platform::Handle err_read(err_fds[0]);
        core::platform::Handle err_write(err_fds[1]);

        std::vector<std::string> spawn_env = prepared.base_environment;
        EnvBufferWiper env_wiper{spawn_env};
        for (const auto& [name, secret] : injected_secrets) {
            set_or_replace_env(spawn_env, name, secret.view_utf8());
        }

        core::platform::SpawnOptions sopts;
        sopts.argv = prepared.argv;
        sopts.inherit_environment = false;
        sopts.environment = spawn_env;
        sopts.directory = prepared.working_directory;
        const bool given = prepared.stdio_fd >= 0;
        sopts.handles.push_back({STDIN_FILENO, given ? static_cast<core::platform::native_handle>(prepared.stdio_fd)
                                               : in_read.valid() ? in_read.get() : null_h.get()});
        // A broker run's key file (row 1.12 part 5): the sealed memfd, at the descriptor its argv names.
        if (prepared.key_fd >= 3 && prepared.key_parent_fd >= 0) {
            sopts.handles.push_back({prepared.key_fd, static_cast<core::platform::native_handle>(prepared.key_parent_fd)});
        }
        sopts.handles.push_back({STDOUT_FILENO, given ? static_cast<core::platform::native_handle>(prepared.stdio_fd) : out_write.get()});
        sopts.handles.push_back({STDERR_FILENO, prepared.one_stream ? out_write.get() : err_write.get()});
        for (int pfd : prepared.preserve_fds) {
            if (pfd >= 3) sopts.handles.push_back({pfd, pfd});
        }

        struct ActiveProcessSlot {
            std::mutex mu;
            core::platform::Process proc;
            bool spawned = false;
        };
        auto slot = std::make_shared<ActiveProcessSlot>();

        {
            std::lock_guard<std::mutex> lk(slot->mu);
            Status sp = core::platform::Process::spawn(sopts, slot->proc);
            // Wipe temporary secret-bearing NAME=VALUE buffers immediately after spawn returns.
            for (std::string& s : sopts.environment) {
                if (!s.empty()) {
                    vault::wipe_memory(s.data(), s.size());
                    s.clear();
                }
            }
            for (std::string& s : spawn_env) {
                if (!s.empty()) {
                    vault::wipe_memory(s.data(), s.size());
                    s.clear();
                }
            }
            null_h.reset();
            in_read.reset();
            out_write.reset();
            err_write.reset();
            if (!sp.ok()) {
                in_write.reset();
                out.os_error = sp.what;
                return sp;
            }
            slot->spawned = true;
            out.launched = true;
        }
        // Release parent-held wall-plan fds and RunState SecretBytes immediately after Process::spawn.
        notify_spawned_once();

        struct LiveCancelGuard {
            const WalledBackendCallbacks& cb;
            ~LiveCancelGuard() {
                if (cb.clear_live_cancel) cb.clear_live_cancel();
            }
        } cancel_guard{callbacks};

        auto kill_slot_group = [slot]() {
            std::lock_guard<std::mutex> lk(slot->mu);
            if (slot->spawned && slot->proc.running()) {
                (void)slot->proc.kill_group();
            }
        };

        // The whole tree is found from its living leader, so a cancel from another thread leaves the leader to this one,
        // which sees the request within a slice of its wait.
        const AsyncJobSpec::CancelFn cancel_now = prepared.whole_tree ? AsyncJobSpec::CancelFn([]() {})
                                                                      : AsyncJobSpec::CancelFn(kill_slot_group);
        if (callbacks.register_live_cancel && !callbacks.register_live_cancel(cancel_now)) {
            cancel_now();
        }
        bool tree_ended = false;
        auto end_all = [&]() {
            if (prepared.whole_tree && !tree_ended) {
                tree_ended = true;
                std::int64_t leader = 0;
                {
                    std::lock_guard<std::mutex> lk(slot->mu);
                    if (slot->spawned && slot->proc.running()) leader = slot->proc.pid();
                }
                if (leader > 1) (void)end_descendants(leader);
            }
            kill_slot_group();
        };

        auto drain_pipe = [&](core::platform::Handle& h, WalledStreamKind kind) {
            if (!h.valid()) return;
            std::array<char, 8192> buf{};
            struct StackBufWiper {
                char* ptr;
                std::size_t len;
                ~StackBufWiper() { vault::wipe_memory(ptr, len); }
            } buf_wiper{buf.data(), buf.size()};
            // A program that writes as fast as this reads would keep it here past its deadline and past a stop: so many
            // bytes, and the caller looks at both again.
            for (int reads = 0; reads < 32; ++reads) {
                const ssize_t n = ::read(static_cast<int>(h.get()), buf.data(), buf.size());
                if (n > 0) {
                    if (callbacks.on_raw_chunk) {
                        callbacks.on_raw_chunk(kind, std::string_view(buf.data(), static_cast<std::size_t>(n)));
                    }
                    continue;
                }
                if (n == 0) {
                    h.reset();
                    break;
                }
                if (errno == EINTR) continue;
                if (errno == EAGAIN || errno == EWOULDBLOCK) break;
                h.reset();
                break;
            }
        };

        auto read_clock = [&]() -> std::uint64_t {
            return callbacks.now_ms ? callbacks.now_ms() : 0ULL;
        };

        auto leader_has_exited_unreaped = [&](std::int64_t pid_val) -> bool {
            if (pid_val <= 0) return true;
            siginfo_t si{};
            int rc = 0;
            do {
                si = siginfo_t{};
                rc = ::waitid(P_PID, static_cast<id_t>(pid_val), &si, WEXITED | WNOHANG | WNOWAIT);
            } while (rc < 0 && errno == EINTR);
            if (rc < 0 && errno == ECHILD) return true;
            return rc == 0 && si.si_pid == static_cast<pid_t>(pid_val);
        };

        std::size_t stdin_off = 0;
        auto feed_stdin = [&]() {
            if (!in_write.valid()) return;
            while (stdin_off < prepared.stdin_data.size()) {
                const std::size_t chunk = std::min<std::size_t>(prepared.stdin_data.size() - stdin_off, 16384u);
#if !defined(F_SETNOSIGPIPE)
                sigset_t pipe_set{}, old_set{};
                sigemptyset(&pipe_set);
                sigaddset(&pipe_set, SIGPIPE);
                const bool masked = (::pthread_sigmask(SIG_BLOCK, &pipe_set, &old_set) == 0);
#endif
                const ssize_t n = ::write(static_cast<int>(in_write.get()),
                                          prepared.stdin_data.data() + stdin_off, chunk);
                const int werr = (n < 0) ? errno : 0;
#if !defined(F_SETNOSIGPIPE)
                if (werr == EPIPE) {
                    struct timespec zts{0, 0};
                    (void)::sigtimedwait(&pipe_set, nullptr, &zts);
                }
                if (masked) {
                    (void)::pthread_sigmask(SIG_SETMASK, &old_set, nullptr);
                }
#endif
                if (n > 0) {
                    stdin_off += static_cast<std::size_t>(n);
                    continue;
                }
                if (werr == EINTR) continue;
                if (werr == EAGAIN || werr == EWOULDBLOCK) return;
                in_write.reset();
                return;
            }
            in_write.reset();
        };

        core::platform::ExitStatus exit_st{};
        bool reaped = false;
        bool soft_term_sent = false;
        std::uint64_t soft_term_at_ms = 0;

        for (;;) {
            feed_stdin();
            drain_pipe(out_read, WalledStreamKind::Stdout);
            drain_pipe(err_read, WalledStreamKind::Stderr);

            const std::uint64_t cur_ms = read_clock();
            const bool canceled = cancel_requested.load(std::memory_order_acquire);
            const bool expired = (deadline_ms > 0 && cur_ms >= deadline_ms);

            if (canceled) {
                out.cancelled = true;
                end_all();
            } else if (expired) {
                out.timed_out = true;
                if (prepared.whole_tree) {
                    end_all();
                } else if (!soft_term_sent) {
                    soft_term_sent = true;
                    soft_term_at_ms = cur_ms;
                    std::lock_guard<std::mutex> lk(slot->mu);
                    if (slot->proc.running()) (void)slot->proc.soft_terminate();
                } else if (cur_ms >= soft_term_at_ms + 40ULL) {
                    kill_slot_group();
                }
            }

            std::int64_t pid_val = 0;
            {
                std::lock_guard<std::mutex> lk(slot->mu);
                pid_val = slot->proc.running() ? slot->proc.pid() : 0;
            }

            // An AI's own command is over when its output is: what its shell left writing goes on until then, as in v1
            // (project_tools.py _drain), or until the deadline or a cancel.
            const bool over = !prepared.one_stream || !out_read.valid() || out.cancelled || out.timed_out;
            if (pid_val == 0 || (over && leader_has_exited_unreaped(pid_val))) {
                // Sweep any surviving background group members (e.g. `sleep 3600 &`) BEFORE reaping
                // the zombie leader so `pid == pgid` cannot be recycled and leader exit status stays intact.
                {
                    std::lock_guard<std::mutex> lk(slot->mu);
                    if (slot->proc.running()) {
                        (void)slot->proc.kill_group();
                        bool ended = false;
                        if (slot->proc.poll(ended, exit_st).ok() && ended) {
                            reaped = true;
                        }
                    }
                }
                if (reaped) break;
            }

            struct pollfd pfds[3]{};
            nfds_t nfds = 0;
            if (in_write.valid()) {
                pfds[nfds].fd = static_cast<int>(in_write.get());
                pfds[nfds].events = POLLOUT;
                ++nfds;
            }
            if (out_read.valid()) {
                pfds[nfds].fd = static_cast<int>(out_read.get());
                pfds[nfds].events = POLLIN | POLLHUP;
                ++nfds;
            }
            if (err_read.valid()) {
                pfds[nfds].fd = static_cast<int>(err_read.get());
                pfds[nfds].events = POLLIN | POLLHUP;
                ++nfds;
            }
            int slice_ms = 20;
            if (deadline_ms > 0 && cur_ms < deadline_ms) {
                const std::uint64_t rem = deadline_ms - cur_ms;
                if (rem < static_cast<std::uint64_t>(slice_ms)) slice_ms = static_cast<int>(rem);
                if (slice_ms < 1) slice_ms = 1;
            }
            if (nfds > 0) {
                (void)::poll(pfds, nfds, slice_ms);
            } else {
                (void)::poll(nullptr, 0, 5);
            }
        }

        in_write.reset();
        // Bounded final pipe drain (<= 50 ms) after group SIGKILL so trailing bytes arrive cleanly to EOF.
        for (int i = 0; i < 10 && (out_read.valid() || err_read.valid()); ++i) {
            drain_pipe(out_read, WalledStreamKind::Stdout);
            drain_pipe(err_read, WalledStreamKind::Stderr);
            if (!out_read.valid() && !err_read.valid()) break;
            struct pollfd pfds[2]{};
            nfds_t nfds = 0;
            if (out_read.valid()) {
                pfds[nfds].fd = static_cast<int>(out_read.get());
                pfds[nfds].events = POLLIN | POLLHUP;
                ++nfds;
            }
            if (err_read.valid()) {
                pfds[nfds].fd = static_cast<int>(err_read.get());
                pfds[nfds].events = POLLIN | POLLHUP;
                ++nfds;
            }
            if (nfds == 0) break;
            (void)::poll(pfds, nfds, 5);
        }
        out_read.reset();
        err_read.reset();

        if (!reaped) {
            kill_slot_group();
            std::lock_guard<std::mutex> lk(slot->mu);
            if (slot->proc.running()) {
                (void)slot->proc.wait(exit_st);
            }
        }

        out.signaled = exit_st.signaled;
        out.exit_code = exit_st.code;
        return Status{};
#endif
    }
};

}  // namespace

const char* walled_run_mode_name(WalledRunMode mode) noexcept {
    switch (mode) {
        case WalledRunMode::SeatWorkspace: return "seat_workspace";
        case WalledRunMode::PinnedHelper: return "pinned_helper";
        case WalledRunMode::AdminUnwalled: return "admin_unwalled";
        case WalledRunMode::BrokerOwned: return "broker_owned";
    }
    return "unknown";
}

OutputCapSpec OutputCapSpec::for_tool(std::string_view tool_name) noexcept {
    if (tool_name == "project_shell") {
        OutputCapSpec s;
        s.head_bytes = 12288;
        s.tail_bytes = 4096;
        s.project_shell_marker = true;
        return s;
    }
    if (tool_name == "nexus_fleet" || tool_name == "nexus_sandbox" || tool_name == "nexus_go_cache_clean") {
        OutputCapSpec s;
        s.head_bytes = 0;
        s.tail_bytes = 131072;
        s.tail_cut_marker = true;
        return s;
    }
    if (tool_name == "nexus_ssh") {
        // v1 reads twice what it answers with (nexus_rpc/broker_tools.py run: LIMIT * 2): a job's reply is the
        // script's own line and then the last 131,072 bytes of its output, and none of that may be cut here.
        OutputCapSpec s;
        s.head_bytes = 262144;
        s.tail_bytes = 0;
        return s;
    }
    OutputCapSpec s;
    s.head_bytes = 131072;
    s.tail_bytes = 0;
    // v1's drivers read their own helpers' output whole (tool-helper.ts): an inventory cut short is no JSON, and the AI has
    // the whole of it in a file (broker/long_answer.h). 1 MiB, as an exec's, where v1 had 64: the answer is redacted on the
    // server's loop, about a fifth of a second for each.
    for (const std::string_view helper : {"nexus_registry", "nexus_config", "nexus_sprint", "nexus_cairn", "nexus_roadmap",
                                          "nexus_reserve", "nexus_secrets", "nexus_tools"}) {
        if (tool_name == helper) s.head_bytes = 1024u * 1024u;
    }
    return s;
}

BoundedOutputCapture::BoundedOutputCapture(OutputCapSpec spec, std::string command_hint)
    : spec_(spec), command_hint_(command_hint.empty() ? std::string("<command>") : std::move(command_hint)) {}

void BoundedOutputCapture::feed(std::string_view chunk) {
    if (chunk.empty()) return;
    total_bytes_ += static_cast<std::uint64_t>(chunk.size());

    std::string_view rem = chunk;
    if (head_.size() < spec_.head_bytes) {
        const std::size_t take = std::min<std::size_t>(spec_.head_bytes - head_.size(), rem.size());
        head_.append(rem.substr(0, take));
        rem.remove_prefix(take);
    }
    if (rem.empty() || spec_.tail_bytes == 0) return;

    if (rem.size() >= spec_.tail_bytes) {
        tail_.assign(rem.substr(rem.size() - spec_.tail_bytes));
    } else if (tail_.size() + rem.size() <= spec_.tail_bytes) {
        tail_.append(rem);
    } else {
        const std::size_t drop = (tail_.size() + rem.size()) - spec_.tail_bytes;
        tail_.erase(0, drop);
        tail_.append(rem);
    }
}

std::string BoundedOutputCapture::finish() const {
    if (!truncated()) {
        std::string whole;
        whole.reserve(head_.size() + tail_.size());
        whole.append(head_);
        whole.append(tail_);
        return whole;
    }

    if (spec_.project_shell_marker && spec_.head_bytes > 0 && spec_.tail_bytes > 0) {
        const std::uint64_t first = static_cast<std::uint64_t>(spec_.head_bytes) + 1ULL;
        const std::uint64_t last = total_bytes_ - static_cast<std::uint64_t>(spec_.tail_bytes);
        const std::uint64_t omitted = last - first + 1ULL;
        std::ostringstream oss;
        oss << head_
            << "\n[project_shell: bytes " << first << "-" << last << " of " << total_bytes_
            << " were left out here; a result holds the first " << spec_.head_bytes
            << " and the last " << spec_.tail_bytes << ". Read them with: " << command_hint_
            << " | tail -c +" << first << " | head -c " << omitted
            << ", or a smaller range of them]\n"
            << tail_;
        return oss.str();
    }

    if (spec_.tail_cut_marker && spec_.head_bytes == 0 && spec_.tail_bytes > 0) {
        return "[earlier output cut]\n" + tail_;
    }

    if (spec_.tail_bytes == 0) {
        return head_ + "\n[output truncated]";
    }

    return head_ + "\n[output truncated]\n" + tail_;
}

std::shared_ptr<WalledProcessBackend> make_os_walled_process_backend() {
    return std::make_shared<DefaultOsWalledProcessBackend>();
}

Status resolve_pinned_helper_dir(const std::string& configured_dir, std::string& out_dir) {
    out_dir.clear();
    if (!configured_dir.empty()) {
        return verify_trusted_helper_directory_path(fs::path(configured_dir), out_dir);
    }

    std::string self;
    if (Status st = core::platform::self_path(self); !st.ok() || self.empty()) {
        return Status{Code::not_found, st.os_error, "pinned helper dir: self_path unavailable"};
    }
    return helper_dir_beside(self, out_dir);
}

namespace {

bool holds_file(const fs::path& path) {
    std::error_code ec;
    return fs::is_regular_file(path, ec) && !ec;
}

// An empty directory, or one with other things in it, is no helper directory.
bool holds_a_helper(const fs::path& dir) {
    std::error_code ec;
    for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
        // The app's own are named nexus- (nexus-cairn, -config, -roadmap, -sandbox, -tools), the fleet's nova-.
        const std::string name = it->path().filename().string();
        if (name.rfind("nova-", 0) == 0 || name.rfind("nexus-", 0) == 0) return true;
    }
    return false;
}

}  // namespace

Status helper_dir_beside(const std::string& program_path, std::string& out_dir) {
    out_dir.clear();
    const fs::path exe_dir = fs::path(program_path).parent_path();
    if (exe_dir.filename() == "MacOS" && exe_dir.parent_path().filename() == "Contents") {
        const fs::path contents = exe_dir.parent_path();
        for (const fs::path& cand : {contents / "Resources" / "bin", contents / "bin", contents.parent_path() / "bin"}) {
            if (holds_a_helper(cand) && verify_trusted_helper_directory_path(cand, out_dir).ok()) {
                return Status{};
            }
        }
    }
    return verify_trusted_helper_directory_path(exe_dir, out_dir);
}

std::string WalledProcessRunner::helper_dir_of(const std::string& helper_name) const {
    if (!is_valid_single_segment(helper_name)) return {};
    // The fleet's own nova-fleet, the plays every other caller runs, unless the operator named the directory.
    const bool login_first = helper_name == "nova-fleet" && cfg_.pinned_helper_dir.empty();
    const std::string& pinned = resolved_helper_dir_;
    const std::string& login = cfg_.login_helper_dir;
    for (const std::string* dir : {login_first ? &login : &pinned, login_first ? &pinned : &login}) {
        if (!dir->empty() && holds_file(fs::path(*dir) / helper_name)) return *dir;
    }
    return {};
}

std::string WalledProcessRunner::missing_helper(const std::string& helper_name) const {
    std::string looked = resolved_helper_dir_;
    if (!cfg_.login_helper_dir.empty()) looked += (looked.empty() ? "" : " and ") + cfg_.login_helper_dir;
    return "no " + helper_name + " on this machine" + (looked.empty() ? std::string() : " (looked in " + looked + ")");
}

Status validate_pinned_helper_binary(const std::string& pinned_dir,
                                     std::string_view helper_name,
                                     std::string& out_binary_path) {
    out_binary_path.clear();
    std::string trusted_dir;
    if (Status ds = verify_trusted_helper_directory_path(fs::path(pinned_dir), trusted_dir); !ds.ok()) {
        return ds;
    }
    if (!is_valid_single_segment(helper_name)) {
        return Status{Code::invalid, 0, "pinned helper refused: helper_name must be a single path segment"};
    }

    const fs::path candidate = fs::path(trusted_dir) / std::string(helper_name);
#if !defined(_WIN32)
    struct stat lst{};
    if (::lstat(candidate.c_str(), &lst) != 0) {
        return Status{Code::not_found, errno, "pinned helper refused: helper binary not found in pinned directory"};
    }
    if (S_ISLNK(lst.st_mode)) {
        return Status{Code::invalid, 0, "pinned helper refused: symlink helper binary rejected"};
    }
    if (!S_ISREG(lst.st_mode)) {
        return Status{Code::invalid, 0, "pinned helper refused: helper is not a regular file"};
    }
    const uid_t euid = ::geteuid();
    if (lst.st_uid != euid && lst.st_uid != 0) {
        return Status{Code::invalid, 0, "pinned helper refused: untrusted helper binary owner"};
    }
    if ((lst.st_mode & (S_IWGRP | S_IWOTH)) != 0) {
        return Status{Code::invalid, 0, "pinned helper refused: helper binary is group- or world-writable"};
    }
    if ((lst.st_mode & (S_IXUSR | S_IXGRP | S_IXOTH)) == 0 || ::access(candidate.c_str(), X_OK) != 0) {
        return Status{Code::invalid, 0, "pinned helper refused: helper binary is not executable"};
    }
#else
    {
        std::error_code st_ec;
        const fs::file_status fst = fs::symlink_status(candidate, st_ec);
        if (st_ec || fst.type() == fs::file_type::not_found) {
            return Status{Code::not_found, 0, "pinned helper refused: helper binary not found in pinned directory"};
        }
        if (fs::is_symlink(fst) || !fs::is_regular_file(fst)) {
            return Status{Code::invalid, 0, "pinned helper refused: helper must be a regular non-symlink file"};
        }
    }
#endif
    std::error_code ec;
    const fs::path canon_bin = fs::canonical(candidate, ec);
    if (ec || canon_bin.empty()) {
        return Status{Code::invalid, 0, "pinned helper refused: canonicalization failed"};
    }
    const std::string clean_bin = normalize_clean_path(canon_bin);
    if (!is_same_or_under(clean_bin, trusted_dir) || clean_bin == trusted_dir) {
        return Status{Code::invalid, 0, "pinned helper refused: resolved helper escaped pinned directory"};
    }
    out_binary_path = clean_bin;
    return Status{};
}

std::string format_walled_timeout_message(std::uint64_t timeout_ms) {
    const std::uint64_t secs = std::max<std::uint64_t>(1ULL, (timeout_ms + 999ULL) / 1000ULL);
    return "Timed out after " + std::to_string(secs) + " s";
}

struct WalledProcessRunner::StreamHub {
    struct ChunkItem {
        std::uint64_t run_seq = 0;
        AsyncConnectionTag conn;
        std::string ai_key;
        WalledStreamKind stream = WalledStreamKind::Stdout;
        std::string text;
        std::function<void(WalledStreamKind, std::string_view)> callback;
    };

    std::mutex mu;
    bool closed = false;
    std::atomic<std::uint64_t> next_run_seq{0};
    std::deque<ChunkItem> queue;
    std::set<std::uint64_t> retired_runs;
    std::deque<std::uint64_t> retired_order;

    void retire_locked(std::uint64_t run_seq) {
        if (retired_runs.insert(run_seq).second) {
            retired_order.push_back(run_seq);
            while (retired_order.size() > 4096) {
                retired_runs.erase(retired_order.front());
                retired_order.pop_front();
            }
        }
    }

    void retire_and_purge_locked(std::uint64_t run_seq) {
        retire_locked(run_seq);
        for (auto it = queue.begin(); it != queue.end();) {
            if (it->run_seq == run_seq) {
                it = queue.erase(it);
            } else {
                ++it;
            }
        }
    }
};

struct WalledProcessRunner::Link {
    std::shared_mutex mu;
    const WalledProcessRunner* runner = nullptr;
};

WalledProcessRunner::WalledProcessRunner(AsyncJobCoordinator& coordinator, WalledRunnerConfig config)
    : coordinator_(coordinator),
      cfg_(std::move(config)),
      backend_(cfg_.backend ? cfg_.backend : make_os_walled_process_backend()),
      stream_hub_(std::make_shared<StreamHub>()),
      link_(std::make_shared<Link>()) {
    helper_dir_status_ = resolve_pinned_helper_dir(cfg_.pinned_helper_dir, resolved_helper_dir_);
    helper_pins_ = std::make_shared<HelperPins>(helper_dir_status_.ok() ? resolved_helper_dir_ : std::string());
    link_->runner = this;
}

WalledProcessRunner::~WalledProcessRunner() {
    {
        // A job that starts after this builds no plan: it ends with an error, never touches a dead runner.
        std::unique_lock<std::shared_mutex> lk(link_->mu);
        link_->runner = nullptr;
    }
    if (stream_hub_) {
        std::lock_guard<std::mutex> lk(stream_hub_->mu);
        stream_hub_->closed = true;
        stream_hub_->queue.clear();
    }
}

std::uint64_t WalledProcessRunner::now_ms() const {
    if (cfg_.clock_ms) return cfg_.clock_ms();
    return 0ULL;
}

Status SeatWallBuilder::wrap_broker_argv(const BrokerWallRequest&, std::vector<std::string>&,
                                         std::vector<std::string>&, std::vector<int>&) const {
    return Status{Code::invalid, 0, "broker wall refused: this wall builder has no broker wall"};
}

Status WalledProcessRunner::resolve_seat(const WalledRunRequest& req, WalledSeatConfig& out) const {
    if (req.caller_ai.empty() || has_nul(req.caller_ai) ||
        req.caller_ai == "server" || !is_valid_single_segment(req.caller_ai)) {
        return Status{Code::invalid, 0, "walled runner refused: missing or invalid caller_ai"};
    }
    const SeatConfigLookup& lookup = req.mode == WalledRunMode::BrokerOwned && cfg_.broker_caller_lookup
                                         ? cfg_.broker_caller_lookup
                                         : cfg_.seat_lookup;
    if (!lookup) {
        return Status{Code::invalid, 0, "wall refused: no server seat lookup installed"};
    }
    std::optional<WalledSeatConfig> seat = lookup(req.caller_ai, req.conn);
    if (!seat.has_value() || seat->seat_name != req.caller_ai) {
        return Status{Code::invalid, 0, "wall refused: unknown or unbound caller seat/session"};
    }
    out = std::move(*seat);
    if (cfg_.wall_builder != nullptr) {
        out.sibling_homes = cfg_.wall_builder->sibling_homes_of(out.seat_name);
        out.written_dirs = cfg_.wall_builder->written_dirs_of(out.seat_name);
    }
    return Status{};
}

// nexus_secrets exec, the admin's own command with the values it named: as v1's, a short value is handed over like any other,
// and the words of its arguments are the admin's own. What it prints is still redacted.
static bool is_admin_exec(const WalledRunRequest& req) {
    return req.mode == WalledRunMode::AdminUnwalled && !req.secret_names.empty();
}

Status WalledProcessRunner::prepare_request(const WalledRunRequest& req, const WalledSeatConfig& seat,
                                            WalledPreparedSpawn& out_prepared) const {
    out_prepared = WalledPreparedSpawn{};
    out_prepared.mode = req.mode;
    out_prepared.resolved_session_id = seat.session_id.empty() ? std::string("0") : seat.session_id;

    for (const std::string& sec_name : req.secret_names) {
        if (!is_valid_env_identifier(sec_name)) {
            return Status{Code::invalid, 0, "walled runner refused: invalid injected secret variable name"};
        }
        if (is_forbidden_secret_env_name(sec_name)) {
            return Status{Code::invalid, 0, "walled runner refused: forbidden injected secret variable name: " + sec_name};
        }
    }
    if (!req.secret_names.empty() && !req.fetch_secrets) {
        return Status{Code::invalid, 0, "walled runner refused: secrets named with no way to fetch them"};
    }

    if (req.server_helper && req.mode != WalledRunMode::PinnedHelper) {
        return Status{Code::invalid, 0, "walled runner refused: only a pinned helper is the server's own run"};
    }
    if (!req.pinned_helper_net_tcp.empty() && req.mode != WalledRunMode::PinnedHelper) {
        return Status{Code::invalid, 0,
                      "walled runner refused: pinned_helper_net_tcp is valid only for PinnedHelper"};
    }
    for (const std::string& pstr : req.pinned_helper_net_tcp) {
        if (pstr.empty() || pstr.size() > 5) {
            return Status{Code::invalid, 0, "walled runner refused: invalid pinned_helper_net_tcp port"};
        }
        unsigned pv = 0;
        for (char c : pstr) {
            if (c < '0' || c > '9') {
                return Status{Code::invalid, 0, "walled runner refused: invalid pinned_helper_net_tcp port"};
            }
            pv = pv * 10u + static_cast<unsigned>(c - '0');
        }
        if (pv == 0u || pv > 65535u || pv == 22u) {
            return Status{Code::invalid, 0, "walled runner refused: forbidden or out-of-range pinned_helper_net_tcp port"};
        }
    }
    out_prepared.stdin_data = req.stdin_data;

    // Item 2: untrusted_env is completely refused for PinnedHelper, AdminUnwalled, and admin SeatWorkspace;
    // for walled non-admin SeatWorkspace, only the explicit positive allow-list of safe variables is permitted.
    if ((req.mode != WalledRunMode::SeatWorkspace || seat.is_admin) && !req.untrusted_env.empty()) {
        return Status{Code::invalid, 0,
                      "walled runner refused: untrusted_env is forbidden in unwalled or pinned-helper runs"};
    }
    for (const std::string& kv : req.untrusted_env) {
        if (has_nul(kv)) {
            return Status{Code::invalid, 0, "walled runner refused: untrusted environment entry contains NUL"};
        }
        const std::size_t eq = kv.find('=');
        if (eq == std::string::npos || eq == 0) {
            return Status{Code::invalid, 0, "walled runner refused: untrusted environment entry missing NAME=value"};
        }
        const std::string_view name = std::string_view(kv).substr(0, eq);
        if (!is_valid_env_identifier(name) || is_forbidden_untrusted_env_name(name) ||
            !is_allowed_walled_untrusted_env_name(name)) {
            return Status{Code::invalid, 0,
                          "walled runner refused: untrusted environment variable not on allow-list: " + std::string(name)};
        }
    }

    const wall::SecretDetector& detector =
        cfg_.secret_detector != nullptr ? *cfg_.secret_detector : wall::default_secret_detector();
    const std::string state_clean = canonical_or_weak(cfg_.state_dir);

    auto build_walled_seat_spawn = [&](std::vector<std::string> full_argv,
                                       const std::vector<std::string>& extra_ro_dirs,
                                       const std::vector<std::string>& env_for_wall,
                                       const std::vector<std::string>& helper_net_tcp) -> Status {
        if (cfg_.wall_builder == nullptr) {
#if defined(_WIN32)
            return Status{Code::invalid, 0, "wall refused: no walled process runner on this platform"};
#else
            return Status{Code::invalid, 0, "wall refused: no seat wall builder installed"};
#endif
        }
        if (seat.rw_roots.empty()) {
            return Status{Code::invalid, 0, "wall refused: seat has no configured writable workspace root"};
        }

        const std::vector<std::string> login_homes = detect_login_homes(seat.account_home);
        // As for its harness (wall_enforcer.cpp place_keep_out): a kept-out place that is or holds a directory of the AI's own
        // is a mistake in ais.json, and nothing is run.
        std::vector<wall::OwnDirectory> own = {{"project directory", seat.rw_roots.front()}, {"account's home", seat.account_home}};
        for (std::size_t i = 1; i < seat.rw_roots.size(); ++i) own.emplace_back("directory to write in", seat.rw_roots[i]);
        if (std::string why = wall::kept_out_refusal(seat.keep_out, own); !why.empty()) return Status{Code::invalid, 0, std::move(why)};
        std::vector<std::string> keep_out_clean;
        for (const std::string& ko : seat.keep_out) {
            if (const std::string c = canonical_or_weak(ko); !c.empty()) keep_out_clean.push_back(c);
        }
        std::vector<std::string> deny_write_clean;
        deny_write_clean.reserve(seat.deny_write.size());
        for (const std::string& dw : seat.deny_write) {
            const std::string c = canonical_or_weak(dw);
            if (!c.empty()) deny_write_clean.push_back(c);
        }

        std::vector<VerifiedRoot> rw_verified;
        for (const std::string& raw_rw : seat.rw_roots) {
            if (raw_rw.empty() || has_nul(raw_rw) || !fs::path(raw_rw).is_absolute()) {
                return Status{Code::invalid, 0, "wall refused: seat rw_root must be absolute"};
            }
            if (path_is_leaf_symlink(fs::path(raw_rw))) {
                return Status{Code::invalid, 0, "wall refused: seat rw_root cannot be a symlink"};
            }
            const std::string canon_rw = canonical_or_weak(raw_rw);
            if (Status st = check_personal_and_core_floor(
                    canon_rw, /*is_write=*/true, state_clean, seat.seat_name, login_homes, keep_out_clean);
                !st.ok()) {
                return st;
            }
            rw_verified.push_back(VerifiedRoot{fs::path(raw_rw).lexically_normal(), canon_rw});
        }

        std::vector<VerifiedRoot> rw_and_ro_verified = rw_verified;
        std::vector<std::string> effective_ro;
        std::vector<std::string> read_roots = seat.ro_roots;
        std::vector<std::string> writes;
        if (!req.server_ro_roots.empty()) {
            for (const VerifiedRoot& r : rw_verified) writes.push_back(r.canonical);
            for (const std::string& w : seat.ai_writes) {
                if (std::string c = canonical_or_weak(w); !c.empty()) writes.push_back(std::move(c));
            }
        }
        for (const std::string& named : req.server_ro_roots) {
            // One the seat already reaches adds nothing (and would nest a read grant in a write grant).
            if (named.empty() || has_nul(named) || !fs::path(named).is_absolute()) {
                return Status{Code::invalid, 0, "wall refused: server read root must be absolute"};
            }
            const auto written = [&](const std::string& path) {
                return std::any_of(rw_verified.begin(), rw_verified.end(),
                                   [&](const VerifiedRoot& r) { return is_same_or_under(path, r.canonical); });
            };
            fs::path end;
            const bool past = resolve_past(named, writes, end);
            // The walk's own end is what is granted, never what the name gives a moment later.
            const std::string canon = past ? normalize_clean_path(end) : canonical_or_weak(named);
            if (!past && !written(canon)) {
                return Status{Code::invalid, 0,
                              "wall refused: " + named + " goes through a link in a directory the AI writes, out of it"};
            }
            const bool reached = written(canon) || std::any_of(seat.ro_roots.begin(), seat.ro_roots.end(), [&](const std::string& r) {
                return is_same_or_under(canon, canonical_or_weak(r));
            });
            if (!reached) read_roots.push_back(canon);
        }
        for (const std::string& raw_ro : read_roots) {
            if (raw_ro.empty() || has_nul(raw_ro) || !fs::path(raw_ro).is_absolute()) {
                return Status{Code::invalid, 0, "wall refused: seat ro_root must be absolute"};
            }
            if (path_is_leaf_symlink(fs::path(raw_ro))) {
                return Status{Code::invalid, 0, "wall refused: seat ro_root cannot be a symlink"};
            }
            const std::string canon_ro = canonical_or_weak(raw_ro);
            if (Status st = check_personal_and_core_floor(
                    canon_ro, /*is_write=*/false, state_clean, seat.seat_name, login_homes, keep_out_clean);
                !st.ok()) {
                return st;
            }
            rw_and_ro_verified.push_back(VerifiedRoot{fs::path(raw_ro).lexically_normal(), canon_ro});
            effective_ro.push_back(canon_ro);
        }

        std::vector<std::string> effective_rw;
        if (req.narrow_rw_paths.empty()) {
            for (const VerifiedRoot& r : rw_verified) effective_rw.push_back(r.canonical);
        } else {
            for (const std::string& requested_rw : req.narrow_rw_paths) {
                std::string confined;
                if (Status cs = confine_requested_path(requested_rw, rw_verified, /*is_write=*/true,
                                                       state_clean, seat.seat_name, login_homes,
                                                       keep_out_clean, confined);
                    !cs.ok()) {
                    return cs;
                }
                for (const std::string& dw : deny_write_clean) {
                    if (is_same_or_under(confined, dw)) {
                        return Status{Code::invalid, 0, "wall refused: writable path lies inside seat deny_write"};
                    }
                }
                effective_rw.push_back(std::move(confined));
            }
        }

        if (!req.narrow_ro_paths.empty()) {
            effective_ro.clear();
            for (const std::string& requested_ro : req.narrow_ro_paths) {
                std::string confined;
                if (Status cs = confine_requested_path(requested_ro, rw_and_ro_verified, /*is_write=*/false,
                                                       state_clean, seat.seat_name, login_homes,
                                                       keep_out_clean, confined);
                    !cs.ok()) {
                    return cs;
                }
                effective_ro.push_back(std::move(confined));
            }
        }
        for (const std::string& extra_ro : extra_ro_dirs) {
            if (!extra_ro.empty() &&
                std::find(effective_ro.begin(), effective_ro.end(), extra_ro) == effective_ro.end()) {
                effective_ro.push_back(extra_ro);
            }
        }

        std::string confined_cwd = effective_rw.front();
        if (!req.working_directory.empty()) {
            if (Status cs = confine_requested_path(req.working_directory, rw_and_ro_verified, /*is_write=*/false,
                                                   state_clean, seat.seat_name, login_homes,
                                                   keep_out_clean, confined_cwd);
                !cs.ok()) {
                return cs;
            }
        }

        SeatWallRequest wreq;
        wreq.seat_name = seat.seat_name;
        wreq.account_home = seat.account_home;
        wreq.working_directory = confined_cwd;
        wreq.rw_paths = std::move(effective_rw);
        wreq.ro_paths = std::move(effective_ro);
        wreq.keep_out = seat.keep_out;
        wreq.deny_write = seat.deny_write;
        wreq.sibling_homes = seat.sibling_homes;
        wreq.written_dirs = seat.written_dirs;
        wreq.own_command = req.own_command;
        wreq.stand_in_dir = req.stand_in_dir;
        wreq.own_harness_reads = req.own_harness_reads;
        if (req.mode == WalledRunMode::PinnedHelper) wreq.session_notes_dir = req.session_notes_dir;
        wreq.wall_line = &out_prepared.wall_line;
        if (req.mode == WalledRunMode::PinnedHelper) {
            wreq.net_tcp = helper_net_tcp;
        } else if (req.inherit_session_net_tcp) {
            wreq.net_tcp = seat.net_tcp;
        }

        std::vector<std::string> plan_env = env_for_wall;
        std::vector<int> preserve_fds;
        PreparedFdCloser fd_guard;
        Status ws = cfg_.wall_builder->wrap_seat_argv(wreq, full_argv, plan_env, preserve_fds);
        fd_guard.fds = std::move(preserve_fds);
        if (!ws.ok()) {
            return ws;
        }

        out_prepared.unwalled = false;
        out_prepared.argv = std::move(full_argv);
        out_prepared.base_environment = std::move(plan_env);
        out_prepared.working_directory = std::move(confined_cwd);
        out_prepared.net_tcp = wreq.net_tcp;
        out_prepared.preserve_fds = std::move(fd_guard.fds);
        fd_guard.fds.clear();
        return Status{};
    };

    if (req.mode != WalledRunMode::BrokerOwned &&
        (!req.broker_grant.read_dirs.empty() || !req.broker_grant.net_tcp.empty() || req.broker_before ||
         req.broker_after || req.broker_key_secret || !req.broker_secret_files.empty() || req.broker_stdio || req.own_room)) {
        return Status{Code::invalid, 0, "walled runner refused: a broker grant is for BrokerOwned runs only"};
    }

    if (!req.own_command && (req.at_start || req.at_end || !req.server_read_dirs.empty() || !req.stand_in_dir.empty() ||
                             !req.own_harness_reads.empty())) {
        return Status{Code::invalid, 0, "walled runner refused: these grants are for an AI's own command only"};
    }
    if (req.own_command && req.mode != WalledRunMode::SeatWorkspace) {
        return Status{Code::invalid, 0, "walled runner refused: an AI's own command runs in its seat's workspace only"};
    }
    out_prepared.own_command = req.own_command;
    out_prepared.one_stream = req.own_command;
    out_prepared.whole_tree = req.own_command;

    switch (req.mode) {
        case WalledRunMode::BrokerOwned: {
            // The broker's own run: the seat above proved who asked (from the connection), and nothing of the
            // seat is granted. No caller environment, no seat paths, no working directory but the scratch one.
            if (!req.untrusted_env.empty()) {
                return Status{Code::invalid, 0, "broker wall refused: untrusted_env is forbidden in a broker run"};
            }
            if (!req.narrow_rw_paths.empty() || !req.narrow_ro_paths.empty() || !req.working_directory.empty() ||
                req.inherit_session_net_tcp) {
                return Status{Code::invalid, 0, "broker wall refused: a broker run takes no seat paths or seat network"};
            }
            if (req.argv.empty() || req.argv[0].empty() || !fs::path(req.argv[0]).is_absolute()) {
                return Status{Code::invalid, 0, "broker wall refused: program path must be absolute"};
            }
            for (const std::string& a : req.argv) {
                if (has_nul(a)) return Status{Code::invalid, 0, "broker wall refused: argv contains NUL"};
            }
            for (const auto& f : req.broker_secret_files) {
                if (f.file.empty() || f.file == "." || f.file == ".." || f.file.find_first_of("/\\") != std::string::npos ||
                    has_nul(f.file) || has_nul(f.value.view_utf8())) {
                    return Status{Code::invalid, 0, "broker wall refused: a secret file's name or value"};
                }
                for (const std::string& a : req.argv) {
                    if (!f.value.empty() && a.find(f.value.view_utf8()) != std::string::npos) {
                        return Status{Code::invalid, 0, "broker wall refused: the secret " + f.name + " is in argv"};
                    }
                }
            }
            if (cfg_.wall_builder == nullptr) {
                return Status{Code::invalid, 0, "broker wall refused: no wall builder installed"};
            }
            if (cfg_.broker_root.empty() || has_nul(cfg_.broker_root) || !fs::path(cfg_.broker_root).is_absolute() ||
                path_is_leaf_symlink(fs::path(cfg_.broker_root))) {
                return Status{Code::invalid, 0, "broker wall refused: no broker_root configured"};
            }
            const std::string broker_clean = canonical_or_weak(cfg_.broker_root);
            if (broker_clean.empty() || is_root_path(broker_clean) ||
                (!state_clean.empty() && is_same_or_under(state_clean, broker_clean))) {
                return Status{Code::invalid, 0, "broker wall refused: broker_root may not be or contain state_dir"};
            }
            const std::string runs_clean = broker_clean + "/runs";
            std::vector<std::string> read_dirs;
            for (const std::string& raw : req.broker_grant.read_dirs) {
                if (raw.empty() || has_nul(raw) || !fs::path(raw).is_absolute() ||
                    path_is_leaf_symlink(fs::path(raw))) {
                    return Status{Code::invalid, 0, "broker wall refused: a granted directory must be absolute"};
                }
                const std::string c = canonical_or_weak(raw);
                if (c.empty() || !is_same_or_under(c, broker_clean) || c == broker_clean ||
                    is_same_or_under(c, runs_clean)) {
                    return Status{Code::invalid, 0,
                                  "broker wall refused: a granted directory must lie inside broker_root, outside runs/"};
                }
                read_dirs.push_back(c);
            }
            for (const std::string& tok : req.broker_grant.net_tcp) {
                if (!is_tcp_port_token(tok)) {
                    return Status{Code::invalid, 0, "broker wall refused: net_tcp entry is not a TCP port: " + tok};
                }
            }

            std::string scratch;
            if (Status ms = make_broker_scratch(broker_clean, seat.seat_name, scratch); !ms.ok()) return ms;
            ScratchDirOwner scratch_guard(scratch);

            BrokerWallRequest breq;
            breq.run_name = seat.seat_name;
            breq.scratch_dir = scratch;
            breq.read_dirs = read_dirs;
            breq.net_tcp = req.broker_grant.net_tcp;

            std::vector<std::string> full_argv = req.argv;
            std::vector<std::string> plan_env;
            for (const std::string& kv : req.server_env) {
                const std::size_t eq = kv.find('=');
                if (eq != std::string::npos && eq > 0 && !has_nul(kv)) {
                    const std::string_view name = std::string_view(kv).substr(0, eq);
                    if (!is_forbidden_untrusted_env_name(name)) {
                        set_or_replace_env(plan_env, name, std::string_view(kv).substr(eq + 1));
                    }
                }
            }
            // Row 1.12 part 5: a key the program reads as a file (place_broker_key, filled on the worker). Its place is
            // named to the program in its environment: NEXUS_BROKER_KEY_FD on Linux, NEXUS_BROKER_KEY_FILE elsewhere.
            const bool with_key = static_cast<bool>(req.broker_key_secret);
            std::vector<int> preserve_fds;
#if defined(__linux__)
            // The child's key descriptor: a number held open here while the wall is planned, so no descriptor the
            // plan keeps (its plan memfd above all) can take it; kept across the wall's close-all, never mapped from
            // this placeholder.
            core::platform::Handle key_slot;
            if (with_key) {
                const int ph = ::open("/dev/null", O_RDONLY | O_CLOEXEC);
                if (ph < 0) return Status{Code::os, errno, "broker wall refused: no descriptor for the key"};
                key_slot = core::platform::Handle(ph);
                preserve_fds.push_back(ph);
                set_or_replace_env(plan_env, "NEXUS_BROKER_KEY_FD", std::to_string(ph));
            }
#else
            if (with_key) {
                out_prepared.key_file = scratch + "/login-key";
                if (out_prepared.key_file.find_first_of("\"'\n\\") != std::string::npos) {
                    return Status{Code::invalid, 0, "broker wall refused: the scratch path cannot be quoted for ssh"};
                }
                set_or_replace_env(plan_env, "NEXUS_BROKER_KEY_FILE", "\"" + out_prepared.key_file + "\"");
            }
#endif
            PreparedFdCloser fd_guard;
            Status ws = cfg_.wall_builder->wrap_broker_argv(breq, full_argv, plan_env, preserve_fds);
            fd_guard.fds = std::move(preserve_fds);
            if (!ws.ok()) {
#if defined(__linux__)
                if (key_slot.valid()) {
                    const int ph = static_cast<int>(key_slot.get());
                    fd_guard.fds.erase(std::remove(fd_guard.fds.begin(), fd_guard.fds.end(), ph), fd_guard.fds.end());
                }
#endif
                return ws;
            }
#if defined(__linux__)
            if (with_key) {
                const int ph = static_cast<int>(key_slot.get());
                fd_guard.fds.erase(std::remove(fd_guard.fds.begin(), fd_guard.fds.end(), ph), fd_guard.fds.end());
                out_prepared.key_fd = ph;
            }
#endif

            out_prepared.unwalled = false;
            out_prepared.argv = std::move(full_argv);
            out_prepared.base_environment = std::move(plan_env);
            out_prepared.working_directory = scratch;
            out_prepared.scratch_dir = scratch;
            if (req.broker_stdio) {
                if (!req.broker_stdio->valid()) return Status{Code::closed, 0, "the run's connection is closed"};
                out_prepared.stdio_fd = static_cast<int>(req.broker_stdio->get());
            }
            out_prepared.preserve_fds = std::move(fd_guard.fds);
            fd_guard.fds.clear();
            scratch_guard.dir.clear();  // submit() owns it from here
            return Status{};
        }

        case WalledRunMode::PinnedHelper: {
            for (const std::string& a : req.argv) {
                if (has_nul(a)) return Status{Code::invalid, 0, "pinned helper refused: argument contains NUL"};
            }
            if (!is_valid_single_segment(req.helper_name)) {
                return Status{Code::invalid, 0, "pinned helper refused: helper_name must be a single path segment"};
            }
            std::string helper_dir = helper_dir_of(req.helper_name);
            if (helper_dir.empty()) {
                if (!helper_dir_status_.ok() && cfg_.login_helper_dir.empty()) return helper_dir_status_;
                // A link, or a thing that is no file, is said to be so; what is not there is named with where it was looked for.
                std::error_code there;
                if (resolved_helper_dir_.empty() ||
                    fs::symlink_status(fs::path(resolved_helper_dir_) / req.helper_name, there).type() == fs::file_type::not_found) {
                    return Status{Code::not_found, 0, "pinned helper refused: helper binary not found: " + missing_helper(req.helper_name)};
                }
                helper_dir = resolved_helper_dir_;
            }
            std::string helper_bin;
            if (Status hs = validate_pinned_helper_binary(helper_dir, req.helper_name, helper_bin); !hs.ok()) {
                return hs;
            }
            std::vector<std::string> full_argv;
            full_argv.reserve(1 + req.argv.size());
            full_argv.push_back(helper_bin);
            if (helper_dir == resolved_helper_dir_) out_prepared.pinned_helper_path = helper_bin;  // the login's own is read anew
            for (const std::string& a : req.argv) full_argv.push_back(a);

            std::vector<wall::SecretFinding> findings;
            if (!wall::EnvArgvGuard::check(full_argv, {}, detector, findings)) {
                const std::string detail =
                    findings.empty() ? "secret detected" : (findings[0].location + ": " + findings[0].reason);
                return Status{Code::invalid, 0, "pinned helper refused: EnvArgvGuard rejected " + detail};
            }

            if (req.server_helper && req.working_directory.empty()) {
                return Status{Code::invalid, 0, "pinned helper refused: the server's own run names its directory"};
            }
            if (seat.is_admin || req.server_helper) {
                std::string cwd = req.working_directory;
                if (cwd.empty() && !seat.rw_roots.empty()) cwd = seat.rw_roots[0];
                if (!cwd.empty()) {
                    if (has_nul(cwd) || !fs::path(cwd).is_absolute()) {
                        return Status{Code::invalid, 0, "pinned helper refused: working_directory must be absolute"};
                    }
                    out_prepared.working_directory = canonical_or_weak(cwd);
                }
                out_prepared.unwalled = true;
                out_prepared.argv = std::move(full_argv);
                out_prepared.base_environment = build_scrubbed_unwalled_env(req.server_env);
                for (const std::string& name : req.admin_login_env) {
                    std::string value;
                    if (core::platform::environment_value(name.c_str(), value) && !value.empty() && !has_nul(value)) {
                        set_or_replace_env(out_prepared.base_environment, name, value);
                    }
                }
                return Status{};
            }

            if (!req.admin_login_env.empty()) {
                return Status{Code::invalid, 0, "pinned helper refused: the login's environment is the admin's alone"};
            }

            std::vector<std::string> wall_env;
            for (const std::string& kv : req.server_env) {
                const std::size_t eq = kv.find('=');
                if (eq != std::string::npos && eq > 0 && !has_nul(kv)) {
                    const std::string_view name = std::string_view(kv).substr(0, eq);
                    if (!is_forbidden_untrusted_env_name(name)) {
                        set_or_replace_env(wall_env, name, std::string_view(kv).substr(eq + 1));
                    }
                }
            }
            return build_walled_seat_spawn(std::move(full_argv), {helper_dir}, wall_env, req.pinned_helper_net_tcp);
        }

        case WalledRunMode::AdminUnwalled:
        case WalledRunMode::SeatWorkspace: {
            if (req.argv.empty() || req.argv[0].empty()) {
                return Status{Code::invalid, 0, "wall refused: empty command argv"};
            }
            for (const std::string& a : req.argv) {
                if (has_nul(a)) return Status{Code::invalid, 0, "wall refused: argv contains NUL"};
            }

            std::vector<wall::SecretFinding> findings;
            const std::vector<std::string> scanned = req.own_command ? std::vector<std::string>{} : req.argv;
            if (!is_admin_exec(req) && !wall::EnvArgvGuard::check(scanned, req.untrusted_env, detector, findings)) {
                const std::string detail =
                    findings.empty() ? "secret detected" : (findings[0].location + ": " + findings[0].reason);
                return Status{Code::invalid, 0, "wall refused: EnvArgvGuard rejected " + detail};
            }

            // nexus_secrets exec is the admin AI's and its sub-agents', as in v1; nothing else runs unwalled for those.
            const bool unwalled = seat.is_admin || (seat.of_admin && is_admin_exec(req));
            if (req.mode == WalledRunMode::AdminUnwalled && !unwalled) {
                return Status{Code::invalid, 0, "wall refused: non-admin caller cannot request AdminUnwalled"};
            }

            if (unwalled) {
                if (!fs::path(req.argv[0]).is_absolute()) {
                    return Status{Code::invalid, 0, "wall refused: admin unwalled program path must be absolute"};
                }
                std::string cwd = req.working_directory;
                if (cwd.empty() && !seat.rw_roots.empty()) cwd = seat.rw_roots[0];
                if (!cwd.empty()) {
                    if (has_nul(cwd) || !fs::path(cwd).is_absolute()) {
                        return Status{Code::invalid, 0, "wall refused: working_directory must be absolute"};
                    }
                    out_prepared.working_directory = canonical_or_weak(cwd);
                }
                out_prepared.unwalled = true;
                out_prepared.argv = req.argv;
                out_prepared.base_environment = build_scrubbed_unwalled_env(req.server_env);
                return Status{};
            }

            std::vector<std::string> wall_env = req.untrusted_env;
            for (const std::string& kv : req.server_env) {
                const std::size_t eq = kv.find('=');
                if (eq != std::string::npos && eq > 0 && !has_nul(kv)) {
                    const std::string_view name = std::string_view(kv).substr(0, eq);
                    if (!is_forbidden_untrusted_env_name(name)) {
                        set_or_replace_env(wall_env, name, std::string_view(kv).substr(eq + 1));
                    }
                }
            }
            return build_walled_seat_spawn(req.argv, req.server_read_dirs, wall_env, {});
        }
    }
    return Status{Code::invalid, 0, "wall refused: unknown WalledRunMode"};
}

// Checks the secrets `fetch_secrets` gave at the run's start: exactly the names submit checked, no NUL, and each at
// least the redactor's minimum length (a shorter one could not be scrubbed from the output) unless `short_ones`.
static Status check_fetched_secrets(const std::vector<std::string>& names, bool short_ones,
                                    const std::vector<std::pair<std::string, vault::SecretBytes>>& secrets) {
    if (secrets.size() != names.size()) {
        return Status{Code::invalid, 0, "walled runner refused: fetched secrets do not match the names submitted"};
    }
    for (const auto& [sec_name, sec_val] : secrets) {
        if (std::count(names.begin(), names.end(), sec_name) != 1) {
            return Status{Code::invalid, 0, "walled runner refused: fetched secrets do not match the names submitted"};
        }
        if (has_nul(sec_val.view_utf8())) {
            return Status{Code::invalid, 0, "walled runner refused: injected secret contains NUL byte"};
        }
        const std::size_t min_secret_len = vault::RedactorConfig{}.min_secret_len;
        if (sec_val.empty() || (sec_val.size() < min_secret_len && !short_ones)) {
            return Status{Code::invalid, 0,
                          "walled runner refused: injected secret shorter than redactor minimum length (" +
                              std::to_string(min_secret_len) + " bytes)"};
        }
    }
    return Status{};
}

Status WalledProcessRunner::submit(WalledRunRequest req,
                                   WalledRunCallback on_complete,
                                   std::uint64_t* out_job_id) {
    if (out_job_id != nullptr) *out_job_id = 0;

    static const vault::Redactor kDefaultStructuralRedactor{};
    const vault::Redactor* effective_shared_redactor =
        cfg_.shared_redactor != nullptr ? cfg_.shared_redactor : &kDefaultStructuralRedactor;

    // The whole request is checked now, so a refusal is this call's answer; the plan this builds is released at once.
    // A run may wait for a worker (it is queued past 1,024 busy workers) for as long as others run: it must hold
    // no descriptor meanwhile, so its plan is built again, and its secrets fetched, when it starts. (A broker run's
    // secret is read from the vault at its submit, as only the loop may read it: broker_walled_run.cpp submit_broker_run.)
    std::string resolved_session_id;
    WalledSeatConfig seat;
    {
        WalledPreparedSpawn checked;
        Status ps = resolve_seat(req, seat);
        if (ps.ok()) ps = prepare_request(req, seat, checked);
        if (!ps.ok()) {
            ps.what = scrub_one_shot(ps.what, nullptr, effective_shared_redactor);
            return ps;
        }
        resolved_session_id = checked.resolved_session_id;
        PreparedFdCloser release_now(std::move(checked.preserve_fds));
        ScratchDirOwner remove_now(checked.scratch_dir);
    }

    const std::uint64_t submitted_ms = now_ms();
    const OutputCapSpec cap_spec =
        req.output_cap_override.has_value() ? *req.output_cap_override : OutputCapSpec::for_tool(req.tool_name);
    const std::string cmd_hint = !req.command_hint.empty()
        ? req.command_hint
        : (!req.argv.empty() ? req.argv[0] : req.helper_name);

    struct LiveCancelSlot {
        std::mutex mu;
        bool cancelled = false;
        // WalledRunRequest::may_have_run. Set under this lock, so an end and a start are one after the other.
        std::shared_ptr<std::atomic<bool>> may_have_run;
        AsyncJobSpec::CancelFn fn;
    };
    auto cancel_slot = std::make_shared<LiveCancelSlot>();
    cancel_slot->may_have_run = req.may_have_run ? req.may_have_run : std::make_shared<std::atomic<bool>>(false);

    struct RunState {
        // What the run's start needs: the request (secret names and their fetch, never values) and the runner.
        // The seat is the one submit read on the loop: a worker may not read the engine's sessions, vault or roster.
        WalledRunRequest request;
        WalledSeatConfig seat;
        std::shared_ptr<Link> link;
        // Set at the start, inside the work.
        WalledPreparedSpawn prepared;
        std::shared_ptr<const HelperPins> helper_pins;
        std::function<std::string()> check_before_start;
        std::shared_ptr<PreparedFdCloser> fd_owner;
        std::shared_ptr<ScratchDirOwner> scratch_owner;
        core::platform::Handle key_handle;
        std::vector<std::pair<std::string, vault::SecretBytes>> injected_secrets;
        std::shared_ptr<vault::Redactor> per_run_redactor;  // guarded by out_mu
        std::vector<WalledRunRequest::BrokerSecretFile> secret_files;  // each wipes its value when it goes
        const vault::Redactor* shared_redactor = nullptr;
        std::shared_ptr<WalledProcessBackend> backend;
        std::function<std::uint64_t()> clock_ms;
        std::shared_ptr<StreamHub> stream_hub;
        std::uint64_t run_seq = 0;
        AsyncConnectionTag conn;
        std::string ai_key;
        std::uint64_t timeout_ms = 0;
        std::uint64_t deadline_ms = 0;  // set at the start: clock_ms() + timeout_ms
        std::function<void(WalledStreamKind, std::string_view)> on_output;

        std::mutex out_mu;
        BoundedOutputCapture stdout_cap;
        BoundedOutputCapture stderr_cap;
        std::optional<WalledRunResult> worker_result;

        RunState(OutputCapSpec cap, const std::string& hint)
            : stdout_cap(cap, hint), stderr_cap(cap, hint) {}

        ~RunState() {
            for (auto& [k, v] : injected_secrets) {
                (void)k;
                v.clear();
            }
        }
    };

    const std::uint64_t run_seq = stream_hub_->next_run_seq.fetch_add(1, std::memory_order_relaxed) + 1;
    auto state = std::make_shared<RunState>(cap_spec, cmd_hint);
    state->helper_pins = helper_pins_;
    state->check_before_start = std::move(req.check_before_start);
    state->secret_files = std::move(req.broker_secret_files);
    state->shared_redactor = effective_shared_redactor;
    state->backend = backend_;
    state->clock_ms = cfg_.clock_ms;
    state->stream_hub = stream_hub_;
    state->run_seq = run_seq;
    state->conn = req.conn;
    const std::string owner = req.server_job ? server_job_owner(req.caller_ai) : req.caller_ai;
    state->ai_key = ascii_lower_copy(owner);
    state->timeout_ms = req.timeout_ms;
    state->on_output = std::move(req.on_output);
    state->link = link_;
    state->seat = std::move(seat);
    state->request = req;  // with its fetch_secrets: the start checks the request as submit did

    AsyncJobSpec spec;
    spec.ai_name = owner;
    spec.session_id = resolved_session_id;
    spec.conn = req.conn;
    spec.own_room = req.own_command || req.own_room;
    spec.more_follows = req.more_follows;
    if (!req.tool_name.empty()) {
        spec.tool_name = std::move(req.tool_name);
    } else if (req.mode == WalledRunMode::PinnedHelper && !req.helper_name.empty()) {
        spec.tool_name = req.helper_name;
    } else {
        spec.tool_name = walled_run_mode_name(req.mode);
    }
    // The coordinator's deadline is the same timeout: it counts from the start for a job that waited (async_jobs.h).
    constexpr std::uint64_t kMaxU64 = std::numeric_limits<std::uint64_t>::max();
    spec.started_at_ms = submitted_ms;
    const std::uint64_t reply_within = state->timeout_ms + std::min(req.reply_margin_ms, kMaxU64 - state->timeout_ms);
    spec.deadline_ms = (state->timeout_ms > 0)
        ? ((submitted_ms <= kMaxU64 - reply_within) ? (submitted_ms + reply_within) : kMaxU64)
        : 0ULL;

    std::shared_ptr<StreamHub> hub = stream_hub_;
    spec.on_cancel = [cancel_slot, hub, run_seq]() {
        if (hub) {
            std::lock_guard<std::mutex> hlk(hub->mu);
            hub->retire_and_purge_locked(run_seq);
        }
        AsyncJobSpec::CancelFn fn;
        {
            std::lock_guard<std::mutex> lk(cancel_slot->mu);
            cancel_slot->cancelled = true;
            fn = cancel_slot->fn;
        }
        if (fn) fn();
    };

    spec.work = [state, cancel_slot](const std::atomic<bool>& cancel_requested) -> std::string {
        // The run starts now: its deadline, its plan and its secrets are all taken here, never at submit.
        constexpr std::uint64_t kMax = std::numeric_limits<std::uint64_t>::max();
        Status started;
        if (state->request.at_start) {
            started = state->request.at_start(state->request, state->seat, cancel_requested);
        }
        const std::uint64_t start_ms = state->clock_ms ? state->clock_ms() : 0ULL;
        state->deadline_ms = (state->timeout_ms > 0)
            ? ((start_ms <= kMax - state->timeout_ms) ? (start_ms + state->timeout_ms) : kMax)
            : 0ULL;
        auto refuse_at_start = [&](const std::string& what) -> std::string {
            WalledRunResult res;
            res.ok = false;
            std::shared_ptr<vault::Redactor> red;
            {
                std::lock_guard<std::mutex> lk(state->out_mu);
                red = state->per_run_redactor;
            }
            res.error = scrub_one_shot(what, red.get(), state->shared_redactor);
            for (auto& [k, v] : state->injected_secrets) {
                (void)k;
                v.clear();
            }
            state->injected_secrets.clear();
            state->secret_files.clear();
            if (state->fd_owner) state->fd_owner->close_all();
            if (state->scratch_owner) state->scratch_owner->remove();
            if (started.ok() && state->request.at_end) state->request.at_end(res, cancel_requested);
            std::lock_guard<std::mutex> lk(state->out_mu);
            state->worker_result = std::move(res);
            return "work";
        };
        if (!started.ok()) return refuse_at_start(started.what);
        {
            std::shared_lock<std::shared_mutex> lk(state->link->mu);
            if (state->link->runner == nullptr) return refuse_at_start("walled runner closed before the run started");
            WalledPreparedSpawn prepared;
            if (Status ps = state->link->runner->prepare_request(state->request, state->seat, prepared); !ps.ok()) {
                return refuse_at_start(ps.what);
            }
            state->fd_owner = std::make_shared<PreparedFdCloser>(std::move(prepared.preserve_fds));
            prepared.preserve_fds = state->fd_owner->fds;
            if (!prepared.scratch_dir.empty()) state->scratch_owner = std::make_shared<ScratchDirOwner>(prepared.scratch_dir);
            state->prepared = std::move(prepared);
        }
        if (!state->request.secret_names.empty()) {
            Status fs = state->request.fetch_secrets(state->injected_secrets);
            if (fs.ok()) fs = check_fetched_secrets(state->request.secret_names, is_admin_exec(state->request),
                                                    state->injected_secrets);
            if (!fs.ok()) return refuse_at_start(fs.what);
            vault::RedactorConfig rcfg;
            rcfg.scrub_structural_keys = false;
            auto red = std::make_shared<vault::Redactor>(rcfg);
            for (const auto& [name, val] : state->injected_secrets) {
                if (val.empty()) continue;
                red->add_secret(name, val);
                // One too short for the redactor's own rules, whole wherever it stands, as v1's redact does it.
                if (is_admin_exec(state->request)) red->add_exact(name, val);
            }
            {
                std::lock_guard<std::mutex> lk(state->out_mu);
                state->per_run_redactor = std::move(red);
            }
            if (state->request.mode == WalledRunMode::BrokerOwned) {
                // The words in a broker run's argv are the AI's own (a branch name, a remote command), which v1 passes as
                // they are: a pattern that takes `disk-nova-space-timer-fix` for a key refuses honest calls. What must
                // never be there is a secret the server itself holds for this run, and that is known exactly.
                for (const auto& [name, val] : state->injected_secrets) {
                    for (const std::string& a : state->request.argv) {
                        if (a.find(val.view_utf8()) != std::string::npos) {
                            return refuse_at_start("broker wall refused: the secret " + name + " is in argv");
                        }
                    }
                }
            }
        }

        // A broker run's key (row 1.12 part 5), read here on the worker, before the scrubbers are made so they hide it,
        // and put where the run's argv names it: a sealed 0600 memfd on Linux, a 0600 file in the scratch dir elsewhere.
        Status key_st;
        if (state->request.broker_key_secret) {
            vault::SecretBytes key;
            key_st = state->request.broker_key_secret(key);
            if (key_st.ok() && key.empty()) key_st = Status{Code::invalid, 0, "the run's key is empty"};
            if (key_st.ok()) {
                std::lock_guard<std::mutex> lk(state->out_mu);
                if (!state->per_run_redactor) {
                    vault::RedactorConfig rcfg;
                    rcfg.scrub_structural_keys = false;
                    state->per_run_redactor = std::make_shared<vault::Redactor>(rcfg);
                }
                state->per_run_redactor->add_secret("NEXUS_BROKER_KEY", key);
            }
            if (key_st.ok()) {
                key_st = place_broker_key(state->prepared, key, state->key_handle);
            }
            key.clear();
        }
        for (const auto& f : state->secret_files) {
            if (!key_st.ok()) break;
            if (!f.value.empty()) {
                std::lock_guard<std::mutex> lk(state->out_mu);
                if (!state->per_run_redactor) {
                    vault::RedactorConfig rcfg;
                    rcfg.scrub_structural_keys = false;
                    state->per_run_redactor = std::make_shared<vault::Redactor>(rcfg);
                }
                state->per_run_redactor->add_secret(f.name, f.value);
            }
            key_st = place_secret_file(state->prepared.scratch_dir, f);
        }
        state->secret_files.clear();
        ChainedStreamScrubber out_scrubber(state->per_run_redactor.get(), state->shared_redactor, !state->prepared.own_command);
        ChainedStreamScrubber err_scrubber(state->per_run_redactor.get(), state->shared_redactor, !state->prepared.own_command);

        auto push_scrubbed = [&](WalledStreamKind kind, std::string scrubbed) {
            if (scrubbed.empty()) return;
            {
                std::lock_guard<std::mutex> lk(state->out_mu);
                if (kind == WalledStreamKind::Stdout) {
                    state->stdout_cap.feed(scrubbed);
                } else {
                    state->stderr_cap.feed(scrubbed);
                }
            }
            if (state->on_output && state->stream_hub) {
                std::lock_guard<std::mutex> hlk(state->stream_hub->mu);
                if (!state->stream_hub->closed &&
                    state->stream_hub->retired_runs.count(state->run_seq) == 0) {
                    StreamHub::ChunkItem item;
                    item.run_seq = state->run_seq;
                    item.conn = state->conn;
                    item.ai_key = state->ai_key;
                    item.stream = kind;
                    item.text = std::move(scrubbed);
                    item.callback = state->on_output;
                    state->stream_hub->queue.push_back(std::move(item));
                }
            }
        };

        auto release_post_spawn = [state]() {
            state->key_handle.reset();
            state->prepared.key_parent_fd = -1;
            state->fd_owner->close_all();
            state->prepared.preserve_fds.clear();
            for (auto& [k, v] : state->injected_secrets) {
                (void)k;
                v.clear();
            }
            state->injected_secrets.clear();
        };

        WalledBackendCallbacks bcb;
        bcb.on_spawned = release_post_spawn;
        bcb.now_ms = [state]() -> std::uint64_t {
            return state->clock_ms ? state->clock_ms() : 0ULL;
        };
        bcb.register_live_cancel = [cancel_slot](AsyncJobSpec::CancelFn fn) -> bool {
            std::lock_guard<std::mutex> lk(cancel_slot->mu);
            if (cancel_slot->cancelled) return false;
            cancel_slot->fn = std::move(fn);
            return true;
        };
        bcb.clear_live_cancel = [cancel_slot]() {
            std::lock_guard<std::mutex> lk(cancel_slot->mu);
            cancel_slot->fn = {};
        };
        bcb.on_raw_chunk = [&](WalledStreamKind kind, std::string_view raw) {
            if (kind == WalledStreamKind::Stdout) {
                push_scrubbed(kind, out_scrubber.feed(raw));
            } else {
                push_scrubbed(kind, err_scrubber.feed(raw));
            }
        };

        WalledBackendOutcome bout;
        Status exec_st;
        exec_st = key_st;
        if (exec_st.ok() && !state->prepared.pinned_helper_path.empty()) {
            exec_st = state->helper_pins->verify(state->prepared.pinned_helper_path);
        }
        if (exec_st.ok() && state->check_before_start) {
            if (std::string why = state->check_before_start(); !why.empty()) exec_st = Status{Code::invalid, 0, std::move(why)};
        }
        if (exec_st.ok() && state->request.broker_before) exec_st = state->request.broker_before(state->prepared.scratch_dir, cancel_requested);
        if (exec_st.ok()) {
            {
                std::lock_guard<std::mutex> lk(cancel_slot->mu);
                bout.cancelled = cancel_slot->cancelled;
                if (!bout.cancelled) cancel_slot->may_have_run->store(true);
            }
            if (!bout.cancelled) {
                exec_st = state->backend->execute(
                    state->prepared, state->injected_secrets, state->deadline_ms, cancel_requested, bcb, bout);
                if (!bout.launched) cancel_slot->may_have_run->store(false);
            }
        }
        release_post_spawn();
        if (bout.launched && state->request.broker_stdio) {
            if (state->request.broker_stdio_end) state->request.broker_stdio_end(*state->request.broker_stdio, bout);
            state->request.broker_stdio->reset();
        }
        if (exec_st.ok() && state->request.broker_after && bout.launched && !bout.timed_out && !bout.cancelled) {
            exec_st = state->request.broker_after(state->prepared.scratch_dir, bout, cancel_requested);
        }
        // The program and its group have ended: a broker run's scratch directory goes now.
        if (state->scratch_owner) state->scratch_owner->remove();

        push_scrubbed(WalledStreamKind::Stdout, out_scrubber.finish());
        push_scrubbed(WalledStreamKind::Stderr, err_scrubber.finish());

        WalledRunResult res;
        res.launched = bout.launched;
        res.timed_out = bout.timed_out;
        res.cancelled = bout.cancelled;
        res.exit_code = bout.exit_code;
        res.signaled = bout.signaled;
        {
            std::lock_guard<std::mutex> lk(state->out_mu);
            res.stdout_text = state->stdout_cap.finish();
            res.stderr_text = state->stderr_cap.finish();
            res.stdout_total_bytes = state->stdout_cap.total_bytes();
            res.stderr_total_bytes = state->stderr_cap.total_bytes();
            res.stdout_truncated = state->stdout_cap.truncated();
            res.stderr_truncated = state->stderr_cap.truncated();
        }
        if (!exec_st.ok()) {
            res.ok = false;
            res.error = scrub_one_shot(exec_st.what, state->per_run_redactor.get(), state->shared_redactor);
        } else if (res.timed_out) {
            res.ok = false;
            res.error = format_walled_timeout_message(state->timeout_ms);
        } else if (res.cancelled) {
            res.ok = false;
            res.error = "Cancelled";
        } else {
            res.ok = (res.launched && !res.signaled && res.exit_code == 0);
        }
        res.wall_line = state->prepared.wall_line;
        if (state->request.at_end) state->request.at_end(res, cancel_requested);

        {
            std::lock_guard<std::mutex> lk(state->out_mu);
            state->worker_result = std::move(res);
        }
        return "work";
    };

    spec.make_timeout_reply = []() -> std::string { return "timeout"; };
    spec.make_cancel_reply = []() -> std::string { return "cancel"; };
    spec.make_stop_reply = []() -> std::string { return "stop"; };
    spec.make_error_reply = [](const std::string& err) -> std::string { return "error:" + err; };

    AsyncJobCoordinator* coord_ptr = &coordinator_;
    spec.on_reply = [state, cancel_slot, hub, coord_ptr, cb = std::move(on_complete)](std::string tag) mutable {
        if (hub) {
            std::vector<StreamHub::ChunkItem> pending;
            {
                std::lock_guard<std::mutex> hlk(hub->mu);
                if (!hub->closed && hub->retired_runs.count(state->run_seq) == 0) {
                    for (auto it = hub->queue.begin(); it != hub->queue.end();) {
                        if (it->run_seq == state->run_seq) {
                            pending.push_back(std::move(*it));
                            it = hub->queue.erase(it);
                        } else {
                            ++it;
                        }
                    }
                }
                hub->retire_and_purge_locked(state->run_seq);
            }
            if (tag == "work") {
                for (auto& item : pending) {
                    if (item.callback && coord_ptr->is_connection_active(item.conn) &&
                        !coord_ptr->is_ai_stopped(item.ai_key)) {
                        item.callback(item.stream, item.text);
                    }
                }
            }
        }

        if (!cb) return;

        WalledRunResult final_res;
        {
            std::lock_guard<std::mutex> lk(state->out_mu);
            if (state->worker_result.has_value()) {
                final_res = std::move(*state->worker_result);
            } else {
                final_res.stdout_text = state->stdout_cap.finish();
                final_res.stderr_text = state->stderr_cap.finish();
                final_res.stdout_total_bytes = state->stdout_cap.total_bytes();
                final_res.stderr_total_bytes = state->stderr_cap.total_bytes();
                final_res.stdout_truncated = state->stdout_cap.truncated();
                final_res.stderr_truncated = state->stderr_cap.truncated();
            }
        }

        // The reply may come before the worker's result does.
        final_res.launched = final_res.launched || cancel_slot->may_have_run->load();
        if (tag == "timeout") {
            final_res.ok = false;
            final_res.timed_out = true;
            final_res.error = format_walled_timeout_message(state->timeout_ms);
        } else if (tag == "cancel") {
            final_res.ok = false;
            final_res.cancelled = true;
            final_res.timed_out = false;  // its worker may have come to that since: this is what ended it first
            final_res.error = "Cancelled";
        } else if (tag == "stop") {
            final_res.ok = false;
            final_res.stopped = true;
            final_res.timed_out = false;
            final_res.error = "STOPPED: AI seat was stopped";
        } else if (starts_with(tag, "error:")) {
            final_res.ok = false;
            std::shared_ptr<vault::Redactor> red;
            {
                std::lock_guard<std::mutex> lk(state->out_mu);
                red = state->per_run_redactor;
            }
            final_res.error = scrub_one_shot(std::string_view(tag).substr(6), red.get(), state->shared_redactor);
        }

        cb(std::move(final_res));
    };

    return coordinator_.submit(std::move(spec), out_job_id);
}

std::size_t WalledProcessRunner::drain_stream_chunks() {
    return drain_stream_chunks_internal(std::nullopt);
}

std::size_t WalledProcessRunner::drain_stream_chunks_internal(std::optional<std::uint64_t> only_run_seq) {
    if (!stream_hub_) return 0;
    std::vector<StreamHub::ChunkItem> ready;
    {
        std::lock_guard<std::mutex> lk(stream_hub_->mu);
        if (stream_hub_->closed || stream_hub_->queue.empty()) return 0;
        for (auto it = stream_hub_->queue.begin(); it != stream_hub_->queue.end();) {
            if (stream_hub_->retired_runs.count(it->run_seq) != 0) {
                it = stream_hub_->queue.erase(it);
                continue;
            }
            if (!only_run_seq.has_value() || it->run_seq == *only_run_seq) {
                ready.push_back(std::move(*it));
                it = stream_hub_->queue.erase(it);
            } else {
                ++it;
            }
        }
    }

    std::size_t delivered = 0;
    for (auto& item : ready) {
        if (!item.callback) continue;
        if (!coordinator_.is_connection_active(item.conn)) continue;
        if (coordinator_.is_ai_stopped(item.ai_key)) continue;
        item.callback(item.stream, item.text);
        ++delivered;
    }
    return delivered;
}

}  // namespace nexus::app::engine
