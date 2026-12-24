#include "app/engine/wall_enforcer.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <system_error>

#if !defined(_WIN32)
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pwd.h>
#include <sys/stat.h>
#include <unistd.h>
extern "C" { extern char** environ; }
#endif

#if defined(__linux__)
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace nexus::app::engine {

using core::platform::Code;
using core::platform::Status;
namespace fs = std::filesystem;

namespace {

std::string canonical_clean(const std::string& raw) {
    if (raw.empty()) return {};
    std::error_code ec;
    fs::path p = fs::weakly_canonical(fs::path(raw), ec);
    if (ec) p = fs::path(raw).lexically_normal();
    std::string s = p.generic_string();
    while (s.size() > 1 && s.back() == '/') s.pop_back();
    return s;
}

std::string fold_macos_firmlink(std::string p) {
    while (p.size() > 1 && p.back() == '/') p.pop_back();
    static const std::string kFirmlink = "/System/Volumes/Data";
    if (p == kFirmlink) return "/";
    if (p.size() > kFirmlink.size() && p.compare(0, kFirmlink.size(), kFirmlink) == 0 && p[kFirmlink.size()] == '/') {
        return p.substr(kFirmlink.size());
    }
    return p;
}

std::string ascii_lower(std::string s) {
    for (char& ch : s) {
        if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
    }
    return s;
}

std::string fold_wall_path(const std::string& raw, bool case_fold) {
    if (raw.empty()) return {};
    std::string f = fold_macos_firmlink(raw);
    return case_fold ? ascii_lower(std::move(f)) : f;
}

bool detect_path_case_fold(const std::string& raw) noexcept {
#if !defined(_WIN32) && defined(_PC_CASE_SENSITIVE)
    if (!raw.empty()) {
        std::string cur = fold_macos_firmlink(raw);
        for (int depth = 0; depth < 64 && !cur.empty(); ++depth) {
            errno = 0;
            const long cs = ::pathconf(cur.c_str(), _PC_CASE_SENSITIVE);
            if (cs == 1) return false;
            if (cs == 0) return true;
            if (cur == "/") break;
            const std::size_t slash = cur.rfind('/');
            if (slash == std::string::npos) break;
            cur = (slash == 0) ? std::string("/") : cur.substr(0, slash);
        }
    }
#else
    (void)raw;
#endif
    return PlatformWallEnforcer::kDefaultCaseFold;
}

bool is_same_or_under_raw(const std::string& path, const std::string& base) {
    if (path.empty() || base.empty()) return false;
    if (path == base) return true;
    if (base == "/") return !path.empty() && path[0] == '/';
    return path.size() > base.size() &&
           path.compare(0, base.size(), base) == 0 &&
           path[base.size()] == '/';
}

bool is_same_or_under(const std::string& path,
                      const std::string& base,
                      bool case_fold = PlatformWallEnforcer::kDefaultCaseFold) {
    if (path.empty() || base.empty()) return false;
    return is_same_or_under_raw(fold_wall_path(path, case_fold), fold_wall_path(base, case_fold));
}

bool overlaps_forbidden(const std::string& path,
                        const std::string& forbidden,
                        bool case_fold = PlatformWallEnforcer::kDefaultCaseFold) {
    return is_same_or_under(path, forbidden, case_fold) || is_same_or_under(forbidden, path, case_fold);
}

bool is_valid_single_segment(const std::string& s) {
    if (s.empty() || s == "." || s == "..") return false;
    for (unsigned char c : s) {
        if (c == '/' || c == '\\' || c == '\0' || c < 0x20u || c == 0x7Fu) return false;
    }
    return true;
}

bool has_sensitive_cred_segment(const std::string& path) {
    const std::string c = fold_wall_path(canonical_clean(path), true);
    auto has_suffix_or_infix = [&](const std::string& seg) -> bool {
        std::size_t pos = 0;
        while ((pos = c.find(seg, pos)) != std::string::npos) {
            const std::size_t end = pos + seg.size();
            if (end == c.size() || c[end] == '/') return true;
            pos += 1;
        }
        return false;
    };
    return has_suffix_or_infix("/.ssh") ||
           has_suffix_or_infix("/.nexus/core") ||
           has_suffix_or_infix("/.config/nova-bus") ||
           has_suffix_or_infix("/.config/nova-secrets");
}

Status expected_non_symlink_dir_path(const std::string& raw, std::string& out_expected) {
    if (raw.empty() || raw.find('\0') != std::string::npos || raw[0] != '/') {
        return Status{Code::invalid, 0, "wall refused: write directory must be absolute: " + raw};
    }
    std::string trimmed = raw;
    while (trimmed.size() > 1 && trimmed.back() == '/') trimmed.pop_back();
    if (trimmed == "/") {
        return Status{Code::invalid, 0, "wall refused: cannot grant / as write directory"};
    }
    const std::size_t slash = trimmed.rfind('/');
    if (slash == std::string::npos || slash + 1 >= trimmed.size()) {
        return Status{Code::invalid, 0, "wall refused: invalid write directory path: " + raw};
    }
    const std::string parent_raw = (slash == 0) ? std::string("/") : trimmed.substr(0, slash);
    const std::string leaf = trimmed.substr(slash + 1);
    if (!is_valid_single_segment(leaf)) {
        return Status{Code::invalid, 0, "wall refused: invalid write directory leaf segment: " + raw};
    }
    const std::string c_parent = canonical_clean(parent_raw);
    if (c_parent.empty()) {
        return Status{Code::invalid, 0, "wall refused: cannot canonicalize write directory parent: " + raw};
    }
    out_expected = (c_parent == "/") ? ("/" + leaf) : (c_parent + "/" + leaf);
    return Status{};
}

#if !defined(_WIN32)
constexpr std::size_t kMaxOpenReaperStackFds = 32;

bool is_safe_flag_clear_mode(mode_t m) noexcept {
    return S_ISREG(m) || S_ISDIR(m) || S_ISLNK(m) || S_ISFIFO(m);
}

void clear_apple_entry_flags_nofol(int parent_fd, const char* name) noexcept {
    struct stat st{};
    if (::fstatat(parent_fd, name, &st, AT_SYMLINK_NOFOLLOW) != 0 || !is_safe_flag_clear_mode(st.st_mode)) {
        return;
    }
    int eflags = O_RDONLY | O_NONBLOCK;
#ifdef O_SYMLINK
    eflags |= O_SYMLINK;
#else
    eflags |= O_NOFOLLOW;
#endif
#ifdef O_CLOEXEC
    eflags |= O_CLOEXEC;
#endif
#if defined(__APPLE__)
    const int efd = ::openat(parent_fd, name, eflags);
    if (efd >= 0) {
        (void)::fchflags(efd, 0);
        ::close(efd);
    }
#else
    if (S_ISFIFO(st.st_mode)) {
        const int efd = ::openat(parent_fd, name, eflags);
        if (efd >= 0) ::close(efd);
    }
#endif
}

int open_subdir_nofol_recover(int dir_fd, const char* name, uid_t me, dev_t expected_dev) noexcept {
    int oflags = O_RDONLY | O_DIRECTORY | O_NOFOLLOW;
#ifdef O_CLOEXEC
    oflags |= O_CLOEXEC;
#endif
    int sub_fd = ::openat(dir_fd, name, oflags);
    if (sub_fd < 0 && (errno == EACCES || errno == EPERM)) {
        struct stat est{};
        if (::fstatat(dir_fd, name, &est, AT_SYMLINK_NOFOLLOW) == 0 && S_ISDIR(est.st_mode) &&
            est.st_dev == expected_dev && est.st_uid == me) {
            clear_apple_entry_flags_nofol(dir_fd, name);
#if defined(__linux__)
            int pflags = O_PATH | O_DIRECTORY | O_NOFOLLOW;
#ifdef O_CLOEXEC
            pflags |= O_CLOEXEC;
#endif
            const int pfd = ::openat(dir_fd, name, pflags);
            if (pfd >= 0) {
                struct stat pst{};
                if (::fstat(pfd, &pst) == 0 && S_ISDIR(pst.st_mode) &&
                    pst.st_dev == expected_dev && pst.st_uid == me) {
                    const std::string proc_fd = "/proc/self/fd/" + std::to_string(pfd);
                    (void)::chmod(proc_fd.c_str(), 0700);
                }
                ::close(pfd);
                sub_fd = ::openat(dir_fd, name, oflags);
            }
#elif defined(AT_SYMLINK_NOFOLLOW)
            if (::fchmodat(dir_fd, name, 0700, AT_SYMLINK_NOFOLLOW) == 0) {
                sub_fd = ::openat(dir_fd, name, oflags);
            }
#endif
        }
    }
    if (sub_fd >= 0) {
        struct stat sst{};
        if (::fstat(sub_fd, &sst) != 0 || !S_ISDIR(sst.st_mode)) {
            ::close(sub_fd);
            errno = EPERM;
            return -1;
        }
        if (sst.st_dev != expected_dev) {
            ::close(sub_fd);
            errno = EXDEV;
            return -1;
        }
        if (sst.st_uid != me && me != 0) {
            ::close(sub_fd);
            errno = EPERM;
            return -1;
        }
        if (sst.st_uid == me) {
#if defined(__APPLE__)
            (void)::fchflags(sub_fd, 0);
#endif
            (void)::fchmod(sub_fd, 0700);
        }
    }
    return sub_fd;
}

bool unlinkat_nofol_recover(int dir_fd, const char* name, int flags) noexcept {
    if (::unlinkat(dir_fd, name, flags) == 0 || errno == ENOENT) return true;
    const int first_err = errno;
    if (first_err == EPERM || first_err == EACCES) {
        clear_apple_entry_flags_nofol(dir_fd, name);
        if (::unlinkat(dir_fd, name, flags) == 0 || errno == ENOENT) return true;
    } else {
        errno = first_err;
    }
    return false;
}

void log_stale_tmp_skip(const std::string& base, const std::string& rel, int err) noexcept {
    const std::string full = rel.empty() ? base : (base + "/" + rel);
    std::fprintf(stderr, "nexus wall: skipping unremovable stale tmp entry '%s': %s\n",
                 full.c_str(), std::strerror(err));
}

struct StaleDirFrame {
    int fd = -1;
    std::string rel_path;
    std::vector<std::string> segments;
    std::vector<std::string> pending_subdirs;
    bool scanned = false;
    bool had_unremovable = false;
};

int reopen_frame_from_root(int root_fd, const std::vector<std::string>& segments, uid_t me, dev_t expected_dev) noexcept {
    int cur = ::fcntl(root_fd, F_DUPFD_CLOEXEC, 3);
    if (cur < 0) return -1;
    for (const std::string& seg : segments) {
        const int next = open_subdir_nofol_recover(cur, seg.c_str(), me, expected_dev);
        ::close(cur);
        if (next < 0) return -1;
        cur = next;
    }
    return cur;
}

void drain_stale_tmp_tree(const std::string& stale_canon, const std::atomic<bool>& stop_flag) noexcept {
    const uid_t me = ::geteuid();
    int oflags = O_RDONLY | O_DIRECTORY | O_NOFOLLOW;
#ifdef O_CLOEXEC
    oflags |= O_CLOEXEC;
#endif
    const int root_fd = ::open(stale_canon.c_str(), oflags);
    if (root_fd < 0) return;
    struct stat rst{};
    if (::fstat(root_fd, &rst) != 0 || !S_ISDIR(rst.st_mode) || (rst.st_uid != me && me != 0)) {
        ::close(root_fd);
        return;
    }
    const dev_t root_dev = rst.st_dev;

    std::vector<StaleDirFrame> stack;
    stack.push_back(StaleDirFrame{root_fd, "", {}, {}, false, false});
    std::size_t open_non_root_fds = 0;

    auto close_all = [&]() noexcept {
        for (auto& fr : stack) {
            if (fr.fd >= 0) {
                ::close(fr.fd);
                fr.fd = -1;
            }
        }
        stack.clear();
    };

    while (!stack.empty() && !stop_flag.load(std::memory_order_acquire)) {
        StaleDirFrame& top = stack.back();
        if (top.fd < 0) {
            top.fd = reopen_frame_from_root(stack.front().fd, top.segments, me, root_dev);
            if (top.fd < 0) {
                log_stale_tmp_skip(stale_canon, top.rel_path, errno);
                stack.pop_back();
                if (!stack.empty()) stack.back().had_unremovable = true;
                continue;
            }
            ++open_non_root_fds;
        }

        if (!top.scanned) {
            top.scanned = true;
            const int scan_fd = ::fcntl(top.fd, F_DUPFD_CLOEXEC, 3);
            if (scan_fd < 0) {
                log_stale_tmp_skip(stale_canon, top.rel_path, errno);
                top.had_unremovable = true;
                continue;
            }
            DIR* dirp = ::fdopendir(scan_fd);
            if (dirp == nullptr) {
                const int e = errno;
                ::close(scan_fd);
                log_stale_tmp_skip(stale_canon, top.rel_path, e);
                top.had_unremovable = true;
                continue;
            }
            for (;;) {
                if (stop_flag.load(std::memory_order_acquire)) {
                    ::closedir(dirp);
                    close_all();
                    return;
                }
                errno = 0;
                struct dirent* ent = ::readdir(dirp);
                if (ent == nullptr) {
                    if (errno != 0) {
                        log_stale_tmp_skip(stale_canon, top.rel_path, errno);
                        top.had_unremovable = true;
                    }
                    break;
                }
                if (std::strcmp(ent->d_name, ".") == 0 || std::strcmp(ent->d_name, "..") == 0) continue;
                const std::string entry_rel =
                    top.rel_path.empty() ? std::string(ent->d_name) : (top.rel_path + "/" + ent->d_name);
                struct stat est{};
                if (::fstatat(top.fd, ent->d_name, &est, AT_SYMLINK_NOFOLLOW) != 0) {
                    if (errno != ENOENT) {
                        log_stale_tmp_skip(stale_canon, entry_rel, errno);
                        top.had_unremovable = true;
                    }
                    continue;
                }
                if (est.st_dev != root_dev) {
                    log_stale_tmp_skip(stale_canon, entry_rel, EXDEV);
                    top.had_unremovable = true;
                    continue;
                }
                if (S_ISDIR(est.st_mode)) {
                    top.pending_subdirs.emplace_back(ent->d_name);
                } else {
                    if (!unlinkat_nofol_recover(top.fd, ent->d_name, 0)) {
                        log_stale_tmp_skip(stale_canon, entry_rel, errno);
                        top.had_unremovable = true;
                    }
                }
            }
            ::closedir(dirp);
            continue;
        }

        if (!top.pending_subdirs.empty()) {
            const std::string child_name = std::move(top.pending_subdirs.back());
            top.pending_subdirs.pop_back();
            const std::string child_rel =
                top.rel_path.empty() ? child_name : (top.rel_path + "/" + child_name);
            const int child_fd = open_subdir_nofol_recover(top.fd, child_name.c_str(), me, root_dev);
            if (child_fd < 0) {
                log_stale_tmp_skip(stale_canon, child_rel, errno);
                top.had_unremovable = true;
                continue;
            }
            if (open_non_root_fds >= kMaxOpenReaperStackFds) {
                for (std::size_t idx = 1; idx < stack.size(); ++idx) {
                    if (stack[idx].fd >= 0) {
                        ::close(stack[idx].fd);
                        stack[idx].fd = -1;
                        --open_non_root_fds;
                        break;
                    }
                }
            }
            std::vector<std::string> child_segs = top.segments;
            child_segs.push_back(child_name);
            stack.push_back(StaleDirFrame{child_fd, child_rel, std::move(child_segs), {}, false, false});
            ++open_non_root_fds;
            continue;
        }

        if (stack.size() == 1) {
            close_all();
            return;
        }

        const bool child_unrem = top.had_unremovable;
        const std::string child_rel = top.rel_path;
        const std::string child_leaf = top.segments.empty() ? std::string{} : top.segments.back();
        if (top.fd >= 0) {
            ::close(top.fd);
            top.fd = -1;
            --open_non_root_fds;
        }
        stack.pop_back();

        StaleDirFrame& parent = stack.back();
        if (parent.fd < 0) {
            parent.fd = reopen_frame_from_root(stack.front().fd, parent.segments, me, root_dev);
            if (parent.fd < 0) {
                log_stale_tmp_skip(stale_canon, parent.rel_path, errno);
                parent.had_unremovable = true;
                continue;
            }
            ++open_non_root_fds;
        }
        if (child_unrem) {
            parent.had_unremovable = true;
        } else if (!unlinkat_nofol_recover(parent.fd, child_leaf.c_str(), AT_REMOVEDIR)) {
            log_stale_tmp_skip(stale_canon, child_rel, errno);
            parent.had_unremovable = true;
        }
    }
    close_all();
}
#endif

std::string resolve_os_login_home() {
    if (const char* env_h = std::getenv("HOME"); env_h != nullptr && env_h[0] == '/') {
        return canonical_clean(env_h);
    }
#if !defined(_WIN32)
    struct passwd pwd{};
    struct passwd* res = nullptr;
    char buf[4096];
    if (::getpwuid_r(::geteuid(), &pwd, buf, sizeof(buf), &res) == 0 && res != nullptr &&
        res->pw_dir != nullptr && res->pw_dir[0] == '/') {
        return canonical_clean(res->pw_dir);
    }
#endif
    return {};
}

#if !defined(_WIN32)
Status verify_real_dir_nofol(const std::string& path, bool chmod_0700) {
    if (path.empty() || path[0] != '/') {
        return Status{Code::invalid, 0, "wall refused: write directory must be absolute: " + path};
    }
    struct stat lst{};
    if (::lstat(path.c_str(), &lst) != 0) {
        return Status{Code::os, errno, "wall refused: directory missing: " + path};
    }
    if (S_ISLNK(lst.st_mode) || !S_ISDIR(lst.st_mode)) {
        return Status{Code::invalid, 0, "wall refused: directory is a symlink or non-directory: " + path};
    }
    int flags = O_RDONLY | O_DIRECTORY | O_NOFOLLOW;
#ifdef O_CLOEXEC
    flags |= O_CLOEXEC;
#endif
    const int fd = ::open(path.c_str(), flags);
    if (fd < 0) {
        return Status{Code::os, errno, "wall refused: O_NOFOLLOW open failed on directory: " + path};
    }
    struct stat fst{};
    if (::fstat(fd, &fst) != 0 || !S_ISDIR(fst.st_mode)) {
        const int e = errno;
        ::close(fd);
        return Status{Code::invalid, e, "wall refused: fstat non-directory on: " + path};
    }
    const uid_t me = ::geteuid();
    if (fst.st_uid != me && fst.st_uid != 0) {
        ::close(fd);
        return Status{Code::invalid, 0, "wall refused: directory not owned by engine uid: " + path};
    }
    if (chmod_0700 && fst.st_uid == me) {
        if (::fchmod(fd, 0700) != 0) {
            const int e = errno;
            ::close(fd);
            return Status{Code::os, e, "wall refused: fchmod 0700 failed on: " + path};
        }
    }
    ::close(fd);
    return Status{};
}

Status ensure_owned_0700_subdir(const std::string& parent_dir,
                                const std::string& child_name,
                                bool unlink_if_symlink,
                                std::string& out_canonical) {
    if (Status ps = verify_real_dir_nofol(parent_dir, false); !ps.ok()) return ps;
    int pflags = O_RDONLY | O_DIRECTORY | O_NOFOLLOW;
#ifdef O_CLOEXEC
    pflags |= O_CLOEXEC;
#endif
    const int pfd = ::open(parent_dir.c_str(), pflags);
    if (pfd < 0) {
        return Status{Code::os, errno, "wall refused: cannot open parent directory: " + parent_dir};
    }
    struct stat clst{};
    if (::fstatat(pfd, child_name.c_str(), &clst, AT_SYMLINK_NOFOLLOW) == 0 && S_ISLNK(clst.st_mode)) {
        if (!unlink_if_symlink || ::unlinkat(pfd, child_name.c_str(), 0) != 0) {
            const int e = errno;
            ::close(pfd);
            return Status{Code::invalid, e, "wall refused: symlink present at directory: " + parent_dir + "/" + child_name};
        }
    }
    if (::mkdirat(pfd, child_name.c_str(), 0700) != 0 && errno != EEXIST) {
        const int e = errno;
        ::close(pfd);
        return Status{Code::os, e, "wall refused: mkdirat failed for: " + parent_dir + "/" + child_name};
    }
    const int cfd = ::openat(pfd, child_name.c_str(), pflags);
    ::close(pfd);
    if (cfd < 0) {
        return Status{Code::invalid, errno, "wall refused: O_NOFOLLOW openat failed for: " + parent_dir + "/" + child_name};
    }
    struct stat cfst{};
    if (::fstat(cfd, &cfst) != 0 || !S_ISDIR(cfst.st_mode)) {
        const int e = errno;
        ::close(cfd);
        return Status{Code::invalid, e, "wall refused: non-directory at: " + parent_dir + "/" + child_name};
    }
    if (cfst.st_uid != ::geteuid()) {
        ::close(cfd);
        return Status{Code::invalid, 0, "wall refused: directory not owned by engine uid: " + parent_dir + "/" + child_name};
    }
    if (::fchmod(cfd, 0700) != 0) {
        const int e = errno;
        ::close(cfd);
        return Status{Code::os, e, "wall refused: fchmod 0700 failed for: " + parent_dir + "/" + child_name};
    }
    ::close(cfd);
    out_canonical = canonical_clean(parent_dir) + "/" + child_name;
    return Status{};
}
#endif

void collect_core_homes(const std::string& explicit_core_root,
                        const std::string& real_login_home,
                        const std::string& state_dir,
                        const std::string& account_home,
                        const std::vector<std::string>& caller_env,
                        std::vector<std::string>& out) {
    auto add_one = [&](const std::string& raw) {
        if (raw.empty() || raw.find('\0') != std::string::npos || raw[0] != '/') return;
        const std::string c = canonical_clean(raw);
        if (!c.empty() && c != "/" && std::find(out.begin(), out.end(), c) == out.end()) {
            out.push_back(c);
        }
    };
    add_one(explicit_core_root);
    if (!real_login_home.empty() && real_login_home != "/") {
        add_one(real_login_home + "/.nexus/core");
    }
    if (!state_dir.empty() && state_dir != "/") {
        add_one(state_dir + "/core");
    }
    if (!account_home.empty() && account_home != "/") {
        add_one(account_home + "/.nexus/core");
    }
    for (const char* var : {"NEXUS_APP_ROOT", "NEXUS_CORE_HOME"}) {
        if (const char* env_ch = std::getenv(var); env_ch != nullptr && *env_ch != '\0') {
            add_one(env_ch);
        }
    }
    for (const std::string& kv : caller_env) {
        if (kv.rfind("NEXUS_CORE_HOME=", 0) == 0) {
            add_one(kv.substr(std::strlen("NEXUS_CORE_HOME=")));
        } else if (kv.rfind("NEXUS_APP_ROOT=", 0) == 0) {
            add_one(kv.substr(std::strlen("NEXUS_APP_ROOT=")));
        }
    }
}

#if defined(__linux__)
bool is_trusted_helper(const std::string& path, std::string* reason) {
    if (path.empty()) return false;
    std::error_code ec;
    const fs::path resolved = fs::canonical(fs::path(path), ec);
    if (ec) {
        if (reason) *reason = "helper binary not found or unresolvable: " + path;
        return false;
    }
    const uid_t my_uid = ::geteuid();
    struct stat st{};
    if (::stat(resolved.c_str(), &st) != 0) {
        if (reason) *reason = "stat failed on helper binary";
        return false;
    }
    if (!S_ISREG(st.st_mode)) {
        if (reason) *reason = "helper binary is not a regular file";
        return false;
    }
    if (::access(resolved.c_str(), X_OK) != 0) {
        if (reason) *reason = "helper binary is not executable";
        return false;
    }
    if (st.st_uid != 0 && st.st_uid != my_uid) {
        if (reason) *reason = "helper binary is not owned by root or engine uid";
        return false;
    }
    if ((st.st_mode & 0022) != 0) {
        if (reason) *reason = "helper binary is group- or other-writable";
        return false;
    }

    // Walk every ancestor directory up to "/": every ancestor must be owned by root or my_uid and
    // non-group/other-writable, EXCEPT a root-owned sticky directory (e.g. /tmp 01777) is allowed
    // only when its immediate child along the path is owned by root or my_uid and not group/other-writable.
    fs::path cur = resolved.parent_path();
    uid_t child_uid = st.st_uid;
    mode_t child_mode = st.st_mode;
    while (!cur.empty()) {
        struct stat dst{};
        if (::stat(cur.c_str(), &dst) != 0 || !S_ISDIR(dst.st_mode)) {
            if (reason) *reason = "helper parent directory stat failed: " + cur.string();
            return false;
        }
        if (dst.st_uid != 0 && dst.st_uid != my_uid) {
            if (reason) *reason = "helper parent directory not owned by root or engine uid: " + cur.string();
            return false;
        }
        if ((dst.st_mode & 0022) != 0) {
            const bool safe_sticky_root =
                (dst.st_uid == 0) && ((dst.st_mode & S_ISVTX) != 0) &&
                (child_uid == 0 || child_uid == my_uid) && ((child_mode & 0022) == 0);
            if (!safe_sticky_root) {
                if (reason) *reason = "helper parent directory is writable without root sticky protection: " + cur.string();
                return false;
            }
        }
        child_uid = dst.st_uid;
        child_mode = dst.st_mode;
        const fs::path parent = cur.parent_path();
        if (parent == cur) break;
        cur = parent;
    }
    return true;
}

int make_plan_memfd(const std::string& encoded) {
    const int mfd = ::memfd_create("nxwall-plan", MFD_CLOEXEC);
    if (mfd < 0) return -1;
    std::size_t off = 0;
    while (off < encoded.size()) {
        const ssize_t n = ::write(mfd, encoded.data() + off, encoded.size() - off);
        if (n < 0) {
            if (errno == EINTR) continue;
            ::close(mfd);
            return -1;
        }
        off += static_cast<std::size_t>(n);
    }
    if (::lseek(mfd, 0, SEEK_SET) != 0) {
        ::close(mfd);
        return -1;
    }
    return mfd;
}

int pick_free_target_fd(const std::vector<core::held::ChannelSpec>& channels) {
    for (int cand = 3; cand < 1024; ++cand) {
        bool used = false;
        for (const auto& c : channels) {
            if (std::find(c.target_fds.begin(), c.target_fds.end(), cand) != c.target_fds.end()) {
                used = true;
                break;
            }
        }
        if (!used) return cand;
    }
    return -1;
}
#endif

// A whole decimal TCP port, 1-65535: no sign, no spaces, no names ("ephemeral" has no v2 wall form yet).
bool parse_tcp_port(const std::string& tok, std::uint16_t& out) {
    if (tok.empty() || tok.size() > 5) return false;
    unsigned v = 0;
    for (char c : tok) {
        if (c < '0' || c > '9') return false;
        v = v * 10u + static_cast<unsigned>(c - '0');
    }
    if (v == 0 || v > 65535u) return false;
    out = static_cast<std::uint16_t>(v);
    return true;
}

}  // namespace

std::string normalize_state_dir(const std::string& raw) {
    if (raw.empty()) return {};
    std::error_code ec;
    fs::path p(raw);
    if (!p.is_absolute()) {
        p = fs::absolute(p, ec);
        if (ec) return raw;
    }
    return canonical_clean(p.generic_string());
}

PlatformWallEnforcer::PlatformWallEnforcer(std::string state_dir,
                                           std::string wall_exec_bin,
                                           std::string login_home,
                                           std::string core_root)
    : state_dir_(normalize_state_dir(state_dir)),
      wall_exec_bin_(std::move(wall_exec_bin)),
      real_login_home_(!login_home.empty() ? canonical_clean(login_home) : resolve_os_login_home()),
      core_root_(!core_root.empty() ? canonical_clean(core_root) : std::string{}) {
    if (core_root_.empty()) {
        if (const char* app_r = std::getenv("NEXUS_APP_ROOT"); app_r != nullptr && app_r[0] == '/') {
            core_root_ = canonical_clean(app_r);
        } else if (const char* core_h = std::getenv("NEXUS_CORE_HOME"); core_h != nullptr && core_h[0] == '/') {
            core_root_ = canonical_clean(core_h);
        } else if (!real_login_home_.empty() && real_login_home_ != "/") {
            core_root_ = canonical_clean(real_login_home_ + "/.nexus/core");
        } else if (!state_dir_.empty()) {
            core_root_ = canonical_clean(state_dir_ + "/core");
        }
    }
    std::error_code ec;
    if (!state_dir_.empty()) {
        fs::create_directories(state_dir_, ec);
        state_case_fold_ = detect_path_case_fold(state_dir_);
#if !defined(_WIN32)
        std::string tmp_canon;
        (void)ensure_owned_0700_subdir(state_dir_, "tmp", true, tmp_canon);
        std::string work_canon;
        (void)ensure_owned_0700_subdir(state_dir_, "work", false, work_canon);
#else
        fs::create_directories(fs::path(state_dir_) / "tmp", ec);
        fs::create_directories(fs::path(state_dir_) / "work", ec);
#endif
    }
#if defined(__linux__)
    int pflags = O_PATH | O_NOFOLLOW;
#ifdef O_CLOEXEC
    pflags |= O_CLOEXEC;
#endif
    for (const std::string& pf : wall::linux_proc_ro_files()) {
        const int fd = ::open(pf.c_str(), pflags, 0);
        if (fd >= 0) {
            struct stat pst{};
            if (::fstat(fd, &pst) == 0 && !S_ISLNK(pst.st_mode)) {
                pinned_proc_fds_.push_back(fd);
            } else {
                ::close(fd);
            }
        }
    }
#endif
}

PlatformWallEnforcer::~PlatformWallEnforcer() {
    stop_reaper_.store(true, std::memory_order_release);
    {
        std::lock_guard<std::mutex> lk(reaper_mu_);
        if (stale_reaper_.joinable()) stale_reaper_.join();
    }
#if defined(__linux__)
    for (int fd : pinned_proc_fds_) {
        if (fd >= 0) ::close(fd);
    }
    pinned_proc_fds_.clear();
#endif
}

void PlatformWallEnforcer::wait_for_tmp_cleanup_for_test() const {
    std::lock_guard<std::mutex> lk(reaper_mu_);
    if (stale_reaper_.joinable()) stale_reaper_.join();
}

void PlatformWallEnforcer::schedule_tmp_cleanup(const std::set<std::string>& live_seats) {
    if (state_dir_.empty()) return;
    stop_reaper_.store(true, std::memory_order_release);
    {
        std::lock_guard<std::mutex> lk(reaper_mu_);
        if (stale_reaper_.joinable()) stale_reaper_.join();
    }
    stop_reaper_.store(false, std::memory_order_release);
#if !defined(_WIN32)
    std::string tmp_canon;
    if (Status trs = ensure_owned_0700_subdir(state_dir_, "tmp", true, tmp_canon); !trs.ok()) {
        std::fprintf(stderr, "nexus wall: tmp cleanup setup skipped: %s\n", trs.what.c_str());
        return;
    }
    std::string stale_canon;
    if (Status srs = ensure_owned_0700_subdir(state_dir_, "tmp.stale", true, stale_canon); !srs.ok()) {
        std::fprintf(stderr, "nexus wall: tmp.stale setup skipped: %s\n", srs.what.c_str());
        return;
    }
    int oflags = O_RDONLY | O_DIRECTORY | O_NOFOLLOW;
#ifdef O_CLOEXEC
    oflags |= O_CLOEXEC;
#endif
    const int tmp_fd = ::open(tmp_canon.c_str(), oflags);
    if (tmp_fd < 0) {
        std::fprintf(stderr, "nexus wall: tmp open skipped: %s\n", std::strerror(errno));
        return;
    }
    const int stale_fd = ::open(stale_canon.c_str(), oflags);
    if (stale_fd < 0) {
        const int e = errno;
        ::close(tmp_fd);
        std::fprintf(stderr, "nexus wall: tmp.stale open skipped: %s\n", std::strerror(e));
        return;
    }
    const int scan_fd = ::fcntl(tmp_fd, F_DUPFD_CLOEXEC, 3);
    if (scan_fd >= 0) {
        if (DIR* dirp = ::fdopendir(scan_fd)) {
            const uid_t me = ::geteuid();
            const bool tmp_case_fold = detect_path_case_fold(tmp_canon);
            std::set<std::string> folded_live;
            for (const std::string& ls : live_seats) {
                folded_live.insert(tmp_case_fold ? ascii_lower(ls) : ls);
            }
            for (;;) {
                errno = 0;
                struct dirent* ent = ::readdir(dirp);
                if (ent == nullptr) break;
                if (std::strcmp(ent->d_name, ".") == 0 || std::strcmp(ent->d_name, "..") == 0) continue;
                const std::string ent_key = tmp_case_fold ? ascii_lower(ent->d_name) : std::string(ent->d_name);
                if (folded_live.count(ent_key) > 0) continue;

                struct stat est{};
                if (::fstatat(tmp_fd, ent->d_name, &est, AT_SYMLINK_NOFOLLOW) != 0) {
                    if (errno != ENOENT) log_stale_tmp_skip(tmp_canon, ent->d_name, errno);
                    continue;
                }
                if (!S_ISDIR(est.st_mode)) {
                    if (!unlinkat_nofol_recover(tmp_fd, ent->d_name, 0)) {
                        log_stale_tmp_skip(tmp_canon, ent->d_name, errno);
                    }
                    continue;
                }
                bool renamed = false;
                int last_err = 0;
                bool tried_recover = false;
                for (int attempt = 0; attempt < 128; ++attempt) {
                    const std::uint64_t seq = stale_seq_.fetch_add(1, std::memory_order_relaxed) + 1;
                    const std::string dst_name = std::string(ent->d_name) + "-" +
                                                 std::to_string(static_cast<unsigned long>(::getpid())) + "-" +
                                                 std::to_string(seq);
                    if (::renameat(tmp_fd, ent->d_name, stale_fd, dst_name.c_str()) == 0 || errno == ENOENT) {
                        renamed = true;
                        break;
                    }
                    last_err = errno;
                    if (last_err == EEXIST || last_err == ENOTEMPTY) {
                        continue;
                    }
                    if (!tried_recover && est.st_uid == me) {
                        tried_recover = true;
                        clear_apple_entry_flags_nofol(tmp_fd, ent->d_name);
#if defined(AT_SYMLINK_NOFOLLOW) && !defined(__linux__)
                        (void)::fchmodat(tmp_fd, ent->d_name, 0700, AT_SYMLINK_NOFOLLOW);
#endif
                        continue;
                    }
                    break;
                }
                if (!renamed && last_err != 0 && last_err != ENOENT) {
                    log_stale_tmp_skip(tmp_canon, ent->d_name, last_err);
                }
            }
            ::closedir(dirp);
        } else {
            ::close(scan_fd);
        }
    }
    ::close(tmp_fd);
    ::close(stale_fd);

    {
        std::lock_guard<std::mutex> lk(reaper_mu_);
        stale_reaper_ = std::thread([this, stale_canon]() {
            drain_stale_tmp_tree(stale_canon, stop_reaper_);
        });
    }
#else
    (void)live_seats;
#endif
}

Status PlatformWallEnforcer::ensure_seat_tmp_dir(const std::string& seat_name, std::string& out_tmp_dir) const {
    if (state_dir_.empty()) {
        return Status{Code::invalid, 0, "wall refused: empty state_dir for per-seat tmp_dir"};
    }
    if (!is_valid_single_segment(seat_name)) {
        return Status{Code::invalid, 0, "wall refused: invalid or empty seat_name"};
    }
#if !defined(_WIN32)
    std::string tmp_root_canon;
    if (Status trs = ensure_owned_0700_subdir(state_dir_, "tmp", false, tmp_root_canon); !trs.ok()) {
        return trs;
    }
    return ensure_owned_0700_subdir(tmp_root_canon, seat_name, true, out_tmp_dir);
#else
    const fs::path seat_tmp = fs::path(state_dir_) / "tmp" / seat_name;
    std::error_code ec;
    fs::create_directories(seat_tmp, ec);
    if (ec || !fs::is_directory(seat_tmp, ec)) {
        return Status{Code::invalid, 0, "wall refused: failed to create per-seat tmp_dir"};
    }
    out_tmp_dir = seat_tmp.string();
    return Status{};
#endif
}

std::string PlatformWallEnforcer::resolve_wall_exec_bin(std::string* refusal_reason) const {
#if defined(__linux__)
    if (!wall_exec_bin_.empty()) {
        if (is_trusted_helper(wall_exec_bin_, refusal_reason)) return wall_exec_bin_;
        // Explicit override failed trust check: refuse immediately without falling back!
        return {};
    }
    char exe_buf[PATH_MAX];
    const ssize_t n = ::readlink("/proc/self/exe", exe_buf, sizeof(exe_buf) - 1);
    if (n > 0) {
        exe_buf[n] = '\0';
        const fs::path exe_dir = fs::path(exe_buf).parent_path();
        const fs::path cand1 = exe_dir / "nexus-wall-exec";
        if (is_trusted_helper(cand1.string(), refusal_reason)) return cand1.string();
        const fs::path cand2 = exe_dir.parent_path() / "nexus-wall-exec";
        if (is_trusted_helper(cand2.string(), refusal_reason)) return cand2.string();
    }
#if defined(NEXUS_WALL_EXEC_BIN)
    if (is_trusted_helper(NEXUS_WALL_EXEC_BIN, refusal_reason)) return NEXUS_WALL_EXEC_BIN;
#endif
#else
    (void)refusal_reason;
#endif
    return {};
}

Status PlatformWallEnforcer::check_state_dir_allowlist(const std::string& seat_name,
                                                       const std::string& c_path,
                                                       const std::string& raw_label,
                                                       const std::string& own_account,
                                                       bool case_fold,
                                                       bool is_write) const {
    const std::string f_state = fold_wall_path(canonical_clean(state_dir_), case_fold);
    if (f_state.empty() || c_path.empty()) return Status{};

    auto check_one = [&](const std::string& candidate) -> Status {
        const std::string f_path = fold_wall_path(candidate, case_fold);
        if (f_path.empty()) return Status{};
        if (f_path == f_state || is_same_or_under_raw(f_state, f_path)) {
            return Status{Code::invalid, 0, "wall refused: cannot grant server state_dir or its ancestor: " + raw_label};
        }
        if (!is_same_or_under_raw(f_path, f_state)) return Status{};
        if (!is_valid_single_segment(seat_name)) {
            return Status{Code::invalid, 0, "wall refused: invalid seat_name for state_dir path: " + raw_label};
        }
        const std::string f_seat = case_fold ? ascii_lower(seat_name) : seat_name;
        bool ok = is_same_or_under_raw(f_path, f_state + "/work/" + f_seat) ||
                  is_same_or_under_raw(f_path, f_state + "/tmp/" + f_seat) ||
                  is_same_or_under_raw(f_path, f_state + "/ais/" + f_seat) ||
                  is_same_or_under_raw(f_path, f_state + "/server/ais/" + f_seat + "/memory") ||
                  (!is_write && is_same_or_under_raw(f_path, f_state + "/mcp/" + f_seat));
        if (!ok && !own_account.empty() && is_valid_single_segment(own_account)) {
            const std::string f_acct = case_fold ? ascii_lower(own_account) : own_account;
            ok = is_same_or_under_raw(f_path, f_state + "/accounts/" + f_acct);
        }
        if (!ok) {
            return Status{Code::invalid, 0,
                          "wall refused: path inside state_dir is outside seat allow-list: " + raw_label};
        }
        return Status{};
    };

    if (Status s = check_one(c_path); !s.ok()) return s;
    const std::string canon_p = canonical_clean(c_path);
    if (!canon_p.empty() && canon_p != c_path) {
        if (Status s = check_one(canon_p); !s.ok()) return s;
    }
    return Status{};
}

Status PlatformWallEnforcer::compute_expected_write_roots(const wall::WallPolicySpec& pspec,
                                                          std::vector<std::string>& out_writes) const {
    out_writes.clear();
    std::string expected_ai;
    if (Status s = expected_non_symlink_dir_path(pspec.ai_home, expected_ai); !s.ok()) return s;
    std::string expected_tmp_arg;
    if (Status s = expected_non_symlink_dir_path(pspec.tmp_dir, expected_tmp_arg); !s.ok()) return s;
    const std::string expected_tmp = canonical_clean(state_dir_) + "/tmp/" + pspec.seat_name;
    if (expected_tmp_arg != expected_tmp) {
        return Status{Code::invalid, 0, "wall refused: per-seat tmp_dir does not match state_dir/tmp/<seat>"};
    }
    if (overlaps_forbidden(expected_ai, expected_tmp, state_case_fold_ || detect_path_case_fold(expected_ai))) {
        return Status{Code::invalid, 0, "wall refused: write grant roots cannot be nested"};
    }
    out_writes.push_back(expected_ai);
    out_writes.push_back(expected_tmp);
    for (const std::string& w : pspec.extra_write_dirs) {
        if (w.empty()) {
            return Status{Code::invalid, 0, "wall refused: empty extra write path"};
        }
        std::string exp_w;
        if (Status s = expected_non_symlink_dir_path(w, exp_w); !s.ok()) return s;
        if (std::find(out_writes.begin(), out_writes.end(), exp_w) != out_writes.end()) {
            continue;
        }
        for (const std::string& existing : out_writes) {
            if (overlaps_forbidden(exp_w, existing, detect_path_case_fold(exp_w) || detect_path_case_fold(existing))) {
                return Status{Code::invalid, 0, "wall refused: write grant roots cannot be nested: " + w};
            }
        }
        out_writes.push_back(std::move(exp_w));
    }
    return Status{};
}

Status PlatformWallEnforcer::validate_policy_paths(const wall::WallPolicySpec& pspec,
                                                   const std::string& account_home,
                                                   const std::string& own_account) const {
    const std::string c_state = canonical_clean(state_dir_);
    const std::string c_home = canonical_clean(account_home);

    std::vector<std::string> expected_writes;
    if (Status ews = compute_expected_write_roots(pspec, expected_writes); !ews.ok()) return ews;

    std::vector<std::string> core_homes;
    collect_core_homes(!pspec.core_root.empty() ? pspec.core_root : core_root_,
                       !pspec.login_home.empty() ? pspec.login_home : real_login_home_,
                       c_state, c_home, pspec.caller_env, core_homes);
    if (!real_login_home_.empty() && real_login_home_ != pspec.login_home) {
        collect_core_homes(!pspec.core_root.empty() ? pspec.core_root : core_root_,
                           real_login_home_, c_state, c_home, pspec.caller_env, core_homes);
    }

    auto check_path = [&](const std::string& raw, bool is_write, bool enforce_floor) -> Status {
        if (raw.empty()) return Status{};
        if (has_sensitive_cred_segment(raw)) {
            return Status{Code::invalid, 0,
                          "wall refused: sensitive credential or core directory cannot be granted: " + raw};
        }
#if !defined(_WIN32)
        if (is_write) {
            if (Status ds = verify_real_dir_nofol(raw, false); !ds.ok()) return ds;
        }
#endif
        const std::string c = canonical_clean(raw);
        if (is_same_or_under(c, "/proc")) {
            return Status{Code::invalid, 0, "wall refused: /proc cannot be granted as a directory root: " + raw};
        }
        if (Status sas = check_state_dir_allowlist(pspec.seat_name, raw, raw, own_account, state_case_fold_, is_write); !sas.ok()) return sas;
        if (Status sas = check_state_dir_allowlist(pspec.seat_name, c, raw, own_account, state_case_fold_, is_write); !sas.ok()) return sas;
        if (has_sensitive_cred_segment(c)) {
            return Status{Code::invalid, 0,
                          "wall refused: sensitive credential or core directory cannot be granted: " + raw};
        }
        const bool path_fold = detect_path_case_fold(c);
        for (const std::string& ch : core_homes) {
            const bool ch_fold = path_fold || detect_path_case_fold(ch);
            if (is_same_or_under(c, ch, ch_fold)) {
                return Status{Code::invalid, 0,
                              "wall refused: supervisor core home cannot be granted: " + raw};
            }
            if (is_write && overlaps_forbidden(c, ch, ch_fold)) {
                return Status{Code::invalid, 0,
                              "wall refused: write path overlaps supervisor core home: " + raw};
            }
        }
        if (is_write) {
            if (!c_home.empty() &&
                fold_wall_path(c, path_fold) == fold_wall_path(c_home, path_fold)) {
                return Status{Code::invalid, 0, "wall refused: cannot grant account_home root as write path"};
            }
            for (const std::string& lh_raw : {pspec.login_home, real_login_home_}) {
                if (lh_raw.empty()) continue;
                const std::string c_lh = canonical_clean(lh_raw);
                if (!c_lh.empty() && is_same_or_under(c_lh, c, path_fold || detect_path_case_fold(c_lh))) {
                    return Status{Code::invalid, 0, "wall refused: cannot grant login_home or its ancestor as write path"};
                }
            }
        }
        if (enforce_floor) {
            const std::string ai_ref = pspec.ai_home.empty() ? "/" : canonical_clean(pspec.ai_home);
            for (const std::string& lh_raw : {pspec.login_home, real_login_home_}) {
                if (lh_raw.empty()) continue;
                std::vector<std::string> dropped;
                (void)wall::wall_floor({c}, ai_ref, lh_raw, core_homes, &dropped);
                if (!dropped.empty()) {
                    return Status{Code::invalid, 0, "wall refused: path rejected by wall_floor: " + raw};
                }
            }
        }
        return Status{};
    };

    if (Status s = check_path(pspec.ai_home, true, true); !s.ok()) return s;
    if (Status s = check_path(pspec.tmp_dir, true, true); !s.ok()) return s;
    if (Status s = check_path(pspec.cwd, false, false); !s.ok()) return s;
    for (const std::string& w : pspec.extra_write_dirs) {
        if (Status s = check_path(w, true, true); !s.ok()) return s;
    }
    for (const std::string& r : pspec.extra_read_dirs) {
        if (Status s = check_path(r, false, true); !s.ok()) return s;
    }
    return Status{};
}

Status PlatformWallEnforcer::wrap_with_plan(const wall::WallPolicySpec& pspec,
                                            std::vector<std::string>& argv,
                                            core::held::SpawnRequest* held_req,
                                            std::vector<int>* driver_preserve_fds,
                                            std::vector<std::string>* out_env,
                                            const std::string& own_account,
                                            const BrokerWallRequest* broker) const {
    if (argv.empty()) {
        return Status{Code::invalid, 0, "wall refused: empty command argv"};
    }
    std::vector<std::string> expected_writes;
    std::vector<std::string> broker_reads;
    if (broker != nullptr) {
        // A broker run writes only its scratch directory and reads only that and its granted directories.
        std::string scratch;
        if (Status s = expected_non_symlink_dir_path(broker->scratch_dir, scratch); !s.ok()) return s;
        expected_writes.push_back(scratch);
        broker_reads.push_back(scratch);
        for (const std::string& rd : broker->read_dirs) {
            std::string exp_r;
            if (Status s = expected_non_symlink_dir_path(rd, exp_r); !s.ok()) return s;
            broker_reads.push_back(exp_r);
        }
    } else if (Status ews = compute_expected_write_roots(pspec, expected_writes); !ews.ok()) {
        return ews;
    }

    const wall::HostCapabilities host = wall::probe_host_wall();
    wall::WallPlan plan = wall::build_plan(pspec, host);
    if (post_build_plan_hook_for_test_) {
        post_build_plan_hook_for_test_(plan);
    }
    if (!plan.ok()) {
        const std::string reason =
            plan.refusals.empty() ? "plan rejected" : (plan.refusals[0].code + ": " + plan.refusals[0].detail);
        return Status{Code::invalid, 0, "wall refused: " + reason};
    }
    if (plan.unwalled) {
        return Status{Code::invalid, 0, "wall refused: non-admin process cannot run unwalled"};
    }
    if (plan.write_dirs.size() != expected_writes.size()) {
        return Status{Code::invalid, 0, "wall refused: write_dirs count mismatch in built plan"};
    }
    for (std::size_t i = 0; i < expected_writes.size(); ++i) {
        if (plan.write_dirs[i] != expected_writes[i]) {
            return Status{Code::invalid, 0,
                          "wall refused: exact write root mismatch in built plan: " + plan.write_dirs[i]};
        }
    }
    if (broker != nullptr) {
        for (const std::string& rd : plan.read_dirs) {
            if (std::find(broker_reads.begin(), broker_reads.end(), rd) == broker_reads.end() &&
                std::find(broker_reads.begin(), broker_reads.end(), canonical_clean(rd)) == broker_reads.end()) {
                return Status{Code::invalid, 0, "wall refused: broker run read grant outside its request: " + rd};
            }
        }
    }
    for (const std::string& wd : broker != nullptr ? std::vector<std::string>{} : plan.write_dirs) {
        if (Status sas = check_state_dir_allowlist(pspec.seat_name, wd, wd, own_account, state_case_fold_, true); !sas.ok()) return sas;
        if (Status sas = check_state_dir_allowlist(pspec.seat_name, canonical_clean(wd), wd, own_account, state_case_fold_, true); !sas.ok()) {
            return sas;
        }
    }
    for (const std::string& rd : broker != nullptr ? std::vector<std::string>{} : plan.read_dirs) {
        if (Status sas = check_state_dir_allowlist(pspec.seat_name, rd, rd, own_account, state_case_fold_, false); !sas.ok()) return sas;
        if (Status sas = check_state_dir_allowlist(pspec.seat_name, canonical_clean(rd), rd, own_account, state_case_fold_, false); !sas.ok()) {
            return sas;
        }
    }
#if !defined(_WIN32)
    for (const std::string& wd : plan.write_dirs) {
        if (Status ds = verify_real_dir_nofol(wd, false); !ds.ok()) return ds;
    }
#endif

#if defined(__APPLE__)
    (void)held_req;
    (void)driver_preserve_fds;
    if (plan.os == wall::TargetOS::macos) {
        std::vector<std::string> wrapped;
        wrapped.push_back("/usr/bin/sandbox-exec");
        wrapped.push_back("-p");
        wrapped.push_back(plan.darwin.profile_text);
        for (const std::string& kv : plan.darwin.params) {
            wrapped.push_back("-D");
            wrapped.push_back(kv);
        }
        wrapped.push_back("--");
        wrapped.push_back(plan.resolved_command);
        for (std::size_t i = 1; i < argv.size(); ++i) wrapped.push_back(argv[i]);
        argv = std::move(wrapped);
        if (held_req != nullptr) {
            held_req->environment = plan.env;
            held_req->inherit_environment = false;
        }
        if (out_env != nullptr) *out_env = plan.env;
        return Status{};
    }
#elif defined(__linux__)
    if (plan.os == wall::TargetOS::linux_os) {
        std::string trust_reason;
        const std::string helper = resolve_wall_exec_bin(&trust_reason);
        if (helper.empty()) {
            return Status{Code::invalid, 0,
                          "wall refused: untrusted or missing nexus-wall-exec helper: " + trust_reason};
        }
        // Preserve caller-requested fds >= 3 (dial_fds / held channels) across nexus-wall-exec close-all;
        // the wall plan memfd itself is added AFTER this so it is always closed before execve.
        wall::LinuxWallPlan linux_plan = plan.linux_plan;
        if (held_req != nullptr) {
            for (const auto& ch : held_req->channels) {
                for (int tfd : ch.target_fds) {
                    if (tfd >= 3) linux_plan.keep_fds.push_back(tfd);
                }
            }
        } else if (driver_preserve_fds != nullptr) {
            for (int pfd : *driver_preserve_fds) {
                if (pfd >= 3) linux_plan.keep_fds.push_back(pfd);
            }
        }
        std::string encoded;
        std::string ser_err;
        if (!wall::serialize_linux_plan(linux_plan, encoded, &ser_err)) {
            return Status{Code::invalid, 0, "wall refused: " + ser_err};
        }
        const int mfd = make_plan_memfd(encoded);
        if (mfd < 0) {
            return Status{Code::os, errno, "wall refused: failed to create plan memfd"};
        }
        int child_plan_fd = -1;
        if (held_req != nullptr) {
            child_plan_fd = pick_free_target_fd(held_req->channels);
            if (child_plan_fd < 0) {
                ::close(mfd);
                return Status{Code::invalid, 0, "wall refused: no free target fd for --plan-fd"};
            }
            const int dup_fd = ::fcntl(mfd, F_DUPFD_CLOEXEC, 3);
            if (dup_fd < 0) {
                ::close(mfd);
                return Status{Code::os, errno, "wall refused: dup plan memfd failed"};
            }
            held_req->channels.push_back({{child_plan_fd}, std::string(jobs::kWallPlanChannel),
                                          core::platform::Handle(mfd),
                                          core::platform::Handle(dup_fd)});
        } else if (driver_preserve_fds != nullptr) {
            child_plan_fd = mfd;
            driver_preserve_fds->push_back(mfd);
        } else {
            ::close(mfd);
            return Status{Code::invalid, 0, "wall refused: no fd carrier for --plan-fd"};
        }

        std::vector<std::string> wrapped;
        wrapped.push_back(helper);
        wrapped.push_back("--plan-fd");
        wrapped.push_back(std::to_string(child_plan_fd));
        wrapped.push_back("--");
        wrapped.push_back(plan.resolved_command);
        for (std::size_t i = 1; i < argv.size(); ++i) wrapped.push_back(argv[i]);
        argv = std::move(wrapped);
        if (held_req != nullptr) {
            held_req->environment = plan.env;
            held_req->inherit_environment = false;
        }
        if (out_env != nullptr) *out_env = plan.env;
        return Status{};
    }
#else
    (void)held_req;
    (void)driver_preserve_fds;
    (void)out_env;
#endif
    return Status{Code::invalid, 0, "wall refused: unsupported host OS"};
}

Status PlatformWallEnforcer::build_job_policy(const jobs::WallSpec& spec,
                                              const std::string& directory,
                                              const std::vector<std::string>& argv,
                                              const std::vector<std::string>& environment,
                                              bool inherit_environment,
                                              wall::WallPolicySpec& out_pspec) const {
    out_pspec = wall::WallPolicySpec{};
    out_pspec.role = wall::SeatRole::ai;
    out_pspec.admin_unwalled = false;
    out_pspec.seat_name = spec.profile_id;
    if (!is_valid_single_segment(out_pspec.seat_name)) {
        return Status{Code::invalid, 0, "wall refused: invalid or empty seat_name/profile_id"};
    }
    if (real_login_home_.empty() || real_login_home_ == "/") {
        return Status{Code::invalid, 0, "wall refused: cannot resolve OS user login_home"};
    }
    out_pspec.login_home = real_login_home_;
    out_pspec.core_root = core_root_;
    if (!spec.rw_paths.empty()) {
        out_pspec.ai_home = spec.rw_paths[0];
    } else if (!directory.empty()) {
        out_pspec.ai_home = directory;
    } else {
#if !defined(_WIN32)
        std::string work_root_canon;
        if (Status wrs = ensure_owned_0700_subdir(state_dir_, "work", false, work_root_canon); !wrs.ok()) return wrs;
        if (Status was = ensure_owned_0700_subdir(work_root_canon, out_pspec.seat_name, false, out_pspec.ai_home);
            !was.ok()) {
            return was;
        }
#else
        const fs::path work_ai = fs::path(state_dir_) / "work" / out_pspec.seat_name;
        std::error_code ec;
        fs::create_directories(work_ai, ec);
        out_pspec.ai_home = work_ai.string();
#endif
    }
    if (Status ts = ensure_seat_tmp_dir(out_pspec.seat_name, out_pspec.tmp_dir); !ts.ok()) return ts;
    out_pspec.cwd = !directory.empty() ? directory : out_pspec.ai_home;
    out_pspec.extra_read_dirs = spec.ro_paths;
    for (const std::string& rw : spec.rw_paths) {
        if (rw != out_pspec.ai_home) out_pspec.extra_write_dirs.push_back(rw);
    }
    out_pspec.net_deny = !spec.allow_network;
    out_pspec.preflight_command = true;
    out_pspec.argv = argv;
    auto is_stripped_env_name = [](const std::string& name) -> bool {
        static const char* const kStripped[] = {
            "SSH_AUTH_SOCK", "SSH_AGENT_PID", "SSH_CONNECTION", "SSH_CLIENT",
            "SSH_TTY", "GIT_ASKPASS", "SSH_ASKPASS", "SSH_ASKPASS_REQUIRE",
            "GIT_SSH", "GIT_SSH_COMMAND", "GIT_CREDENTIALS", "LD_PRELOAD",
            "DYLD_INSERT_LIBRARIES",
        };
        for (const char* b : kStripped) {
            if (name == b) return true;
        }
        return false;
    };
    for (const std::string& kv : environment) {
        out_pspec.caller_env.push_back(kv);
        const std::size_t eq = kv.find('=');
        if (eq != std::string::npos && eq > 0) {
            const std::string name = kv.substr(0, eq);
            if (!is_stripped_env_name(name)) {
                out_pspec.pass_env.push_back(name);
            }
        }
    }
#if !defined(_WIN32)
    if (inherit_environment && ::environ != nullptr) {
        for (char** ep = ::environ; *ep != nullptr; ++ep) {
            out_pspec.caller_env.emplace_back(*ep);
        }
    }
#else
    (void)inherit_environment;
#endif
    collect_core_homes(out_pspec.core_root, out_pspec.login_home, canonical_clean(state_dir_), {},
                       out_pspec.caller_env, out_pspec.deny_dirs);
    return validate_policy_paths(out_pspec, {});
}

Status PlatformWallEnforcer::wrap_argv(const jobs::WallSpec& spec,
                                       const std::string& directory,
                                       std::vector<std::string>& argv,
                                       std::vector<std::string>& environment,
                                       bool inherit_environment,
                                       std::vector<int>& preserve_fds) const {
    wall::WallPolicySpec pspec;
    if (Status bs = build_job_policy(spec, directory, argv, environment, inherit_environment, pspec); !bs.ok()) {
        return bs;
    }
    return wrap_with_plan(pspec, argv, nullptr, &preserve_fds, &environment);
}

Status PlatformWallEnforcer::wrap(const jobs::WallSpec& spec, core::held::SpawnRequest& request) {
    wall::WallPolicySpec pspec;
    if (Status bs = build_job_policy(spec, request.directory, request.argv, request.environment,
                                     request.inherit_environment, pspec);
        !bs.ok()) {
        return bs;
    }
    return wrap_with_plan(pspec, request.argv, &request, nullptr);
}

Status PlatformWallEnforcer::build_driver_policy(const drivers::SessionConfig& scfg,
                                                 const drivers::WallOptions& wopts,
                                                 wall::WallPolicySpec& pspec) const {
    pspec.role = wall::SeatRole::ai;
    pspec.admin_unwalled = false;
    pspec.seat_name = !scfg.ai_name.empty() ? scfg.ai_name : scfg.session_id;
    if (!is_valid_single_segment(pspec.seat_name)) {
        return Status{Code::invalid, 0, "wall refused: invalid seat_name"};
    }
    if (real_login_home_.empty() || real_login_home_ == "/") {
        return Status{Code::invalid, 0, "wall refused: cannot resolve OS user login_home"};
    }
    // Keep driver pspec.login_home on account_home (or state_dir_) so app/wall/policy.cpp's automatic
    // `<spec.login_home>/.nexus/server` deny does not block `HOME/.nexus/server/ais/<AI>/memory` when
    // `account_home` is set; `real_login_home_` is enforced explicitly via `deny_dirs`, `core_homes`,
    // and `validate_policy_paths` (`wall_floor`).
    pspec.login_home = !scfg.account_home.empty() ? scfg.account_home : state_dir_;
    pspec.core_root = core_root_;

    // Never grant account_home root as a write root: grant project_dir (or narrowed write_dirs[0] / state_dir/work/<ai>).
    if (!wopts.write_dirs.empty()) {
        pspec.ai_home = wopts.write_dirs.front();
        for (std::size_t i = 1; i < wopts.write_dirs.size(); ++i) {
            if (wopts.write_dirs[i] != pspec.ai_home) {
                pspec.extra_write_dirs.push_back(wopts.write_dirs[i]);
            }
        }
    } else {
        if (!scfg.project_dir.empty()) {
#if !defined(_WIN32)
            const std::string default_work = canonical_clean(state_dir_) + "/work/" + pspec.seat_name;
            struct stat pst{};
            if (::lstat(scfg.project_dir.c_str(), &pst) != 0 && errno == ENOENT &&
                canonical_clean(scfg.project_dir) == default_work) {
                std::string work_root_canon;
                if (Status wrs = ensure_owned_0700_subdir(state_dir_, "work", false, work_root_canon); !wrs.ok()) {
                    return wrs;
                }
                if (Status was = ensure_owned_0700_subdir(work_root_canon, pspec.seat_name, false, pspec.ai_home);
                    !was.ok()) {
                    return was;
                }
            } else {
                pspec.ai_home = scfg.project_dir;
            }
#else
            pspec.ai_home = scfg.project_dir;
#endif
        } else {
#if !defined(_WIN32)
            std::string work_root_canon;
            if (Status wrs = ensure_owned_0700_subdir(state_dir_, "work", false, work_root_canon); !wrs.ok()) {
                return wrs;
            }
            if (Status was = ensure_owned_0700_subdir(work_root_canon, pspec.seat_name, false, pspec.ai_home);
                !was.ok()) {
                return was;
            }
#else
            const fs::path work_ai = fs::path(state_dir_) / "work" / pspec.seat_name;
            std::error_code ec;
            fs::create_directories(work_ai, ec);
            pspec.ai_home = work_ai.string();
#endif
        }
        const std::string& mem = !wopts.memory_dir.empty() ? wopts.memory_dir : scfg.memory_dir;
        if (!mem.empty() && mem != pspec.ai_home) {
            pspec.extra_write_dirs.push_back(mem);
        }
    }

    if (Status ts = ensure_seat_tmp_dir(pspec.seat_name, pspec.tmp_dir); !ts.ok()) {
        return ts;
    }
    pspec.cwd = !wopts.cwd.empty() ? wopts.cwd : (!scfg.project_dir.empty() ? scfg.project_dir : pspec.ai_home);
    pspec.extra_read_dirs = !wopts.read_dirs.empty() ? wopts.read_dirs : scfg.read_dirs;

    auto add_deny = [&](const std::string& d) {
        if (d.empty()) return;
        if (std::find(pspec.deny_dirs.begin(), pspec.deny_dirs.end(), d) == pspec.deny_dirs.end()) {
            pspec.deny_dirs.push_back(d);
        }
    };
    for (const std::string& d : scfg.keep_out) add_deny(d);
    for (const std::string& d : wopts.keep_out) add_deny(d);

    auto add_home_cred_and_core_denies = [&](const std::string& raw_home) {
        if (raw_home.empty()) return;
        const std::string h = canonical_clean(raw_home);
        if (h.empty() || h == "/") return;
        add_deny(h + "/.ssh");
        add_deny(h + "/.config/nova-secrets");
        add_deny(h + "/.config/nova-bus");
        add_deny(h + "/.nexus/core");
    };
    add_home_cred_and_core_denies(scfg.account_home);
    add_home_cred_and_core_denies(real_login_home_);
    collect_core_homes(pspec.core_root, real_login_home_, canonical_clean(state_dir_),
                       !scfg.account_home.empty() ? canonical_clean(scfg.account_home) : std::string{},
                       pspec.caller_env, pspec.deny_dirs);

    pspec.net_deny = true;
    for (const std::string& tok : wopts.net_tcp) {
        std::uint16_t port = 0;
        if (!parse_tcp_port(tok, port)) {
            return Status{Code::invalid, 0, "wall refused: driver net_tcp entry is not a TCP port (1-65535): " + tok};
        }
        pspec.net_egress_tcp.push_back(port);
    }

    const std::vector<std::string>& eff_deny_write =
        !wopts.deny_write.empty() ? wopts.deny_write : scfg.deny_write;
#if defined(__linux__)
    // The Linux wall cannot hold a read-only hole inside a write grant without putting directory entries the AI
    // named into the plan (PR #1270, third read), so a driver or seat run setting deny_write fails closed.
    if (!eff_deny_write.empty()) {
        return Status{Code::invalid, 0,
                      "wall refused: deny_write is not enforced by the Linux wall yet; the driver is not started without it"};
    }
#endif
    pspec.deny_write = eff_deny_write;

    return validate_policy_paths(pspec, scfg.account_home, scfg.account);
}

Status PlatformWallEnforcer::wrap_seat_argv(const SeatWallRequest& req,
                                            std::vector<std::string>& argv,
                                            std::vector<std::string>& environment,
                                            std::vector<int>& preserve_fds) const {
    if (req.rw_paths.empty()) {
        return Status{Code::invalid, 0, "wall refused: seat has no writable root"};
    }

    drivers::SessionConfig scfg;
    scfg.ai_name = req.seat_name;
    scfg.account_home = req.account_home;
    scfg.project_dir = req.rw_paths.front();
    scfg.read_dirs = req.ro_paths;
    scfg.keep_out = req.keep_out;
    scfg.deny_write = req.deny_write;
    scfg.net_tcp = req.net_tcp;

    drivers::WallOptions wopts;
    wopts.admin = false;
    wopts.limited = true;
    wopts.cwd = !req.working_directory.empty() ? req.working_directory : req.rw_paths.front();
    wopts.write_dirs = req.rw_paths;
    wopts.read_dirs = req.ro_paths;
    wopts.keep_out = req.keep_out;
    wopts.deny_write = req.deny_write;
    wopts.net_tcp = req.net_tcp;

    wall::WallPolicySpec pspec;
    if (Status bs = build_driver_policy(scfg, wopts, pspec); !bs.ok()) {
        return bs;
    }
    pspec.preflight_command = true;
    pspec.argv = argv;

    auto is_stripped_env_name = [](const std::string& name) -> bool {
        if (name.rfind("LD_", 0) == 0 || name.rfind("DYLD_", 0) == 0) return true;
        static const char* const kStripped[] = {
            "SSH_AUTH_SOCK", "SSH_AGENT_PID", "SSH_CONNECTION", "SSH_CLIENT", "SSH_TTY",
            "GIT_ASKPASS", "SSH_ASKPASS", "SSH_ASKPASS_REQUIRE", "GIT_SSH", "GIT_SSH_COMMAND",
            "GIT_CREDENTIALS", "BASH_ENV", "ENV", "PROMPT_COMMAND", "IFS",
        };
        for (const char* b : kStripped) {
            if (name == b) return true;
        }
        return false;
    };

    for (const std::string& kv : environment) {
        pspec.caller_env.push_back(kv);
        const std::size_t eq = kv.find('=');
        if (eq != std::string::npos && eq > 0) {
            const std::string name = kv.substr(0, eq);
            const std::string val = kv.substr(eq + 1);
            if ((name == "NEXUS_APP_ROOT" || name == "NEXUS_CORE_HOME") &&
                !val.empty() && fs::path(val).is_absolute()) {
                const std::string cf = canonical_clean(val);
                if (!cf.empty() && cf != "/" &&
                    std::find(pspec.deny_dirs.begin(), pspec.deny_dirs.end(), cf) == pspec.deny_dirs.end()) {
                    pspec.deny_dirs.push_back(cf);
                }
            }
            if (!is_stripped_env_name(name)) {
                pspec.pass_env.push_back(name);
            }
        }
    }
    auto add_baseline_env = [&](const char* key, const char* fallback) {
        for (const std::string& existing : pspec.caller_env) {
            const std::size_t eq = existing.find('=');
            if (eq != std::string::npos && existing.substr(0, eq) == key) {
                return;
            }
        }
        std::string val;
        if (!core::platform::environment_value(key, val) || val.empty()) {
            if (fallback != nullptr) val = fallback;
        }
        if (!val.empty()) {
            pspec.caller_env.push_back(std::string(key) + "=" + val);
            pspec.pass_env.push_back(key);
        }
    };
    add_baseline_env("PATH", "/usr/local/bin:/usr/bin:/bin:/usr/sbin:/sbin");
    add_baseline_env("LANG", "C.UTF-8");
    add_baseline_env("USER", nullptr);
    add_baseline_env("LOGNAME", nullptr);

    return wrap_with_plan(pspec, argv, nullptr, &preserve_fds, &environment);
}

Status PlatformWallEnforcer::wrap_broker_argv(const BrokerWallRequest& req,
                                              std::vector<std::string>& argv,
                                              std::vector<std::string>& environment,
                                              std::vector<int>& preserve_fds) const {
    if (!is_valid_single_segment(req.run_name)) {
        return Status{Code::invalid, 0, "broker wall refused: invalid run name"};
    }
    if (real_login_home_.empty() || real_login_home_ == "/") {
        return Status{Code::invalid, 0, "broker wall refused: cannot resolve OS user login_home"};
    }
#if !defined(_WIN32)
    if (Status ds = verify_real_dir_nofol(req.scratch_dir, false); !ds.ok()) return ds;
#endif
    wall::WallPolicySpec pspec;
    // The server's own run, as v1 ran gh and ssh as the server login: the wall's server-configurable role, walled
    // (admin_unwalled stays false, and wrap_with_plan refuses an unwalled plan), with ssh allowed.
    pspec.role = wall::SeatRole::admin;
    pspec.admin_unwalled = false;
    pspec.seat_name = req.run_name;
    // As build_driver_policy: login_home is state_dir_ so the automatic <login_home>/.nexus/server deny does not
    // cover the broker's own directory; the real login home's credential and core directories are denied below.
    pspec.login_home = state_dir_;
    pspec.core_root = core_root_;
    pspec.ai_home = req.scratch_dir;
    pspec.tmp_dir = req.scratch_dir;
    pspec.cwd = req.scratch_dir;
    pspec.extra_read_dirs = req.read_dirs;
    pspec.no_ssh = false;
    pspec.strip_agent_env = true;
    pspec.no_unix_sockets_in_writes = false;  // the run's own agent socket lives in its scratch directory
    pspec.preflight_command = false;          // argv is the broker's; its words go to gh or the remote shell
    pspec.argv = argv;
    for (const char* sub : {"/.ssh", "/.config/nova-secrets", "/.config/nova-bus", "/.nexus/core"}) {
        const std::string d = canonical_clean(real_login_home_) + sub;
        if (std::find(pspec.deny_dirs.begin(), pspec.deny_dirs.end(), d) == pspec.deny_dirs.end()) {
            pspec.deny_dirs.push_back(d);
        }
    }
    collect_core_homes(pspec.core_root, real_login_home_, canonical_clean(state_dir_), std::string{},
                       pspec.caller_env, pspec.deny_dirs);
    pspec.net_deny = true;
    for (const std::string& tok : req.net_tcp) {
        std::uint16_t port = 0;
        if (!parse_tcp_port(tok, port)) {
            return Status{Code::invalid, 0, "broker wall refused: net_tcp entry is not a TCP port (1-65535): " + tok};
        }
        pspec.net_egress_tcp.push_back(port);
    }
    for (const std::string& kv : environment) {
        const std::size_t eq = kv.find('=');
        if (eq == std::string::npos || eq == 0) continue;
        pspec.caller_env.push_back(kv);
        pspec.pass_env.push_back(kv.substr(0, eq));
    }
    for (const char* key : {"PATH", "LANG"}) {
        bool have = false;
        for (const std::string& kv : pspec.caller_env) {
            if (kv.rfind(std::string(key) + "=", 0) == 0) have = true;
        }
        if (!have) {
            pspec.caller_env.push_back(std::string(key) + "=" +
                                       (std::string(key) == "PATH" ? "/usr/local/bin:/usr/bin:/bin" : "C.UTF-8"));
            pspec.pass_env.push_back(key);
        }
    }
    return wrap_with_plan(pspec, argv, nullptr, &preserve_fds, &environment, {}, &req);
}

drivers::Status PlatformWallEnforcer::wrap_driver(const drivers::SessionConfig& scfg,
                                                  const drivers::HarnessLaunchOptions& lopts,
                                                  std::vector<std::string>& argv,
                                                  std::vector<int>& preserve_fds) const {
    wall::WallPolicySpec pspec;
    if (Status bs = build_driver_policy(scfg, lopts.wall, pspec); !bs.ok()) {
        return drivers::Status::refused(bs.what);
    }
    if (lopts.wall.dial_fd.has_value()) {
        const int dfd = *lopts.wall.dial_fd;
        if (dfd < 3) return drivers::Status::refused("wall refused: dial fd must be >= 3");
        if (std::find(preserve_fds.begin(), preserve_fds.end(), dfd) == preserve_fds.end()) {
            return drivers::Status::refused("wall refused: the MCP bridge dial fd is not among the driver's kept fds");
        }
        pspec.dial_fds.push_back(dfd);
    }
    pspec.preflight_command = false;
    pspec.argv = argv;

    const Status st = wrap_with_plan(pspec, argv, nullptr, &preserve_fds, nullptr, scfg.account);
    if (!st.ok()) return drivers::Status::refused(st.what);
    return drivers::Status::ok();
}

}  // namespace nexus::app::engine
