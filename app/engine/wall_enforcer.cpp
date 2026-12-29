#include "app/engine/wall_enforcer.h"
#include "app/drivers/memory_loader.h"

#include "app/drivers/startup_text.h"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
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
           has_suffix_or_infix("/.aws") ||
           has_suffix_or_infix("/.gnupg") ||
           has_suffix_or_infix("/.kube") ||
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

// Adds an AI's own further write directory (its memory). One inside its home (home/working-memory, where v1's
// `home make` puts it: v1.0.80 src/server/one_home.cpp:193) is written through the home's grant already, so it is no
// grant of its own; it is still refused when it is a link or another user's. `written`: every directory the AI's sessions
// write (drivers::open_own_memory). A link in one of them is of the AI's making, and never leads to a grant. One that
// holds the home is refused later, with every other overlap (compute_expected_write_roots).
Status add_own_write_dir(wall::WallPolicySpec& pspec, const std::string& dir, std::vector<std::string> written) {
    if (dir.empty() || dir == pspec.ai_home) return Status{};
    std::string home;
    std::string own;
    if (Status s = expected_non_symlink_dir_path(pspec.ai_home, home); !s.ok()) return s;
    if (Status s = expected_non_symlink_dir_path(dir, own); !s.ok()) return s;
#if !defined(_WIN32)
    if (Status s = verify_real_dir_nofol(dir, false); !s.ok()) return s;
    written.push_back(pspec.ai_home);
    drivers::OwnMemory opened;
    if (const auto s = drivers::open_own_memory(written, dir, opened); !s.is_ok()) {
        return Status{Code::invalid, 0, "wall refused: " + s.message()};
    }
    struct stat held{};
    struct stat named{};
    const bool same = ::fstat(opened.fd, &held) == 0 && ::lstat(own.c_str(), &named) == 0 &&
                      held.st_dev == named.st_dev && held.st_ino == named.st_ino;
    ::close(opened.fd);
    if (!same) return Status{Code::invalid, 0, "wall refused: the directory changed while it was opened: " + dir};
#else
    (void)written;
#endif
    // Without case only where the home's own volume has none: on another, two spellings are two directories.
    if (is_same_or_under(own, home, detect_path_case_fold(home))) return Status{};
    pspec.extra_write_dirs.push_back(own);
    pspec.real_write_dirs.push_back(std::move(own));
    return Status{};
}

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
#if !defined(_WIN32)
        struct stat cst{};
        if (::lstat((account_home + "/.nexus/core").c_str(), &cst) == 0) {
            add_one(account_home + "/.nexus/core");
        }
#else
        add_one(account_home + "/.nexus/core");
#endif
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
    int mfd = ::memfd_create("nxwall-plan", MFD_CLOEXEC);
    if (mfd >= 0 && mfd < 3) {  // never a standard one: the child's own would be put over it
        const int up = ::fcntl(mfd, F_DUPFD_CLOEXEC, 3);
        ::close(mfd);
        mfd = up;
    }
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

// A whole decimal TCP port, 1-65535: no sign, no spaces, no names (v1's "ephemeral" is net_listen_tcp's 0).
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
    if (!state_dir_.empty()) add_vault_wrap_dir(state_dir_ + "-vault-wrap");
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

void PlatformWallEnforcer::set_sibling_homes_provider(SiblingHomesProvider fn) {
    std::lock_guard<std::mutex> lk(config_mu_);
    sibling_homes_provider_ = std::move(fn);
}

void PlatformWallEnforcer::set_written_dirs_provider(SiblingHomesProvider fn) {
    std::lock_guard<std::mutex> lk(config_mu_);
    written_dirs_provider_ = std::move(fn);
}

std::vector<std::string> PlatformWallEnforcer::written_dirs(std::string_view seat_name) const {
    SiblingHomesProvider fn;
    {
        std::lock_guard<std::mutex> lk(config_mu_);
        fn = written_dirs_provider_;
    }
    return fn ? fn(seat_name) : std::vector<std::string>{};
}

void PlatformWallEnforcer::set_login_seed_policy(LoginSeedPolicy fn) {
    std::lock_guard<std::mutex> lk(config_mu_);
    login_seed_policy_ = std::move(fn);
}

void PlatformWallEnforcer::set_on_login_seed_failed(OnLoginSeedFailed fn) {
    std::lock_guard<std::mutex> lk(config_mu_);
    on_login_seed_failed_ = std::move(fn);
}

void PlatformWallEnforcer::set_allowed_external_account_roots(std::vector<std::string> roots) {
    static const char* const kDisallowedTopRoots[] = {
        "/", "/Volumes", "/Users", "/home", "/tmp", "/private/tmp", "/var", "/private/var",
    };
    std::vector<std::string> cleaned;
    for (const std::string& raw : roots) {
        if (raw.empty() || raw[0] != '/' || raw == "/" || raw.find('\0') != std::string::npos) continue;
        const std::string c = canonical_clean(raw);
        if (c.empty() || c == "/") continue;
        bool bad_top = false;
        for (const char* top : kDisallowedTopRoots) {
            if (fold_wall_path(c, true) == fold_wall_path(top, true)) {
                bad_top = true;
                break;
            }
        }
        if (bad_top) continue;
        if (std::find(cleaned.begin(), cleaned.end(), c) == cleaned.end()) {
            cleaned.push_back(c);
        }
    }
    std::lock_guard<std::mutex> lk(config_mu_);
    allowed_external_account_roots_ = std::move(cleaned);
}

std::vector<std::string> PlatformWallEnforcer::sibling_homes_of(std::string_view seat_name) const {
    SiblingHomesProvider fn;
    {
        std::lock_guard<std::mutex> lk(config_mu_);
        fn = sibling_homes_provider_;
    }
    if (!fn || seat_name.empty()) return {};
    return fn(seat_name);
}

void PlatformWallEnforcer::populate_sibling_homes(std::string_view seat_name,
                                                  std::vector<std::string>& out) const {
    keep_out_listed_siblings(sibling_homes_of(seat_name), out);
}

void PlatformWallEnforcer::keep_out_listed_siblings(const std::vector<std::string>& raw_listed,
                                                    std::vector<std::string>& out) {
    // Only the outermost listed directories go into the plan (one keeps out all that is under it), each with links
    // followed above it alone, and none that is itself a link. Below such a directory the other AI writes: a link it put
    // there (its memory directory turned into one to /Users, say) would otherwise name this seat's own directories as
    // the other's and refuse this seat's start. The other AI's own start refuses a grant that is a link, so what one
    // points to is not its to keep.
    std::vector<std::string> listed;
    for (const std::string& raw : raw_listed) {
        if (raw.empty() || raw[0] != '/' || raw == "/") continue;
        if (raw.find('\0') != std::string::npos || raw.find('\n') != std::string::npos ||
            raw.find('\r') != std::string::npos) {
            continue;
        }
        std::string p = fs::path(raw).lexically_normal().generic_string();
        while (p.size() > 1 && p.back() == '/') p.pop_back();
        if (p.empty() || p == "/") continue;
        listed.push_back(std::move(p));
    }
    for (const std::string& p : listed) {
        const bool cf = detect_path_case_fold(p);
        const bool held = std::any_of(listed.begin(), listed.end(), [&](const std::string& q) {
            return q.size() < p.size() && is_same_or_under_raw(fold_wall_path(p, cf), fold_wall_path(q, cf));
        });
        std::string c;
        if (held || !expected_non_symlink_dir_path(p, c).ok()) continue;
        std::error_code ec;
        if (fs::is_symlink(fs::symlink_status(c, ec))) continue;
        if (std::find(out.begin(), out.end(), c) == out.end()) out.push_back(std::move(c));
    }
}

bool PlatformWallEnforcer::directory_holds(const std::string& outer, const std::string& inner) {
    std::string o;
    std::string i;
    if (!expected_non_symlink_dir_path(outer, o).ok() || !expected_non_symlink_dir_path(inner, i).ok()) return false;
    return is_same_or_under(i, o, detect_path_case_fold(o) || detect_path_case_fold(i));
}

bool PlatformWallEnforcer::is_allowed_external_account_home(const std::string& c_raw,
                                                            const std::string& exp_unres) const {
    if (c_raw.empty() || c_raw == "/" || exp_unres.empty() || exp_unres == "/") return false;
    static const char* const kForbiddenSystemTrees[] = {
        "/Applications", "/System", "/Library",
        "/usr", "/bin", "/sbin", "/lib", "/lib64", "/etc", "/opt",
        "/proc", "/sys", "/dev",
    };
    static const char* const kNeverEncloseRoots[] = {
        "/Volumes", "/Users", "/home", "/var", "/tmp", "/private/tmp", "/private/var",
    };
    const bool cf_raw = detect_path_case_fold(c_raw);
    for (const char* sys_root : kForbiddenSystemTrees) {
        const bool cf = cf_raw || detect_path_case_fold(sys_root);
        if (overlaps_forbidden(c_raw, sys_root, cf) || overlaps_forbidden(exp_unres, sys_root, cf)) {
            return false;
        }
    }
    for (const char* top_root : kNeverEncloseRoots) {
        const bool cf = cf_raw || detect_path_case_fold(top_root);
        if (is_same_or_under(top_root, c_raw, cf) || is_same_or_under(top_root, exp_unres, cf)) {
            return false;
        }
    }
    std::vector<std::string> roots;
    {
        std::lock_guard<std::mutex> lk(config_mu_);
        roots = allowed_external_account_roots_;
    }
    if (roots.empty()) return false;
    for (const std::string& root_dir : roots) {
        if (root_dir.empty() || root_dir == "/") continue;
        const bool cf = cf_raw || detect_path_case_fold(root_dir);
        const std::string f_root = fold_wall_path(root_dir, cf);
        const std::string f_raw = fold_wall_path(c_raw, cf);
        const std::string f_exp = fold_wall_path(exp_unres, cf);
        if (f_raw != f_root && f_exp != f_root &&
            is_same_or_under_raw(f_raw, f_root) && is_same_or_under_raw(f_exp, f_root)) {
            return true;
        }
    }
    return false;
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

// Whether `dir` is exactly one of the seat's own MCP endpoint directories, <state_dir>/mcp/<seat>/ep-<...> (row 1.3),
// after symlinks are resolved and the case and the macOS firmlink folded. The state allow-list holds no mcp rule:
// this exact place is the only way into <state_dir>/mcp, for the driver's mcp_config_dir alone.
static bool is_own_mcp_endpoint_dir(const std::string& c_state, bool fold, const std::string& seat_name,
                                    const std::string& dir) {
    if (c_state.empty() || dir.empty() || !is_valid_single_segment(seat_name)) return false;
    const std::string f_dir = fold_wall_path(canonical_clean(dir), fold);
    const std::string f_own = fold_wall_path(c_state, fold) + "/mcp/" + (fold ? ascii_lower(seat_name) : seat_name);
    const std::size_t slash = f_dir.rfind('/');
    if (slash == std::string::npos || slash != f_own.size() || f_dir.compare(0, slash, f_own) != 0) return false;
    const std::string leaf = f_dir.substr(slash + 1);
    return is_valid_single_segment(leaf) && leaf.size() > 3u && leaf.compare(0, 3, "ep-") == 0;
}

bool has_nested_account_secrets(const std::string& dir) {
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
}

Status PlatformWallEnforcer::check_state_dir_allowlist(const std::string& seat_name,
                                                       const std::string& c_path,
                                                       const std::string& raw_label,
                                                       const std::string& own_account,
                                                       bool case_fold,
                                                       bool is_write) const {
    // <state>/mcp has no rule here: the driver's own endpoint directory is held to its exact place instead (row 1.3).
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
        (void)own_account;
        auto strict_child_raw = [&](const std::string& parent) -> bool {
            return is_same_or_under_raw(f_path, parent) && f_path != parent;
        };
        auto under_rel_drivers_raw = [&](const std::string& rel_root) -> bool {
            if (!strict_child_raw(rel_root) || f_path.size() <= rel_root.size() + 1) return false;
            const std::string rel = f_path.substr(rel_root.size() + 1);
            const std::size_t sl = rel.find('/');
            if (sl == std::string::npos || sl == 0) return false;
            return strict_child_raw(rel_root + "/" + rel.substr(0, sl) + "/drivers");
        };
        auto ro_bin_or_build_raw = [&](const std::string& base_root) -> bool {
            return strict_child_raw(base_root + "/builds") ||
                   is_same_or_under_raw(f_path, base_root + "/harness-binaries") ||
                   strict_child_raw(base_root + "/current/drivers") ||
                   strict_child_raw(base_root + "/drivers") ||
                   under_rel_drivers_raw(base_root + "/releases");
        };
        const bool ok = is_same_or_under_raw(f_path, f_state + "/work/" + f_seat) ||
                        is_same_or_under_raw(f_path, f_state + "/tmp/" + f_seat) ||
                        is_same_or_under_raw(f_path, f_state + "/ais/" + f_seat) ||
                        is_same_or_under_raw(f_path, f_state + "/server/ais/" + f_seat + "/memory") ||
                        (!is_write && (wall::push_guard_place(f_path, f_state) || ro_bin_or_build_raw(f_state) ||
                                       ro_bin_or_build_raw(f_state + "/server")));
        // Each AI's way to the server's git (git_grant.h) is that AI's alone.
        // (A server's own directory may be the "server" below this one.)
        bool anothers = false;
        for (const std::string& ways : {f_state + "/drivers/git-ways", f_state + "/server/drivers/git-ways"}) {
            anothers = anothers || (is_same_or_under_raw(f_path, ways) && !is_same_or_under_raw(f_path, ways + "/" + f_seat + ".home") &&
                                    !is_same_or_under_raw(f_path, ways + "/" + f_seat + ".any"));
        }
        if (!ok || anothers) {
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

Status PlatformWallEnforcer::check_policy_state_dir_allowlist(const wall::WallPolicySpec& pspec,
                                                              const std::string& c_path,
                                                              const std::string& raw_label,
                                                              const std::string& own_account,
                                                              bool is_write) const {
    Status s = check_state_dir_allowlist(pspec.seat_name, c_path, raw_label, own_account, state_case_fold_, is_write);
    if (s.ok()) return s;

    (void)own_account;
    const std::string f_state = fold_wall_path(canonical_clean(state_dir_), state_case_fold_);
    if (f_state.empty() || c_path.empty() || !is_valid_single_segment(pspec.seat_name)) return s;
    const std::string c_own_harn = fold_wall_path(canonical_clean(pspec.own_harness_home), state_case_fold_);
    const std::string c_own_acct = fold_wall_path(canonical_clean(pspec.own_account_home), state_case_fold_);
    const std::string f_seat = state_case_fold_ ? ascii_lower(pspec.seat_name) : pspec.seat_name;

    std::vector<std::string> allowed_harness_roots;
    for (const char* raw_drv : {"claude", "codex", "antigravity", "grok", "muse"}) {
        const std::string drv = state_case_fold_ ? ascii_lower(raw_drv) : std::string(raw_drv);
        const std::string suffix = "/harness/" + drv + "/" + f_seat;
        const bool harn_matches =
            !c_own_harn.empty() && c_own_harn.size() > suffix.size() &&
            c_own_harn.compare(c_own_harn.size() - suffix.size(), suffix.size(), suffix) == 0;
        const bool acct_matches =
            !c_own_acct.empty() && (c_own_acct == f_state + suffix || c_own_acct == f_state + "/server" + suffix);
        if (harn_matches || acct_matches) {
            allowed_harness_roots.push_back(f_state + suffix);
            allowed_harness_roots.push_back(f_state + "/server" + suffix);
        }
        // A further account's home, <seat>/<account>: that one, and no other of the seat's. A sign-in's seat is the
        // directory beside one, <ai>/.signin-<account>.
        const std::string accounts = f_state + "/harness-accounts/" + drv + "/";
        for (const std::string& own : {c_own_harn, c_own_acct}) {
            if (own.compare(0, accounts.size(), accounts) != 0) continue;
            const std::string rel = own.substr(accounts.size());
            const std::size_t slash = rel.find('/');
            if (slash == std::string::npos) continue;
            const std::string ai = rel.substr(0, slash), leaf = rel.substr(slash + 1);
            const bool own_seat = f_seat.rfind(".signin-", 0) == 0 ? leaf == f_seat : ai == f_seat;
            if (own_seat && is_valid_single_segment(ai) && is_valid_single_segment(leaf)) allowed_harness_roots.push_back(own);
        }
    }
    if (allowed_harness_roots.empty()) return s;

    auto matches_allowed_harness_root = [&](const std::string& candidate) -> bool {
        const std::string f_path = fold_wall_path(candidate, state_case_fold_);
        if (f_path.empty()) return false;
        if (f_path == f_state || is_same_or_under_raw(f_state, f_path)) return false;
        if (!is_same_or_under_raw(f_path, f_state)) return true;
        for (const std::string& root : allowed_harness_roots) {
            if (is_same_or_under_raw(f_path, root)) return true;
        }
        return false;
    };
    const std::string canon_p = canonical_clean(c_path);
    if (matches_allowed_harness_root(c_path) &&
        (canon_p.empty() || canon_p == c_path || matches_allowed_harness_root(canon_p))) {
        return Status{};
    }
    return s;
}

Status PlatformWallEnforcer::compute_expected_write_roots(const wall::WallPolicySpec& pspec,
                                                          std::vector<std::string>& out_writes) const {
    out_writes.clear();
    std::string expected_ai;
    if (Status s = expected_non_symlink_dir_path(pspec.ai_home, expected_ai); !s.ok()) return s;
    if (pspec.tmp_dir.empty() && pspec.extra_write_dirs.empty()) {
        // A vendor's sign-in (wrap_login): its own directory and nothing else, its temporary files in it too.
        out_writes.push_back(std::move(expected_ai));
        return Status{};
    }
    std::string expected_tmp_arg;
    if (Status s = expected_non_symlink_dir_path(pspec.tmp_dir, expected_tmp_arg); !s.ok()) return s;
    const std::string expected_tmp = canonical_clean(state_dir_) + "/tmp/" + pspec.seat_name;
    if (expected_tmp_arg != expected_tmp) {
        return Status{Code::invalid, 0, "wall refused: per-seat tmp_dir does not match state_dir/tmp/<seat>"};
    }
    if (overlaps_forbidden(expected_ai, expected_tmp, state_case_fold_ || detect_path_case_fold(expected_ai))) {
        return Status{Code::invalid, 0, "wall refused: write grant roots cannot be nested"};
    }
    if (!pspec.ai_home_read_only) out_writes.push_back(expected_ai);
    out_writes.push_back(expected_tmp);
    for (const std::string& w : pspec.extra_write_dirs) {
        if (w.empty()) {
            return Status{Code::invalid, 0, "wall refused: empty extra write path"};
        }
        std::string exp_w;
        if (Status s = expected_non_symlink_dir_path(w, exp_w); !s.ok()) return s;
        if (exp_w != w && std::find(pspec.real_write_dirs.begin(), pspec.real_write_dirs.end(), w) !=
                              pspec.real_write_dirs.end()) {
            return Status{Code::invalid, 0, "wall refused: a link was put above the directory: " + w};
        }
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

void PlatformWallEnforcer::add_vault_wrap_dir(const std::string& dir) {
    if (dir.empty() || dir[0] != '/') return;
    const std::string c = canonical_clean(dir);
    if (c.empty() || c == "/") return;
    if (std::find(vault_wrap_dirs_.begin(), vault_wrap_dirs_.end(), c) == vault_wrap_dirs_.end()) {
        vault_wrap_dirs_.push_back(c);
    }
}

Status PlatformWallEnforcer::validate_policy_paths(const wall::WallPolicySpec& pspec,
                                                   const std::string& account_home,
                                                   const std::string& own_account) const {
    const std::string c_state = canonical_clean(state_dir_);
    const std::string c_home = canonical_clean(account_home);
    const std::string c_own_acct = canonical_clean(pspec.own_account_home);

    if (!pspec.ai_home_read_only && !c_home.empty() && !pspec.ai_home.empty()) {
        const std::string c_ai = canonical_clean(pspec.ai_home);
        if (!c_ai.empty() && overlaps_forbidden(c_ai, c_home)) {
            return Status{Code::invalid, 0, "wall refused: project_dir cannot equal or overlap account_home"};
        }
    }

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
        if (Status sas = check_policy_state_dir_allowlist(pspec, raw, raw, own_account, is_write); !sas.ok()) return sas;
        if (Status sas = check_policy_state_dir_allowlist(pspec, c, raw, own_account, is_write); !sas.ok()) return sas;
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
        for (const std::string& sib : pspec.sibling_homes) {
            if (sib.empty()) continue;
            const bool sib_fold = path_fold || detect_path_case_fold(sib);
            if (is_same_or_under(c, sib, sib_fold) || (is_write && overlaps_forbidden(c, sib, sib_fold))) {
                return Status{Code::invalid, 0,
                              "wall refused: path overlaps sibling AI directory: " + raw};
            }
        }
        // The seat keys' wrapping key (app/vault/include/nexus/vault/wrap.h): never granted, nor read through a
        // directory that holds it.
        for (const std::string& wd : vault_wrap_dirs_) {
            if (overlaps_forbidden(c, wd, path_fold || detect_path_case_fold(wd))) {
                return Status{Code::invalid, 0,
                              "wall refused: path holds or is the vault's wrapping key directory: " + raw};
            }
        }
        if (is_write) {
            if (!c_home.empty() &&
                fold_wall_path(c, path_fold) == fold_wall_path(c_home, path_fold) &&
                (c_own_acct.empty() || fold_wall_path(c, path_fold) != fold_wall_path(c_own_acct, path_fold))) {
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

    if (Status s = check_path(pspec.ai_home, !pspec.ai_home_read_only, true); !s.ok()) return s;
    if (Status s = check_path(pspec.tmp_dir, true, true); !s.ok()) return s;
    if (Status s = check_path(pspec.cwd, false, false); !s.ok()) return s;
    for (const std::string& w : pspec.extra_write_dirs) {
        if (Status s = check_path(w, true, true); !s.ok()) return s;
    }
    for (const std::string& r : pspec.extra_read_dirs) {
        if (Status s = check_path(r, false, true); !s.ok()) return s;
    }
    // The seat's own MCP configuration directory, <state_dir>/mcp/<seat>/<endpoint>, read only (row 1.3). It is held
    // to that exact place rather than passed through wall_floor: the floor refuses all of ~/.nexus but a short list
    // and has no seat to narrow by, so an exception there would open every seat's endpoints to any read grant.
    if (!pspec.mcp_config_dir.empty()) {
        const bool fold = state_case_fold_ || detect_path_case_fold(c_state);
        if (has_sensitive_cred_segment(pspec.mcp_config_dir) ||
            !is_own_mcp_endpoint_dir(c_state, fold, pspec.seat_name, pspec.mcp_config_dir)) {
            return Status{Code::invalid, 0,
                          "wall refused: MCP config directory is not one of the seat's own endpoints under "
                          "state_dir/mcp/<seat>/ep-*: " + pspec.mcp_config_dir};
        }
    }
    for (const std::string& ef : pspec.extra_exec_files) {
        if (Status s = check_path(ef, false, true); !s.ok()) return s;
    }
    return Status{};
}

Status PlatformWallEnforcer::wrap_with_plan(const wall::WallPolicySpec& pspec,
                                            std::vector<std::string>& argv,
                                            core::held::SpawnRequest* held_req,
                                            std::vector<int>* driver_preserve_fds,
                                            std::vector<std::string>* out_env,
                                            const std::string& own_account,
                                            const BrokerWallRequest* broker,
                                            std::string* wall_line) const {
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

    wall::WallPolicySpec compiled_spec = pspec;
    if (held_req != nullptr) {
        for (const auto& channel : held_req->channels) {
            for (const int fd : channel.target_fds) {
                if (fd >= 3) compiled_spec.preserve_fds.push_back(fd);
            }
        }
    } else if (driver_preserve_fds != nullptr) {
        compiled_spec.preserve_fds.insert(compiled_spec.preserve_fds.end(),
                                         driver_preserve_fds->begin(), driver_preserve_fds->end());
    }
    const wall::HostCapabilities host = wall::probe_host_wall();
    wall::WallPlan plan = wall::build_plan(compiled_spec, host);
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
    if (wall_line != nullptr) *wall_line = plan.wall_line;
    if (plan.write_dirs.size() != expected_writes.size()) {
        return Status{Code::invalid, 0, "wall refused: write_dirs count mismatch in built plan"};
    }
    for (std::size_t i = 0; i < expected_writes.size(); ++i) {
        if (plan.write_dirs[i] != expected_writes[i]) {
            return Status{Code::invalid, 0,
                          "wall refused: exact write root mismatch in built plan: " + plan.write_dirs[i]};
        }
    }
    // A broker run is held to its own request instead: the scratch directory (expected_writes above) and its grants.
    if (broker != nullptr) {
        for (const std::string& rd : plan.read_dirs) {
            if (std::find(broker_reads.begin(), broker_reads.end(), rd) == broker_reads.end() &&
                std::find(broker_reads.begin(), broker_reads.end(), canonical_clean(rd)) == broker_reads.end()) {
                return Status{Code::invalid, 0, "wall refused: broker run read grant outside its request: " + rd};
            }
        }
    }
    const std::vector<std::string> none;
    for (const std::string& wd : broker != nullptr ? none : plan.write_dirs) {
        if (Status sas = check_policy_state_dir_allowlist(pspec, wd, wd, own_account, true); !sas.ok()) return sas;
        if (Status sas = check_policy_state_dir_allowlist(pspec, canonical_clean(wd), wd, own_account, true); !sas.ok()) {
            return sas;
        }
    }
    const std::string c_state_post = canonical_clean(state_dir_);
    const bool fold_post = state_case_fold_ || detect_path_case_fold(c_state_post);
    for (const std::string& rd : broker != nullptr ? none : plan.read_dirs) {
        // The driver's own MCP endpoint directory, held to its exact place in validate_policy_paths.
        if (!pspec.mcp_config_dir.empty() && canonical_clean(rd) == canonical_clean(pspec.mcp_config_dir) &&
            is_own_mcp_endpoint_dir(c_state_post, fold_post, pspec.seat_name, rd)) {
            continue;
        }
        if (Status sas = check_policy_state_dir_allowlist(pspec, rd, rd, own_account, false); !sas.ok()) return sas;
        if (Status sas = check_policy_state_dir_allowlist(pspec, canonical_clean(rd), rd, own_account, false); !sas.ok()) {
            return sas;
        }
    }
    for (const std::string& ef : broker != nullptr ? none : plan.exec_files) {
        if (Status sas = check_policy_state_dir_allowlist(pspec, ef, ef, own_account, false); !sas.ok()) return sas;
        if (Status sas = check_policy_state_dir_allowlist(pspec, canonical_clean(ef), ef, own_account, false); !sas.ok()) {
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
        // The plan descriptor itself is created after serialization and closes before the harness exec.
        std::string encoded;
        std::string ser_err;
        if (!wall::serialize_linux_plan(plan.linux_plan, encoded, &ser_err)) {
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
    out_pspec.state_dir = canonical_clean(state_dir_);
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
    populate_sibling_homes(out_pspec.seat_name, out_pspec.sibling_homes);
    collect_core_homes(out_pspec.core_root, out_pspec.login_home, canonical_clean(state_dir_), {},
                       out_pspec.caller_env, out_pspec.deny_dirs);
    for (const std::string& wd : vault_wrap_dirs_) {
        out_pspec.deny_dirs.push_back(wd);
        out_pspec.protected_dirs.push_back(wd);
    }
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

std::string PlatformWallEnforcer::seat_harness_home(const std::string& login_home,
                                                    drivers::Harness harness,
                                                    const std::string& seat_name) {
    const std::string hname(drivers::harness_name(harness));
    if (login_home.empty() || !is_valid_single_segment(hname) || !is_valid_single_segment(seat_name)) {
        return {};
    }
    return canonical_clean(login_home) + "/.nexus/server/harness/" + hname + "/" + seat_name;
}

void PlatformWallEnforcer::seed_harness_login_once(const std::string& state_dir,
                                                   const std::string& login_home,
                                                   drivers::Harness harness,
                                                   const std::string& account,
                                                   const std::string& target_ai,
                                                   const std::string& dst_account_home,
                                                   const std::vector<std::string>& all_configured_ais,
                                                   bool* out_seed_failed) {
    if (out_seed_failed != nullptr) *out_seed_failed = false;
#if !defined(_WIN32)
    std::vector<std::string> rel_dirs;
    const char* leaf_file = nullptr;
    switch (harness) {
        case drivers::Harness::Codex:
            rel_dirs = {".codex"};
            leaf_file = "auth.json";
            break;
        case drivers::Harness::Grok:
            rel_dirs = {".grok"};
            leaf_file = "auth.json";
            break;
        case drivers::Harness::Antigravity:
            rel_dirs = {".gemini", "antigravity-cli"};
            leaf_file = "antigravity-oauth-token";
            break;
        case drivers::Harness::Muse:
            rel_dirs = {".config", "muse"};
            leaf_file = "auth.json";
            break;
        case drivers::Harness::Claude:
        case drivers::Harness::Mock:
            return;
    }
    if (leaf_file == nullptr || !is_valid_single_segment(account) || !is_valid_single_segment(target_ai) ||
        state_dir.empty() || state_dir[0] != '/' || dst_account_home.empty() || dst_account_home[0] != '/') {
        return;
    }
    const std::string drv_name(drivers::harness_name(harness));
    if (!is_valid_single_segment(drv_name)) return;

    const std::string eff_lh = !login_home.empty() ? canonical_clean(login_home) : resolve_os_login_home();
    const std::string c_state = canonical_clean(state_dir);
    const std::string c_dst = canonical_clean(dst_account_home);
    if (c_state.empty() || c_state == "/" || c_dst.empty() || c_dst == "/") return;

    // Verify dst_account_home is a managed harness/<driver>/<target_ai> path under state_dir or eff_lh.
    std::string auto_parent;
    std::vector<std::string> auto_segs;
    // `further`: <sub_name>/<driver>/<target_ai>/<account>, the home of a further account (drivers/rooms.h harness_home).
    auto match_managed = [&](const std::string& base_parent, const std::string& sub_name, bool further = false) -> bool {
        if (base_parent.empty()) return false;
        const std::string hroot = base_parent + "/" + sub_name;
        const bool cf = detect_path_case_fold(c_dst) || detect_path_case_fold(base_parent);
        if (!is_same_or_under(c_dst, hroot, cf)) return false;
        const std::string f_dst = fold_macos_firmlink(c_dst);
        const std::string f_hr = fold_macos_firmlink(hroot);
        if (f_dst.size() <= f_hr.size() + 1) return false;
        std::string rel = f_dst.substr(f_hr.size() + 1);
        std::string own;
        if (further) {
            const std::size_t last = rel.rfind('/');
            if (last == std::string::npos) return false;
            own = rel.substr(last + 1);
            if (cf ? ascii_lower(own) != ascii_lower(account) : own != account) return false;
            rel.resize(last);
        }
        const std::size_t sl = rel.find('/');
        if (sl == std::string::npos || sl == 0 || sl + 1 >= rel.size() || rel.find('/', sl + 1) != std::string::npos) {
            return false;
        }
        const std::string dseg = rel.substr(0, sl);
        const std::string lseg = rel.substr(sl + 1);
        if (!is_valid_single_segment(dseg) || !is_valid_single_segment(lseg)) return false;
        const bool deq = cf ? (ascii_lower(dseg) == ascii_lower(drv_name)) : (dseg == drv_name);
        const bool aeq = cf ? (ascii_lower(lseg) == ascii_lower(target_ai)) : (lseg == target_ai);
        if (!deq || !aeq) return false;
        auto_parent = base_parent;
        auto_segs = {sub_name, dseg, lseg};
        if (further) auto_segs.push_back(own);
        return true;
    };
    const bool managed =
        match_managed(c_state, "harness") ||
        match_managed(c_state, "harness-accounts", /*further=*/true) ||
        match_managed(c_state + "/server", "harness") ||
        (!eff_lh.empty() && match_managed(eff_lh + "/.nexus/server", "harness")) ||
        (!eff_lh.empty() && match_managed(eff_lh + "/.nexus", "harness"));
    if (!managed) return;

    const int dflags = O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC;
    const uid_t me = ::geteuid();

    // F1: Check server-held marker <c_state>/migration/login-seeded/<account> (outside every AI's wall).
    // Its text: "claimed\t<ai>\t<provider>\n" from the claim until the copy's result, then "<ai>\n" for a copy made or
    // "failed\t<ai>\t<provider>\n" (app/engine/models/LoginSeed.tla).
    const std::string claim_line = "claimed\t" + target_ai + "\t" + drv_name + "\n";
    bool resume_claim = false;
    {
        struct stat st_lst{};
        if (::lstat(c_state.c_str(), &st_lst) == 0 && !S_ISLNK(st_lst.st_mode) && S_ISDIR(st_lst.st_mode)) {
            const int s_fd = ::open(c_state.c_str(), dflags);
            if (s_fd >= 0) {
                struct stat sfst{};
                const int mig_fd = (::fstat(s_fd, &sfst) == 0 && S_ISDIR(sfst.st_mode) && sfst.st_uid == me)
                                       ? ::openat(s_fd, "migration", dflags)
                                       : -1;
                ::close(s_fd);
                if (mig_fd >= 0) {
                    struct stat mfst{};
                    const int ls_fd = (::fstat(mig_fd, &mfst) == 0 && S_ISDIR(mfst.st_mode) && mfst.st_uid == me)
                                          ? ::openat(mig_fd, "login-seeded", dflags)
                                          : -1;
                    ::close(mig_fd);
                    if (ls_fd >= 0) {
                        struct stat lsfst{};
                        struct stat mkst{};
                        bool already =
                            (::fstat(ls_fd, &lsfst) == 0 && S_ISDIR(lsfst.st_mode) && lsfst.st_uid == me &&
                             ::fstatat(ls_fd, account.c_str(), &mkst, AT_SYMLINK_NOFOLLOW) == 0);
                        // A marker with no result is a server that ended between its claim and its result. An empty
                        // one copied nothing, and one that names this AI copied to this AI alone: either is taken up
                        // again. One that names another AI stays that AI's.
                        if (already && S_ISREG(mkst.st_mode) && mkst.st_uid == me && mkst.st_nlink == 1) {
                            const int rfd = ::openat(ls_fd, account.c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
                            if (rfd >= 0) {
                                char head[512];
                                const ssize_t n = ::read(rfd, head, sizeof(head));
                                ::close(rfd);
                                const std::string_view was(head, n > 0 ? static_cast<std::size_t>(n) : 0);
                                resume_claim = n == 0 || was == claim_line;
                            }
                        }
                        ::close(ls_fd);
                        if (already && !resume_claim) return;
                    }
                }
            }
        }
    }

    bool dst_exists = false;
    {
        struct stat dst_lst{};
        if (::lstat(dst_account_home.c_str(), &dst_lst) == 0) {
            if (S_ISLNK(dst_lst.st_mode) || !S_ISDIR(dst_lst.st_mode)) return;
            dst_exists = true;
        }
    }

    // Never from <state_dir>/harness or harness-accounts, which hold the live homes of v2's own AIs.
    (void)all_configured_ais;
    auto read_owned_regular_nofollow = [&](const std::string& src_root, std::string& out_bytes) -> bool {
        out_bytes.clear();
        if (src_root.empty() || src_root[0] != '/') return false;
        const std::string c_src = canonical_clean(src_root);
        if (c_src.empty() || c_src == "/" ||
            fold_wall_path(c_src, true) == fold_wall_path(c_dst, true) ||
            is_same_or_under(c_src, c_state + "/harness", true) ||
            is_same_or_under(c_src, c_state + "/harness-accounts", true) ||
            is_same_or_under(c_src, c_state + "/server/harness", true)) {
            return false;
        }
        struct stat rlst{};
        if (::lstat(src_root.c_str(), &rlst) != 0 || S_ISLNK(rlst.st_mode) || !S_ISDIR(rlst.st_mode)) {
            return false;
        }
        int cur_fd = ::open(src_root.c_str(), dflags);
        if (cur_fd < 0) return false;
        struct stat cfst{};
        if (::fstat(cur_fd, &cfst) != 0 || !S_ISDIR(cfst.st_mode) || cfst.st_uid != me) {
            ::close(cur_fd);
            return false;
        }
        for (const std::string& part : rel_dirs) {
            const int nxt = ::openat(cur_fd, part.c_str(), dflags);
            ::close(cur_fd);
            cur_fd = nxt;
            if (cur_fd < 0) return false;
            if (::fstat(cur_fd, &cfst) != 0 || !S_ISDIR(cfst.st_mode) || cfst.st_uid != me) {
                ::close(cur_fd);
                return false;
            }
        }
        struct stat flst{};
        if (::fstatat(cur_fd, leaf_file, &flst, AT_SYMLINK_NOFOLLOW) != 0 ||
            !S_ISREG(flst.st_mode) || flst.st_uid != me || flst.st_nlink != 1 ||
            flst.st_size <= 0 || flst.st_size > 1048576) {
            ::close(cur_fd);
            return false;
        }
        const int ffd = ::openat(cur_fd, leaf_file, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
        ::close(cur_fd);
        if (ffd < 0) return false;
        struct stat ffst{};
        if (::fstat(ffd, &ffst) != 0 || !S_ISREG(ffst.st_mode) || ffst.st_uid != me ||
            ffst.st_nlink != 1 || ffst.st_dev != flst.st_dev || ffst.st_ino != flst.st_ino ||
            ffst.st_size != flst.st_size) {
            ::close(ffd);
            return false;
        }
        out_bytes.resize(static_cast<std::size_t>(ffst.st_size));
        std::size_t off = 0;
        while (off < out_bytes.size()) {
            const ssize_t nr = ::read(ffd, out_bytes.data() + off, out_bytes.size() - off);
            if (nr < 0) {
                if (errno == EINTR) continue;
                ::close(ffd);
                out_bytes.clear();
                return false;
            }
            if (nr == 0) break;
            off += static_cast<std::size_t>(nr);
        }
        ::close(ffd);
        if (off != out_bytes.size()) {
            out_bytes.clear();
            return false;
        }
        return true;
    };

    std::vector<std::string> candidates;
    // This server's own retired shared home alone. A v1 that still runs keeps its logins to itself: a token that is good once
    // may not have two holders. Its import brings each of them, once v1 has stopped (app/migration/importer_roster.cpp).
    candidates.push_back(c_state + "/accounts/" + account);

    std::string login_bytes;
    bool found_login = false;
    for (const std::string& cand : candidates) {
        if (read_owned_regular_nofollow(cand, login_bytes)) {
            found_login = true;
            break;
        }
    }
    // Nit 2: Skip writing any marker when no legacy v1 login file exists.
    if (!found_login) return;

    // The login appears whole or not at all: written beside its place, synced, then renamed there. What stands there
    // already stays, but for an empty file of this user's, which is no login.
    auto write_whole_0600 = [&](const std::string& dir_path, const char* fname, std::string_view content) -> bool {
        const int dfd = ::open(dir_path.c_str(), dflags);
        if (dfd < 0) return false;
        struct stat there{};
        if (::fstatat(dfd, fname, &there, AT_SYMLINK_NOFOLLOW) == 0
                ? !(S_ISREG(there.st_mode) && there.st_uid == me && there.st_size == 0)
                : errno != ENOENT) {
            ::close(dfd);
            return false;
        }
        const std::string part = std::string(fname) + ".nexus-copy";
        (void)::unlinkat(dfd, part.c_str(), 0);
        const int wfd = ::openat(dfd, part.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
        if (wfd < 0) {
            ::close(dfd);
            return false;
        }
        std::size_t off = 0;
        bool ok = true;
        while (off < content.size()) {
            const ssize_t nw = ::write(wfd, content.data() + off, content.size() - off);
            if (nw < 0) {
                if (errno == EINTR) continue;
                ok = false;
                break;
            }
            off += static_cast<std::size_t>(nw);
        }
        ok = ok && ::fsync(wfd) == 0;
        ::close(wfd);
        ok = ok && ::renameat(dfd, part.c_str(), dfd, fname) == 0;
        if (ok) {
            (void)::fsync(dfd);
        } else {
            (void)::unlinkat(dfd, part.c_str(), 0);
        }
        ::close(dfd);
        return ok;
    };

    // Item 3: Dedicated no-follow destination login probe (never calls read_owned_regular_nofollow, which rejects
    // <state_dir>/harness source roots). If the AI already holds its own valid regular login file, skip seeding
    // without touching migration/login-seeded or reporting failure.
    auto dst_has_regular_login_nofollow = [&](const std::string& dst_root) -> bool {
        if (dst_root.empty() || dst_root[0] != '/') return false;
        struct stat rlst{};
        if (::lstat(dst_root.c_str(), &rlst) != 0 || S_ISLNK(rlst.st_mode) || !S_ISDIR(rlst.st_mode)) {
            return false;
        }
        int cur_fd = ::open(dst_root.c_str(), dflags);
        if (cur_fd < 0) return false;
        struct stat cfst{};
        if (::fstat(cur_fd, &cfst) != 0 || !S_ISDIR(cfst.st_mode) || cfst.st_uid != me) {
            ::close(cur_fd);
            return false;
        }
        for (const std::string& part : rel_dirs) {
            const int nxt = ::openat(cur_fd, part.c_str(), dflags);
            ::close(cur_fd);
            cur_fd = nxt;
            if (cur_fd < 0) return false;
            if (::fstat(cur_fd, &cfst) != 0 || !S_ISDIR(cfst.st_mode) || cfst.st_uid != me) {
                ::close(cur_fd);
                return false;
            }
        }
        struct stat flst{};
        if (::fstatat(cur_fd, leaf_file, &flst, AT_SYMLINK_NOFOLLOW) != 0 ||
            !S_ISREG(flst.st_mode) || flst.st_uid != me || flst.st_nlink != 1 ||
            flst.st_size <= 0 || flst.st_size > 1048576) {
            ::close(cur_fd);
            return false;
        }
        const int ffd = ::openat(cur_fd, leaf_file, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
        ::close(cur_fd);
        if (ffd < 0) return false;
        struct stat ffst{};
        const bool ok_reg = (::fstat(ffd, &ffst) == 0 && S_ISREG(ffst.st_mode) && ffst.st_uid == me &&
                             ffst.st_nlink == 1 && ffst.st_dev == flst.st_dev && ffst.st_ino == flst.st_ino &&
                             ffst.st_size == flst.st_size);
        ::close(ffd);
        return ok_reg;
    };
    const bool dst_has_login = dst_exists && dst_has_regular_login_nofollow(dst_account_home);
    if (dst_has_login && !resume_claim) return;

    // Atomically claim <c_state>/migration/login-seeded/<account> with O_EXCL first; hold marker_fd open while
    // copying so any destination failure records "failed\t<ai>\t<provider>\n" into the marker for the engine
    // to surface to the person via Starlark.
    struct stat st_dir{};
    if (::lstat(c_state.c_str(), &st_dir) != 0 || S_ISLNK(st_dir.st_mode) || !S_ISDIR(st_dir.st_mode)) {
        std::error_code ec;
        std::filesystem::create_directories(c_state, ec);
    }
    std::string mig_canon, ls_canon;
    if (!ensure_owned_0700_subdir(c_state, "migration", false, mig_canon).ok() ||
        !ensure_owned_0700_subdir(mig_canon, "login-seeded", false, ls_canon).ok()) {
        return;
    }
    const int ls_dfd = ::open(ls_canon.c_str(), dflags);
    if (ls_dfd < 0) return;
    const int marker_fd =
        ::openat(ls_dfd, account.c_str(),
                 O_WRONLY | (resume_claim ? 0 : (O_CREAT | O_EXCL)) | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC, 0600);
    if (marker_fd < 0) {
        ::close(ls_dfd);
        return;
    }
    // The new line is written over the claim, and only then is the rest cut off: a server that ends in between leaves
    // a marker whose first line, all that is read of it, is already the result, and never an empty one.
    auto write_marker = [&](const std::string& line) -> bool {
        ssize_t nw = -1;
        do {
            nw = ::pwrite(marker_fd, line.data(), line.size(), 0);
        } while (nw < 0 && errno == EINTR);
        return nw == static_cast<ssize_t>(line.size()) && ::ftruncate(marker_fd, nw) == 0 && ::fsync(marker_fd) == 0;
    };
    // The claim is on disk before the copy starts: a server that ends in between finds whose copy it was.
    if (!write_marker(claim_line) || ::fsync(ls_dfd) != 0) {
        ::close(marker_fd);
        ::close(ls_dfd);
        return;
    }
    auto seal_marker = [&](const std::string& content) {
        (void)write_marker(content);
        ::close(marker_fd);
        (void)::fsync(ls_dfd);
        ::close(ls_dfd);
    };

    auto perform_copy = [&]() -> bool {
        if (!dst_exists) {
            struct stat pst{};
            if (auto_parent.empty()) return false;
            if (::lstat(auto_parent.c_str(), &pst) != 0 || !S_ISDIR(pst.st_mode)) {
                std::error_code ec;
                std::filesystem::create_directories(auto_parent, ec);
            }
            std::string cur = auto_parent;
            for (const std::string& seg : auto_segs) {
                std::string next;
                if (!ensure_owned_0700_subdir(cur, seg, false, next).ok()) return false;
                cur = std::move(next);
            }
        }
        if (!verify_real_dir_nofol(dst_account_home, false).ok()) return false;
        const std::string dst_canon = canonical_clean(dst_account_home);

        std::string cur_dir = dst_canon;
        for (const std::string& part : rel_dirs) {
            std::string next_dir;
            if (!ensure_owned_0700_subdir(cur_dir, part, false, next_dir).ok()) return false;
            cur_dir = std::move(next_dir);
        }
        if (write_whole_0600(cur_dir, leaf_file, login_bytes)) return true;
        return dst_has_regular_login_nofollow(dst_canon);
    };

    if (dst_has_login || perform_copy()) {
        seal_marker(target_ai + "\n");
    } else {
        seal_marker("failed\t" + target_ai + "\t" + drv_name + "\n");
        if (out_seed_failed != nullptr) *out_seed_failed = true;
    }
#else
    (void)state_dir;
    (void)login_home;
    (void)harness;
    (void)account;
    (void)target_ai;
    (void)dst_account_home;
    (void)all_configured_ais;
#endif
}

namespace {

// ais.json's limit_keeps_out for one AI (v1 wall.ts limitOf: its own directory stays readable inside a kept-out place, and
// a kept-out place inside its directory is denied). The wall reads only what it names, so a place that holds the AI's own
// directories is not denied whole, which would refuse them: nothing else in it is granted, and a directory of the AI's
// roster entry that is, is refused here by name.
// `more`: another directory of its own. The seat runner's selected write roots, and what the server names for
// the run to read, may also sit inside a kept-out ancestor. They do not exempt configured reads or override a keep-out
// that names one of them itself.
Status place_keep_out(const std::vector<std::string>& kept_out, wall::WallPolicySpec& pspec,
                      const drivers::SessionConfig& scfg, const std::string& more = {},
                      const std::vector<std::string>& seat_writes = {}) {
    std::vector<std::string> own;
    if (!more.empty()) own.push_back(more);
    for (const std::string& d : {pspec.ai_home, scfg.project_dir, scfg.account_home, scfg.memory_dir, pspec.own_harness_home})
        if (!d.empty()) own.push_back(canonical_clean(d));
    std::vector<std::string> resolved_writes;
    for (const std::string& d : seat_writes)
        if (!d.empty()) resolved_writes.push_back(canonical_clean(d));
    const auto under = [](std::string p, std::string dir) {
#if defined(__APPLE__)
        for (std::string* s : {&p, &dir})
            for (char& c : *s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
#endif
        return p == dir || (p.size() > dir.size() && p.compare(0, dir.size(), dir) == 0 && p[dir.size()] == '/');
    };
    const auto push = [](std::vector<std::string>& to, const std::string& d) {
        if (std::find(to.begin(), to.end(), d) == to.end()) to.push_back(d);
    };
    for (const std::string& raw : kept_out) {
        if (raw.empty()) continue;
        const std::string place = canonical_clean(raw);
        const auto holds = [&](const std::string& d) { return under(d, place); };
        const auto holds_write = [&](const std::string& d) { return holds(d) && !under(place, d); };
        // Inside a directory the run is given, it is closed whatever lies in it: that grant would open all of it.
        const auto given_whole = [&](const std::string& d) { return under(place, d); };
        const bool covered = std::any_of(own.begin(), own.end(), given_whole) ||
                             std::any_of(resolved_writes.begin(), resolved_writes.end(), given_whole);
        // Nor is one that holds a directory of the AI's own open inside another: it cannot be both. Where the place is that
        // directory, there is nothing else in it.
        const auto same = [&](const std::string& d) { return under(place, d) && under(d, place); };
        const bool all_own = std::any_of(own.begin(), own.end(), same) ||
                             std::any_of(resolved_writes.begin(), resolved_writes.end(), same);
        if (covered && !all_own &&
            (std::any_of(own.begin(), own.end(), holds) || std::any_of(resolved_writes.begin(), resolved_writes.end(), holds))) {
            return Status{Code::invalid, 0, "wall refused: grant_inside_deny: " + raw + ", which limit_keeps_out keeps out, is "
                                            "inside a directory the AI has, and holds another that it needs; move that one out of it"};
        }
        if (std::any_of(own.begin(), own.end(), holds) ||
            (!covered && std::any_of(resolved_writes.begin(), resolved_writes.end(), holds_write))) {
            for (const std::string& d : pspec.extra_read_dirs) {
                const std::string named = canonical_clean(d);
                if ((holds(named) || under(place, named)) && std::none_of(own.begin(), own.end(), [&](const std::string& o) { return under(named, o); })) {
                    return Status{Code::invalid, 0, "wall refused: grant_inside_deny: the directory " + d +
                                                        " is inside, or holds, " + raw +
                                                        ", which limit_keeps_out keeps out"};
                }
            }
            continue;
        }
        if (std::any_of(own.begin(), own.end(), [&](const std::string& o) { return under(place, o); })) {
            push(pspec.inner_deny_dirs, raw);
        } else {
            push(pspec.deny_dirs, raw);
        }
    }
    return Status{};
}

#if defined(__APPLE__)
// A limited AI, and an AI's own shell command, does not write what its git runs, or is told to run: a hook, or a config line
// that names a program, would run outside the wall when somebody else uses git there (v1 codex_account.py
// permission_settings, and Claude's own sandbox). Where .git is there at the start, so that an AI can still make its first;
// and .git stays in its place, or a rename would take these out from under their paths. Commits, branches, tags and gc are
// not touched. A .git that is no directory (a linked worktree's, a submodule's) names where the repository is: it is not
// written at all (v1 wall.ts). The rules hold for any case of the names, and for names not there yet.
void protect_existing_git_root(wall::WallPolicySpec& spec) {
    const std::string git = canonical_clean(spec.ai_home) + "/.git";
    struct stat st{};
    if (::lstat(git.c_str(), &st) != 0) return;

    const auto deny_write = [&](const std::string& path) {
        if (std::find(spec.deny_write.begin(), spec.deny_write.end(), path) == spec.deny_write.end()) {
            spec.deny_write.push_back(path);
        }
    };
    if (S_ISDIR(st.st_mode)) {
        for (const char* leaf : {"/hooks", "/config", "/commondir"}) deny_write(git + leaf);
    } else {
        deny_write(git);
    }
    spec.keep_in_place.push_back(git);
}
#endif

#if !defined(_WIN32)
// v1 env.ts claudeTmpOf and makeClaudeTmp: Claude's own temporary directory ($CLAUDE_CODE_TMPDIR), which must be short
// for its sockets. v1 measured (2.1.322, with Claude's own sandbox on) that past 44 bytes for claude-<uid> in it Claude
// goes to /tmp/claude-<uid> instead, which every AI of the login shares and the wall does not write. In v2, whose wall is
// round the whole process, 2.1.311 keeps its files in the long directory too and only makes no socket directory there
// (mini-m5, 2026-12-24). So, as v1: short, by /tmp's real path, private to this login, and one an AI, named by its own
// temporary directory (FNV-1a).
// `look_only`: its path, and nothing made.
Status claude_short_tmp(const std::string& tmp, bool look_only, std::string& out) {
    std::string of = tmp;
    while (of.size() > 1 && of.back() == '/') of.pop_back();
    std::uint32_t h = 2166136261u;
    for (const char c : of) h = (h ^ static_cast<unsigned char>(c)) * 16777619u;
    char name[16];
    std::snprintf(name, sizeof(name), "/nx-%08x", h);
    char real[PATH_MAX];
    if (look_only) {
        out = std::string(::realpath("/tmp", real) != nullptr ? real : "/tmp") + name;
        return Status{};
    }
    // Made, or found, private (0700) and this login's, and never through a link; a mode the AI widened is put back.
    return ensure_owned_0700_subdir(::realpath("/tmp", real) != nullptr ? real : "/tmp", name + 1, false, out);
}
#endif

}  // namespace

Status PlatformWallEnforcer::build_driver_policy(const drivers::SessionConfig& scfg,
                                                 const drivers::WallOptions& wopts,
                                                 const std::vector<std::string>& listed_siblings,
                                                 wall::WallPolicySpec& pspec,
                                                 const std::vector<std::string>& server_reads) const {
    pspec.role = wall::SeatRole::ai;
    pspec.admin_unwalled = false;
    pspec.seat_name = !scfg.ai_name.empty() ? scfg.ai_name : scfg.session_id;
    if (!is_valid_single_segment(pspec.seat_name)) {
        return Status{Code::invalid, 0, "wall refused: invalid seat_name"};
    }
    if (real_login_home_.empty() || real_login_home_ == "/") {
        return Status{Code::invalid, 0, "wall refused: cannot resolve OS user login_home"};
    }
    pspec.login_home = real_login_home_;
    pspec.core_root = core_root_;
    pspec.state_dir = canonical_clean(state_dir_);
    keep_out_listed_siblings(listed_siblings, pspec.sibling_homes);

    // Never grant account_home root as a write root: grant project_dir (or narrowed write_dirs[0] / state_dir/work/<ai>).
    if (!wopts.write_dirs.empty()) {
        pspec.ai_home = wopts.write_dirs.front();
        for (std::size_t i = 1; i < wopts.write_dirs.size(); ++i) {
            if (Status ws = add_own_write_dir(pspec, wopts.write_dirs[i], written_dirs(pspec.seat_name)); !ws.ok()) return ws;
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
        if (Status ms = add_own_write_dir(pspec, mem, written_dirs(pspec.seat_name)); !ms.ok()) return ms;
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
    std::vector<std::string> kept_out = scfg.keep_out;
    kept_out.insert(kept_out.end(), wopts.keep_out.begin(), wopts.keep_out.end());
    if (!kept_out.empty()) {
        auto seat_writes = pspec.extra_write_dirs;
        seat_writes.push_back(pspec.tmp_dir);
        seat_writes.insert(seat_writes.end(), server_reads.begin(), server_reads.end());
        if (Status ks = place_keep_out(kept_out, pspec, scfg, {}, seat_writes); !ks.ok()) return ks;
    }
    // After the kept-out places, which judge what the AI's configuration names; the floor and the rest judge these below.
    for (const std::string& d : server_reads) {
        if (std::find(pspec.extra_read_dirs.begin(), pspec.extra_read_dirs.end(), d) == pspec.extra_read_dirs.end()) {
            pspec.extra_read_dirs.push_back(d);
        }
    }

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
    for (const std::string& wd : vault_wrap_dirs_) {
        pspec.deny_dirs.push_back(wd);
        pspec.protected_dirs.push_back(wd);
    }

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
    std::vector<std::string> server_reads = req.server_ro_paths;
    if (!req.own_harness_reads.empty()) {
        // Folders of the seat's own harness home (an Antigravity AI's answers that agy wrote to a file): the home is
        // named so that the checks know them for the seat's own, and only these folders are granted.
        pspec.own_harness_home = canonical_clean(req.account_home);
        server_reads.insert(server_reads.end(), req.own_harness_reads.begin(), req.own_harness_reads.end());
    }
    if (Status bs = build_driver_policy(scfg, wopts, req.sibling_homes, pspec, server_reads); !bs.ok()) {
        return bs;
    }
#if defined(__APPLE__)
    if (req.own_command) protect_existing_git_root(pspec);
#endif
    pspec.preflight_command = !req.own_command;
    pspec.scan_argv_for_secrets = !req.own_command;
    pspec.ssh_stand_in_dir = req.stand_in_dir;
    if (req.own_command) {
        // As v1's project shell (project_tools.py shell_command, which names no --net-deny): any machine, any port, this
        // machine's own too, and on Linux a server of its own. Not port 22: no wall of v2's has it (no_ssh). No Unix
        // socket either, so no other AI's tools and no daemon that listens on one.
        pspec.net_deny = false;
        pspec.net_egress_tcp.clear();
#if defined(__linux__)
        // What its git runs to reach the server (nexus-wall-exec git-connect).
        if (const std::string helper = resolve_wall_exec_bin(nullptr); !helper.empty()) pspec.helper_exec_files.push_back(helper);
#endif
    }
    if (req.own_command) pspec.explicit_env.push_back("HOME=" + pspec.tmp_dir);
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

    const Status ws = wrap_with_plan(pspec, argv, nullptr, &preserve_fds, &environment, {}, nullptr, req.wall_line);
#if defined(__linux__)
    // What the command leaves behind stays its child, so that its end reaches it (process_tree.h).
    if (ws.ok() && req.own_command) argv.insert(argv.begin() + 1, "--subreaper");
#endif
    return ws;
}

void PlatformWallEnforcer::add_binary_grant(wall::WallPolicySpec& pspec, const std::string& account,
                                            const std::vector<std::string>& argv,
                                            const std::map<std::string, std::string>* driver_env) const {
#if !defined(_WIN32)
    // F3: Add the resolved harness binary's directory (realpath) as a read-only dir when outside system roots
    // and safe under the seat's wall_floor + state_dir allow-list (e.g. ~/sdk/codex-0.153.4, ~/.local/bin/muse,
    // ~/.nexus/server/harness-binaries/..., ~/.nexus/server/current/drivers/muse/bin).
    if (!argv.empty() && !argv[0].empty()) {
        std::string spelled_cmd;
        if (argv[0].find('/') != std::string::npos) {
            spelled_cmd = (argv[0][0] == '/') ? argv[0] : (pspec.cwd + "/" + argv[0]);
        } else {
            std::string search_path = "/usr/bin:/bin";
            if (driver_env != nullptr) {
                const auto pit = driver_env->find("PATH");
                if (pit != driver_env->end() && !pit->second.empty()) search_path = pit->second;
            } else if (const char* ep = std::getenv("PATH"); ep != nullptr && ep[0] != '\0') {
                search_path = ep;
            }
            std::size_t pos = 0;
            while (pos <= search_path.size()) {
                const std::size_t sep = search_path.find(':', pos);
                const std::string ent =
                    search_path.substr(pos, sep == std::string::npos ? std::string::npos : sep - pos);
                if (!ent.empty() && ent[0] == '/') {
                    const std::string cand = (ent == "/" ? "" : ent) + "/" + argv[0];
                    struct stat cst{};
                    if (::stat(cand.c_str(), &cst) == 0 && S_ISREG(cst.st_mode) && ::access(cand.c_str(), X_OK) == 0) {
                        spelled_cmd = cand;
                        break;
                    }
                }
                if (sep == std::string::npos) break;
                pos = sep + 1;
            }
        }
        char rbuf[PATH_MAX];
        struct stat bst{};
        if (!spelled_cmd.empty() && ::realpath(spelled_cmd.c_str(), rbuf) != nullptr &&
            ::stat(rbuf, &bst) == 0 && S_ISREG(bst.st_mode)) {
            const fs::path rbin(rbuf);
            const std::string raw_bin_dir = rbin.parent_path().string();
            const std::vector<std::string> sys_roots =
#if defined(__APPLE__)
                wall::darwin_system_roots();
#else
                wall::linux_system_roots();
#endif
            bool in_sys_roots = false;
            for (const std::string& sr : sys_roots) {
                if (!sr.empty() && is_same_or_under(raw_bin_dir, sr)) {
                    in_sys_roots = true;
                    break;
                }
            }
            if (!in_sys_roots) {
                auto is_safe_auto_bin_dir = [&](const std::string& cand_dir) -> bool {
                    if (cand_dir.empty() || cand_dir[0] != '/' || cand_dir == "/" ||
                        has_sensitive_cred_segment(cand_dir) || has_nested_account_secrets(cand_dir)) {
                        return false;
                    }
                    const std::string c_cand = canonical_clean(cand_dir);
                    if (c_cand.empty() || c_cand == "/") return false;
                    for (const char* top : {"/", "/Users", "/home", "/tmp", "/private", "/private/tmp",
                                            "/var", "/private/var", "/Volumes", "/System"}) {
                        if (fold_wall_path(c_cand, true) == fold_wall_path(top, true)) return false;
                    }
                    const std::string c_lh = canonical_clean(pspec.login_home);
                    const std::string c_rlh = canonical_clean(real_login_home_);
                    const std::string c_st = canonical_clean(state_dir_);
                    for (const std::string& h : {c_lh, c_rlh}) {
                        if (h.empty()) continue;
                        if (is_same_or_under(h, c_cand)) return false;
                        for (const char* tcc : {"/Documents", "/Desktop", "/Downloads", "/Movies",
                                                "/Music", "/Pictures", "/Photos", "/Library"}) {
                            if (overlaps_forbidden(c_cand, h + tcc, true)) return false;
                        }
                    }
                    if (!c_st.empty() && is_same_or_under(c_st, c_cand)) return false;
                    for (const std::string& d : pspec.deny_dirs) {
                        if (!d.empty() && overlaps_forbidden(c_cand, canonical_clean(d), true)) return false;
                    }
                    for (const std::string& sib : pspec.sibling_homes) {
                        if (!sib.empty() && overlaps_forbidden(c_cand, sib, true)) return false;
                    }
                    if (!check_policy_state_dir_allowlist(pspec, c_cand, c_cand, account, false).ok()) {
                        return false;
                    }
                    std::vector<std::string> core_homes;
                    std::vector<std::string> tmp_denies;
                    collect_core_homes(pspec.core_root, pspec.login_home, c_st, {}, pspec.caller_env, tmp_denies);
                    for (const std::string& td : tmp_denies) {
                        if (td.find("core") != std::string::npos) core_homes.push_back(td);
                    }
                    std::vector<std::string> dropped;
                    const std::string ai_ref = pspec.ai_home.empty() ? "/" : canonical_clean(pspec.ai_home);
                    (void)wall::wall_floor({c_cand}, ai_ref, pspec.login_home, core_homes, &dropped);
                    return dropped.empty();
                };

                const std::string c_bin_file = canonical_clean(rbin.string());
                const std::string c_bin_parent = canonical_clean(raw_bin_dir);
                auto is_shared_multi_tool_bin_dir = [&](const std::string& dir_c) -> bool {
                    if (dir_c.empty()) return false;
                    if (ascii_lower(fs::path(dir_c).filename().string()) == "harness-binaries") return true;
                    for (const std::string& h_raw : {pspec.login_home, real_login_home_}) {
                        if (h_raw.empty()) continue;
                        const std::string hc = canonical_clean(h_raw);
                        if (hc.empty() || hc == "/") continue;
                        for (const char* sub : {"/.local/bin", "/bin", "/.cargo/bin", "/go/bin"}) {
                            if (fold_wall_path(dir_c, true) == fold_wall_path(hc + sub, true)) {
                                return true;
                            }
                        }
                    }
                    return false;
                };
                if (is_shared_multi_tool_bin_dir(c_bin_parent)) {
                    // Shared multi-tool directory (~/.local/bin, ~/bin, ~/.cargo/bin, ~/go/bin, harness-binaries):
                    // grant ONLY the single resolved executable file literal, never the directory or sibling binaries.
                    if (!c_bin_file.empty() && is_safe_auto_bin_dir(c_bin_file) &&
                        std::find(pspec.extra_exec_files.begin(), pspec.extra_exec_files.end(), c_bin_file) ==
                            pspec.extra_exec_files.end()) {
                        pspec.extra_exec_files.push_back(c_bin_file);
                    }
                } else {
                    // Dedicated package directory (<prefix>/drivers/<drv> or ~/sdk/codex-0.153.4/...):
                    // grant the package/binary directory read-only so sibling driver libraries load.
                    std::string chosen_dir;
                    if (rbin.parent_path().filename() == "bin") {
                        const fs::path drv_dir = rbin.parent_path().parent_path();
                        if (drv_dir.parent_path().filename() == "drivers" &&
                            is_valid_single_segment(drv_dir.filename().string()) &&
                            is_safe_auto_bin_dir(drv_dir.string())) {
                            chosen_dir = canonical_clean(drv_dir.string());
                        }
                    }
                    if (chosen_dir.empty() && is_safe_auto_bin_dir(raw_bin_dir)) {
                        chosen_dir = c_bin_parent;
                    }
                    if (!chosen_dir.empty() &&
                        std::find(pspec.extra_read_dirs.begin(), pspec.extra_read_dirs.end(), chosen_dir) ==
                            pspec.extra_read_dirs.end()) {
                        pspec.extra_read_dirs.push_back(chosen_dir);
                    }
                }
            }
        }
    }
#endif
#if defined(_WIN32)
    (void)pspec;
    (void)account;
    (void)argv;
    (void)driver_env;
#endif
}

std::vector<std::string> PlatformWallEnforcer::sibling_homes(std::string_view seat_name) const {
    std::vector<std::string> out;
    populate_sibling_homes(seat_name, out);
    return out;
}

drivers::Status PlatformWallEnforcer::wrap_login(const LoginWall& login, std::vector<std::string>& argv,
                                                 std::vector<int>& preserve_fds) const {
#if defined(_WIN32)
    (void)login;
    (void)argv;
    (void)preserve_fds;
    return drivers::Status::refused("wall refused: no vendor sign-in runs on this system");
#else
    if (!is_valid_single_segment(login.seat_name)) return drivers::Status::refused("wall refused: invalid seat_name");
    if (real_login_home_.empty() || real_login_home_ == "/") {
        return drivers::Status::refused("wall refused: cannot resolve OS user login_home");
    }
    // The stage is a directory of the account's own home, itself no link: a home of another seat or harness, or any
    // other place, is refused below as a driver's would be.
    const std::string home = canonical_clean(login.account_home);
    std::string stage;
    if (Status ss = expected_non_symlink_dir_path(login.stage, stage); !ss.ok()) return drivers::Status::refused(ss.what);
    if (home.empty() || home == "/" || stage.size() <= home.size() + 1 || stage.compare(0, home.size(), home) != 0 ||
        stage[home.size()] != '/' || stage.find('/', home.size() + 1) != std::string::npos) {
        return drivers::Status::refused("wall refused: a sign-in's directory lies in its account's home");
    }
    wall::WallPolicySpec pspec;
    pspec.role = wall::SeatRole::ai;
    pspec.seat_name = login.seat_name;
    pspec.login_home = real_login_home_;
    pspec.core_root = core_root_;
    pspec.state_dir = canonical_clean(state_dir_);
    pspec.ai_home = stage;
    pspec.cwd = stage;
    pspec.own_harness_home = home;
    pspec.own_account_home = home;
    pspec.sibling_homes = login.sibling_homes;
    collect_core_homes(pspec.core_root, pspec.login_home, canonical_clean(state_dir_), home, pspec.caller_env,
                       pspec.deny_dirs);
    for (const std::string& wd : vault_wrap_dirs_) {     // as for a driver
        pspec.deny_dirs.push_back(wd);
        pspec.protected_dirs.push_back(wd);
    }
    pspec.net_deny = true;
    pspec.net_egress_tcp = {443};
    pspec.net_listen_tcp = login.listen_tcp;
    pspec.terminal = login.terminal;
    add_binary_grant(pspec, login.account, argv, nullptr);
    pspec.preflight_command = false;
    pspec.argv = argv;
    if (const Status vs = validate_policy_paths(pspec, std::string(), login.account); !vs.ok()) {
        return drivers::Status::refused(vs.what);
    }
    if (const Status st = wrap_with_plan(pspec, argv, nullptr, &preserve_fds, nullptr, login.account); !st.ok()) {
        return drivers::Status::refused(st.what);
    }
    return drivers::Status::ok();
#endif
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
    pspec.state_dir = canonical_clean(state_dir_);
    pspec.ai_home = req.scratch_dir;
    pspec.tmp_dir = req.scratch_dir;
    pspec.cwd = req.scratch_dir;
    pspec.extra_read_dirs = req.read_dirs;
    pspec.no_ssh = false;
    pspec.strip_agent_env = true;
    pspec.scan_argv_for_secrets = false;      // checked exactly by the walled runner (BrokerOwned)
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
    // The vault's wrapping key, as for a driver and a job.
    for (const std::string& wd : vault_wrap_dirs_) {
        pspec.deny_dirs.push_back(wd);
        pspec.protected_dirs.push_back(wd);
    }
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
                                                  std::vector<int>& preserve_fds,
                                                  std::map<std::string, std::string>* driver_env) const {
    wall::WallPolicySpec pspec;
    pspec.role = wall::SeatRole::ai;
    pspec.admin_unwalled = false;
    pspec.seat_name = !scfg.ai_name.empty() ? scfg.ai_name : scfg.session_id;
    if (!is_valid_single_segment(pspec.seat_name)) return drivers::Status::refused("wall refused: invalid seat_name");
    if (real_login_home_.empty() || real_login_home_ == "/") {
        return drivers::Status::refused("wall refused: cannot resolve OS user login_home");
    }
    pspec.login_home = real_login_home_;
    pspec.core_root = core_root_;
    pspec.state_dir = canonical_clean(state_dir_);
    const bool room_only = drivers::uses_project_shell(scfg.harness);
    if (room_only) {
        if (scfg.account_home.empty() || lopts.wall.cwd.empty()) {
            return drivers::Status::refused("wall refused: this harness needs an account and private room");
        }
        pspec.ai_home = lopts.wall.cwd;
        pspec.ai_home_read_only = true;
    } else if (!scfg.project_dir.empty()) {
#if !defined(_WIN32)
        const std::string default_work = canonical_clean(state_dir_) + "/work/" + pspec.seat_name;
        struct stat pst{};
        if (::lstat(scfg.project_dir.c_str(), &pst) != 0 && errno == ENOENT &&
            canonical_clean(scfg.project_dir) == default_work) {
            std::string work_root_canon;
            if (Status wrs = ensure_owned_0700_subdir(state_dir_, "work", false, work_root_canon); !wrs.ok()) {
                return drivers::Status::refused(wrs.what);
            }
            if (Status was = ensure_owned_0700_subdir(work_root_canon, pspec.seat_name, false, pspec.ai_home);
                !was.ok()) {
                return drivers::Status::refused(was.what);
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
            return drivers::Status::refused(wrs.what);
        }
        if (Status was = ensure_owned_0700_subdir(work_root_canon, pspec.seat_name, false, pspec.ai_home); !was.ok()) {
            return drivers::Status::refused(was.what);
        }
#else
        const fs::path work_ai = fs::path(state_dir_) / "work" / pspec.seat_name;
        std::error_code ec;
        fs::create_directories(work_ai, ec);
        pspec.ai_home = work_ai.string();
#endif
    }
    if (Status ts = ensure_seat_tmp_dir(pspec.seat_name, pspec.tmp_dir); !ts.ok()) {
        return drivers::Status::refused(ts.what);
    }
    pspec.cwd = !lopts.wall.cwd.empty() ? lopts.wall.cwd
                                       : (!scfg.project_dir.empty() ? scfg.project_dir : pspec.ai_home);
    // The home the request gives it, and an AI's only: a session with no AI has none of its own.
    if (!scfg.ai_name.empty() && !scfg.account_home.empty()) pspec.own_harness_home = canonical_clean(scfg.account_home);
    populate_sibling_homes(pspec.seat_name, pspec.sibling_homes);
    if (!room_only) {
        pspec.extra_read_dirs = scfg.read_dirs;
        if (Status ms = add_own_write_dir(pspec, scfg.memory_dir, written_dirs(pspec.seat_name)); !ms.ok()) {
            return drivers::Status::refused(ms.what);
        }
    }
    if (!scfg.account_home.empty()) {
        if (scfg.account_home[0] != '/' || scfg.account_home == "/" ||
            has_sensitive_cred_segment(scfg.account_home)) {
            return drivers::Status::refused("wall refused: invalid or sensitive account_home: " + scfg.account_home);
        }
        std::string exp_acct_unres;
        if (Status es = expected_non_symlink_dir_path(scfg.account_home, exp_acct_unres); !es.ok()) {
            return drivers::Status::refused(es.what);
        }
        const std::string c_state = canonical_clean(state_dir_);
        const std::string c_lh = canonical_clean(pspec.login_home);
        const std::string c_real_lh = canonical_clean(real_login_home_);
        const std::string c_ai = canonical_clean(room_only ? scfg.project_dir : pspec.ai_home);
        const std::string c_raw = canonical_clean(scfg.account_home);
        if (c_raw.empty() || c_raw == "/") {
            return drivers::Status::refused("wall refused: invalid account_home root");
        }
        if ((!c_lh.empty() && is_same_or_under(c_lh, c_raw)) ||
            (!c_real_lh.empty() && is_same_or_under(c_real_lh, c_raw))) {
            return drivers::Status::refused("wall refused: account_home cannot equal or enclose login_home");
        }
        if (!c_state.empty() && is_same_or_under(c_state, c_raw)) {
            return drivers::Status::refused("wall refused: account_home cannot equal or enclose state_dir");
        }
        if (!c_ai.empty() && overlaps_forbidden(c_raw, c_ai)) {
            return drivers::Status::refused("wall refused: account_home cannot equal or overlap project_dir");
        }
        for (const std::string& sib : pspec.sibling_homes) {
            if (sib.empty()) continue;
            const bool sib_cf = detect_path_case_fold(c_raw) || detect_path_case_fold(sib);
            if (overlaps_forbidden(c_raw, sib, sib_cf) || overlaps_forbidden(exp_acct_unres, sib, sib_cf)) {
                return drivers::Status::refused("wall refused: account_home overlaps sibling AI directory");
            }
        }

        std::string auto_parent_root;
        std::vector<std::string> auto_segments;
        bool matched_managed_home = false;
        // `account`: <sub_name>/<driver>/<seat>/<the session's account>, a further account's home (drivers/rooms.h).
        auto check_harness_root = [&](const std::string& base_parent, const std::string& sub_name,
                                      bool account = false) -> drivers::Status {
            if (base_parent.empty()) return drivers::Status::ok();
            const std::string harn_root = base_parent + "/" + sub_name;
            const bool cf = state_case_fold_ || detect_path_case_fold(c_raw) || detect_path_case_fold(base_parent);
            if (!is_same_or_under(c_raw, harn_root, cf)) return drivers::Status::ok();
            const std::string f_raw = fold_macos_firmlink(c_raw);
            const std::string f_harn = fold_macos_firmlink(harn_root);
            if (f_raw.size() <= f_harn.size() + 1) {
                return drivers::Status::refused("wall refused: account_home cannot be harness root");
            }
            std::string rel = f_raw.substr(f_harn.size() + 1);
            std::string account_seg;
            if (account) {
                const std::size_t last = rel.rfind('/');
                account_seg = last == std::string::npos ? std::string() : rel.substr(last + 1);
                rel.resize(last == std::string::npos ? 0 : last);
                if (!is_valid_single_segment(account_seg) ||
                    (cf ? ascii_lower(account_seg) != ascii_lower(scfg.account) : account_seg != scfg.account)) {
                    return drivers::Status::refused("wall refused: harness account_home must be its own account's");
                }
            }
            const std::size_t slash = rel.find('/');
            if (slash == std::string::npos || slash == 0 || slash + 1 >= rel.size() ||
                rel.find('/', slash + 1) != std::string::npos) {
                return drivers::Status::refused("wall refused: harness account_home must be harness/<driver>/<seat>");
            }
            const std::string drv_seg = rel.substr(0, slash);
            const std::string leaf_seg = rel.substr(slash + 1);
            if (!is_valid_single_segment(drv_seg) || !is_valid_single_segment(leaf_seg)) {
                return drivers::Status::refused("wall refused: invalid harness account_home segments");
            }
            const std::string exp_drv(drivers::harness_name(scfg.harness));
            const bool drv_eq = cf ? (ascii_lower(drv_seg) == ascii_lower(exp_drv)) : (drv_seg == exp_drv);
            if (!drv_eq) {
                return drivers::Status::refused("wall refused: harness account_home driver mismatch");
            }
            const bool match_seat =
                !scfg.ai_name.empty() && is_valid_single_segment(scfg.ai_name) &&
                (cf ? (ascii_lower(leaf_seg) == ascii_lower(scfg.ai_name)) : (leaf_seg == scfg.ai_name));
            if (!match_seat) {
                return drivers::Status::refused(
                    "wall refused: harness account_home must match this AI seat");
            }
            auto_parent_root = base_parent;
            auto_segments = {sub_name, drv_seg, leaf_seg};
            if (account) auto_segments.push_back(account_seg);
            matched_managed_home = true;
            return drivers::Status::ok();
        };
        if (auto st = check_harness_root(c_state, "harness"); !st.is_ok()) return st;
        if (auto st = check_harness_root(c_state, "harness-accounts", /*account=*/true); !st.is_ok()) return st;
        if (!c_state.empty()) {
            if (auto st = check_harness_root(c_state + "/server", "harness"); !st.is_ok()) return st;
        }
        if (!c_lh.empty()) {
            if (auto st = check_harness_root(c_lh + "/.nexus/server", "harness"); !st.is_ok()) return st;
            if (auto st = check_harness_root(c_lh + "/.nexus", "harness"); !st.is_ok()) return st;
        }
        if (!c_real_lh.empty() && c_real_lh != c_lh) {
            if (auto st = check_harness_root(c_real_lh + "/.nexus/server", "harness"); !st.is_ok()) return st;
            if (auto st = check_harness_root(c_real_lh + "/.nexus", "harness"); !st.is_ok()) return st;
        }

        if (!matched_managed_home) {
            const bool cf_state = state_case_fold_ || detect_path_case_fold(c_raw);
            if (!c_state.empty() &&
                (is_same_or_under(c_raw, c_state, cf_state) ||
                 is_same_or_under(exp_acct_unres, c_state, cf_state))) {
                return drivers::Status::refused(
                    "wall refused: account_home inside state_dir must be harness/<driver>/<seat>");
            }
            for (const std::string& lh_root : {c_lh, c_real_lh}) {
                if (lh_root.empty()) continue;
                const bool cf_lh = detect_path_case_fold(c_raw) || detect_path_case_fold(lh_root);
                if (is_same_or_under(c_raw, lh_root, cf_lh) ||
                    is_same_or_under(exp_acct_unres, lh_root, cf_lh)) {
                    return drivers::Status::refused(
                        "wall refused: account_home inside login_home must be harness/<driver>/<seat>");
                }
            }
            if (!is_allowed_external_account_home(c_raw, exp_acct_unres)) {
                return drivers::Status::refused(
                    "wall refused: external account_home is outside allowed external account roots: " +
                    scfg.account_home);
            }
        }

#if !defined(_WIN32)
        struct stat ast{};
        if (::lstat(scfg.account_home.c_str(), &ast) != 0 && errno == ENOENT && !auto_parent_root.empty()) {
            struct stat pst{};
            if (::lstat(auto_parent_root.c_str(), &pst) == 0 && S_ISDIR(pst.st_mode)) {
                std::string cur = auto_parent_root;
                for (const std::string& seg : auto_segments) {
                    std::string next;
                    if (Status cs = ensure_owned_0700_subdir(cur, seg, false, next); !cs.ok()) {
                        return drivers::Status::refused(cs.what);
                    }
                    cur = std::move(next);
                }
            }
        }
        if (Status ds = verify_real_dir_nofol(scfg.account_home, false); !ds.ok()) {
            return drivers::Status::refused(ds.what);
        }
        const std::string c_acct = canonical_clean(scfg.account_home);
        if (c_acct != exp_acct_unres) {
            return drivers::Status::refused("wall refused: account_home leaf cannot be a symlink");
        }
        if (has_nested_account_secrets(c_acct) || has_nested_account_secrets(scfg.account_home)) {
            return drivers::Status::refused(
                "wall refused: account_home contains forbidden credential or core directory");
        }
        std::string acct_tmp_canon;
        if (Status ats = ensure_owned_0700_subdir(c_acct, "tmp", true, acct_tmp_canon); !ats.ok()) {
            return drivers::Status::refused(ats.what);
        }
        std::string cache_canon;
        if (Status cs = ensure_owned_0700_subdir(c_acct, ".cache", false, cache_canon); !cs.ok()) {
            return drivers::Status::refused(cs.what);
        }
        std::string local_canon;
        if (Status ls = ensure_owned_0700_subdir(c_acct, ".local", false, local_canon); !ls.ok()) {
            return drivers::Status::refused(ls.what);
        }
        std::string local_share_canon;
        if (Status lss = ensure_owned_0700_subdir(local_canon, "share", false, local_share_canon); !lss.ok()) {
            return drivers::Status::refused(lss.what);
        }
        std::string local_state_canon;
        if (Status lts = ensure_owned_0700_subdir(local_canon, "state", false, local_state_canon); !lts.ok()) {
            return drivers::Status::refused(lts.what);
        }
        std::string room_canon;
        if (Status rs = ensure_owned_0700_subdir(c_acct, "room", false, room_canon); !rs.ok()) {
            return drivers::Status::refused(rs.what);
        }
        std::string cfg_canon;
        if (Status cfs = ensure_owned_0700_subdir(c_acct, ".config", false, cfg_canon); !cfs.ok()) {
            return drivers::Status::refused(cfs.what);
        }
        const std::string hname_str(drivers::harness_name(scfg.harness));
        if (is_valid_single_segment(hname_str)) {
            std::string hcfg_canon;
            if (Status hcs = ensure_owned_0700_subdir(cfg_canon, hname_str, false, hcfg_canon); !hcs.ok()) {
                return drivers::Status::refused(hcs.what);
            }
        }
        std::string lib_canon;
        if (Status lbs = ensure_owned_0700_subdir(c_acct, "Library", false, lib_canon); !lbs.ok()) {
            return drivers::Status::refused(lbs.what);
        }
        for (const char* lsub : {"Caches", "Application Support", "Preferences", "Logs"}) {
            std::string lsub_canon;
            if (Status lss = ensure_owned_0700_subdir(lib_canon, lsub, false, lsub_canon); !lss.ok()) {
                return drivers::Status::refused(lss.what);
            }
        }
        switch (scfg.harness) {
            case drivers::Harness::Claude: {
                std::string cl_canon;
                if (Status s = ensure_owned_0700_subdir(c_acct, ".claude", false, cl_canon); !s.ok()) {
                    return drivers::Status::refused(s.what);
                }
                break;
            }
            case drivers::Harness::Codex: {
                std::string cx_canon;
                if (Status s = ensure_owned_0700_subdir(c_acct, ".codex", false, cx_canon); !s.ok()) {
                    return drivers::Status::refused(s.what);
                }
                break;
            }
            case drivers::Harness::Antigravity: {
                std::string gm_canon;
                if (Status s = ensure_owned_0700_subdir(c_acct, ".gemini", false, gm_canon); !s.ok()) {
                    return drivers::Status::refused(s.what);
                }
                std::string gm_cfg_canon;
                if (Status s = ensure_owned_0700_subdir(cfg_canon, "gemini", false, gm_cfg_canon); !s.ok()) {
                    return drivers::Status::refused(s.what);
                }
                break;
            }
            case drivers::Harness::Grok: {
                std::string grok_dir_canon;
                if (Status gs = ensure_owned_0700_subdir(c_acct, ".grok", false, grok_dir_canon); !gs.ok()) {
                    return drivers::Status::refused(gs.what);
                }
                std::string grok_tmp_canon;
                if (Status gts = ensure_owned_0700_subdir(grok_dir_canon, "tmp", true, grok_tmp_canon); !gts.ok()) {
                    return drivers::Status::refused(gts.what);
                }
                if (drivers::Status gws = lopts.look_only ? drivers::Status::ok() : drivers::write_grok_room(c_acct, lopts.include_project_tools);
                    !gws.is_ok()) {
                    return gws;
                }
                break;
            }
            case drivers::Harness::Muse:
            case drivers::Harness::Mock:
                break;
        }
        if (matched_managed_home && !scfg.account.empty() && !scfg.ai_name.empty()) {
            LoginSeedPolicy policy_fn;
            {
                std::lock_guard<std::mutex> lk(config_mu_);
                policy_fn = login_seed_policy_;
            }
            std::vector<std::string> all_ais;
            const bool allow_seed = policy_fn && !lopts.look_only ? policy_fn(scfg.account, scfg.ai_name, all_ais) : false;
            if (allow_seed) {
                bool seed_failed = false;
                seed_harness_login_once(
                    state_dir_, pspec.login_home, scfg.harness, scfg.account, scfg.ai_name, c_acct, all_ais,
                    &seed_failed);
                if (seed_failed) {
                    OnLoginSeedFailed fail_cb;
                    {
                        std::lock_guard<std::mutex> lk(config_mu_);
                        fail_cb = on_login_seed_failed_;
                    }
                    if (fail_cb) fail_cb();
                }
            }
        }
#else
        (void)exp_acct_unres;
        (void)auto_parent_root;
        (void)auto_segments;
        const std::string c_acct = canonical_clean(scfg.account_home);
#endif
        pspec.own_account_home = c_acct;
        if (room_only) {
            // A look, and the tab's own room is made by its start (rooms.cpp): the look is at the directory it will be in.
            if (std::error_code none; lopts.look_only && !fs::exists(pspec.cwd, none)) pspec.cwd = pspec.ai_home = c_acct + "/room";
            std::string actual_room;
            const Status room_status = expected_non_symlink_dir_path(pspec.cwd, actual_room);
            if (!room_status.ok() || !is_same_or_under(actual_room, c_acct + "/room")) {
                return drivers::Status::refused("wall refused: harness working directory is outside its private room");
            }
            if (!c_ai.empty()) pspec.deny_dirs.push_back(c_ai);
            if (scfg.harness == drivers::Harness::Grok) {
                pspec.extra_write_dirs.push_back(c_acct + "/.grok");
            } else {
                pspec.extra_write_dirs.push_back(c_acct + "/tmp");
                if (scfg.harness == drivers::Harness::Antigravity) {
                    pspec.extra_write_dirs.push_back(c_acct + "/.gemini");
                } else {
                    for (const char* dir : {"/.cache", "/.local/share", "/.local/state", "/.config/muse"}) {
                        pspec.extra_write_dirs.push_back(c_acct + dir);
                    }
                }
            }
        } else {
            pspec.extra_write_dirs.push_back(c_acct);
        }
        if (driver_env != nullptr && scfg.harness == drivers::Harness::Claude && !c_acct.empty() &&
            driver_env->find("CLAUDE_CODE_TMPDIR") == driver_env->end()) {
            (*driver_env)["CLAUDE_CODE_TMPDIR"] = c_acct + "/tmp";
        }
    } else if (driver_env != nullptr && !pspec.tmp_dir.empty()) {
        (*driver_env)["TMPDIR"] = pspec.tmp_dir;
        if (scfg.harness == drivers::Harness::Claude &&
            driver_env->find("CLAUDE_CODE_TMPDIR") == driver_env->end()) {
            (*driver_env)["CLAUDE_CODE_TMPDIR"] = pspec.tmp_dir;
        }
        (*driver_env)["TMPPREFIX"] = pspec.tmp_dir + "/zsh";
        (*driver_env)["PYTHONPYCACHEPREFIX"] = pspec.tmp_dir + "/pycache";
        const std::string fallback_cache = pspec.tmp_dir + "/cache";
        if (driver_env->find("XDG_CACHE_HOME") == driver_env->end()) {
            (*driver_env)["XDG_CACHE_HOME"] = fallback_cache;
        }
        if (driver_env->find("GOCACHE") == driver_env->end()) (*driver_env)["GOCACHE"] = fallback_cache + "/go-build";
        if (driver_env->find("GOPATH") == driver_env->end()) (*driver_env)["GOPATH"] = fallback_cache + "/go";
        if (driver_env->find("GOMODCACHE") == driver_env->end()) {
            (*driver_env)["GOMODCACHE"] = fallback_cache + "/go/pkg/mod";
        }
        if (driver_env->find("GOENV") == driver_env->end()) (*driver_env)["GOENV"] = fallback_cache + "/go/env";
        if (driver_env->find("CARGO_HOME") == driver_env->end()) (*driver_env)["CARGO_HOME"] = fallback_cache + "/cargo";
        if (driver_env->find("PIP_CACHE_DIR") == driver_env->end()) {
            (*driver_env)["PIP_CACHE_DIR"] = fallback_cache + "/pip";
        }
        if (driver_env->find("npm_config_cache") == driver_env->end() &&
            driver_env->find("NPM_CONFIG_CACHE") == driver_env->end()) {
            (*driver_env)["npm_config_cache"] = fallback_cache + "/npm";
        }
    }
    std::string claude_tmp;
#if !defined(_WIN32)
    // Claude's own temporary directory, short and one an AI, over the account's: see claude_short_tmp.
    if (driver_env != nullptr && scfg.harness == drivers::Harness::Claude) {
        const auto tmp = driver_env->find("TMPDIR");
        if (tmp != driver_env->end() && !tmp->second.empty()) {
            if (const Status cs = claude_short_tmp(tmp->second, lopts.look_only, claude_tmp); !cs.ok()) return drivers::Status::refused(cs.what);
            (*driver_env)["CLAUDE_CODE_TMPDIR"] = claude_tmp;
            pspec.extra_write_dirs.push_back(claude_tmp);
        }
    }
#endif
    if (lopts.look_only) {
        // The ones a start makes are not there yet, and the wall names only what is.
        auto& dirs = pspec.extra_write_dirs;
        dirs.erase(std::remove_if(dirs.begin(), dirs.end(), [](const std::string& d) { std::error_code none; return !fs::exists(d, none); }), dirs.end());
    }
    {
        std::vector<std::string> kept_out = scfg.keep_out;
        kept_out.insert(kept_out.end(), lopts.wall.keep_out.begin(), lopts.wall.keep_out.end());
        if (const Status ks = place_keep_out(kept_out, pspec, scfg, claude_tmp); !ks.ok()) return drivers::Status::refused(ks.what);
    }
    collect_core_homes(pspec.core_root, pspec.login_home, canonical_clean(state_dir_),
                       !scfg.account_home.empty() ? canonical_clean(scfg.account_home) : std::string{},
                       pspec.caller_env, pspec.deny_dirs);
    // The vault's wrapping key: denied to a driver as to a job (build_job_policy), wherever the person put it.
    for (const std::string& wd : vault_wrap_dirs_) {
        pspec.deny_dirs.push_back(wd);
        pspec.protected_dirs.push_back(wd);
    }
    // The session's wall spec (lopts.wall, filled by start_driver from SessionConfig) says what the driver may
    // reach: outbound TCP on its net_tcp ports to any host (WallOptions' default is {"443"}, its provider's HTTPS;
    // v1's --net-tcp), its MCP bridge's dial fd, and the directories it may read but never write (macOS only).
    pspec.net_deny = true;
    for (const std::string& tok : lopts.wall.net_tcp) {
        std::uint16_t port = 0;
        if (!parse_tcp_port(tok, port)) {
            return drivers::Status::refused("wall refused: driver net_tcp entry is not a TCP port (1-65535): " + tok);
        }
        pspec.net_egress_tcp.push_back(port);
    }
    // Its git's way to the server (git_gateway.h), and what git's settings name. On Linux the wall knows ports, not
    // machines, so the port is open to any; no other AI's git is reached through it. (443 is open to any already.)
    pspec.extra_read_dirs.insert(pspec.extra_read_dirs.end(), lopts.wall.git.read_dirs.begin(), lopts.wall.git.read_dirs.end());
    if (lopts.wall.git.port != 0) pspec.net_allow.push_back("127.0.0.1:" + std::to_string(lopts.wall.git.port));
    // agy's own language server listens on a port the system gives it, on the loopback, and agy connects to it (v1
    // antigravity_account.py:180-181, 315-321). It alone: no other harness's driver may listen.
    if (scfg.harness == drivers::Harness::Antigravity) {
        pspec.net_listen_tcp = {0};
        pspec.listen_without_egress = true;
    }
    if (!lopts.mcp_config_dir.empty()) {
        pspec.mcp_config_dir = lopts.mcp_config_dir;
    }
    if (!lopts.wall.mcp_socket.empty()) {
        pspec.allow_unix_sockets.push_back(lopts.wall.mcp_socket);
    }
    if (!lopts.wall.child_mcp_socket.empty() && lopts.wall.child_mcp_socket != lopts.wall.mcp_socket) {
        pspec.allow_unix_sockets.push_back(lopts.wall.child_mcp_socket);
    }
    auto add_checked_dial_fd = [&](std::optional<int> opt_fd) -> drivers::Status {
        if (!opt_fd.has_value()) return drivers::Status::ok();
        const int dfd = *opt_fd;
        if (dfd < 3) return drivers::Status::refused("wall refused: dial fd must be >= 3");
        if (std::find(preserve_fds.begin(), preserve_fds.end(), dfd) == preserve_fds.end()) {
            return drivers::Status::refused("wall refused: the MCP bridge dial fd is not among the driver's kept fds");
        }
        if (std::find(pspec.dial_fds.begin(), pspec.dial_fds.end(), dfd) == pspec.dial_fds.end()) {
            pspec.dial_fds.push_back(dfd);
        }
        return drivers::Status::ok();
    };
    if (drivers::Status ds = add_checked_dial_fd(lopts.wall.dial_fd); !ds.is_ok()) return ds;
    if (drivers::Status ds = add_checked_dial_fd(lopts.wall.child_dial_fd); !ds.is_ok()) return ds;
#if defined(__linux__)
    if (!pspec.dial_fds.empty() || lopts.wall.git.port != 0) {
        const std::string helper = resolve_wall_exec_bin(nullptr);
        if (!helper.empty()) {
            pspec.helper_exec_files.push_back(helper);
        }
    }
#endif
#if defined(__linux__)
    // The Linux wall cannot hold a read-only hole inside a write grant without putting directory entries the AI
    // named into the plan (PR #1270, third read), so a driver whose session sets deny_write does not start.
    if (!lopts.wall.deny_write.empty() || !scfg.deny_write.empty()) {
        return drivers::Status::refused(
            "wall refused: deny_write is not enforced by the Linux wall yet; the driver is not started without it");
    }
#endif
    if (driver_env != nullptr) {
        const auto pit = driver_env->find("PATH");
        if (pit != driver_env->end() && !pit->second.empty()) {
            pspec.caller_env.push_back("PATH=" + pit->second);
        }
    }
    add_binary_grant(pspec, scfg.account, argv, driver_env);
    pspec.deny_write = !lopts.wall.deny_write.empty() ? lopts.wall.deny_write : scfg.deny_write;
#if defined(__APPLE__)
    if (lopts.wall.limited) protect_existing_git_root(pspec);
#endif
    pspec.preflight_command = false;
    pspec.argv = argv;

    // build_driver_policy validated the spec before the seat's MCP endpoint and its harness's own directory were added to
    // it: the whole spec is validated again, so each is held to its place (validate_policy_paths).
    if (const Status vs = validate_policy_paths(pspec, scfg.account_home, scfg.account); !vs.ok()) {
        return drivers::Status::refused(vs.what);
    }
    const Status st = wrap_with_plan(pspec, argv, nullptr, &preserve_fds, nullptr, scfg.account);
    if (!st.ok()) return drivers::Status::refused(st.what);
    return drivers::Status::ok();
}

}  // namespace nexus::app::engine
