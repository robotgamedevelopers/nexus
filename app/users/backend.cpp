// Privileged OS helpers and seams for Engine Layer A4: safe O_NOFOLLOW 0700 home preparation,
// ensure_user execution, irreversible setgroups -> setgid -> setuid privilege drop, and
// launch_as handoff into Engine Layer A5 Wall.
#include "internal.h"

#include <algorithm>
#include <cerrno>
#include <cstring>

#if !defined(_WIN32)
#include <dirent.h>
#include <fcntl.h>
#include <grp.h>
#include <pwd.h>
#include <sys/stat.h>
#if defined(__APPLE__)
#include <membership.h>
#include <sys/acl.h>
#endif
#include <sys/types.h>
#include <unistd.h>
#endif

namespace nexus::app::users {
namespace {

#if !defined(_WIN32)
// Audit r1 (identity): an AI home or tmp is prepared as root, by path. Every ancestor of that path must be one no
// AI can change: a directory owned by root or the owner, writable by no one else unless sticky, or a symlink owned by
// root whose target is such a directory (macOS /tmp, /var). Without it an AI that can write an ancestor swaps in a
// symlink, and the descriptor-anchored steps below start from a directory of its choosing, such as the owner's
// ~/.ssh, then chown it, and everything in it, to an AI.
bool trusted_dir_stat(const struct stat& st, std::uint32_t owner_uid) {
    if (!S_ISDIR(st.st_mode)) return false;
    const auto uid = static_cast<std::uint32_t>(st.st_uid);
    if (uid != 0 && uid != owner_uid) return false;
    return (st.st_mode & 022) == 0 || (st.st_mode & S_ISVTX) != 0;
}

Status check_trusted_ancestors(const std::string& path, std::uint32_t owner_uid) {
    const std::string clean = detail::trim_slashes(path);
    if (clean.empty() || clean[0] != '/') return {false, "invalid_path", "path must be absolute: " + path};
    std::vector<std::string> ancestors{"/"};
    for (std::size_t i = 1; i < clean.size(); ++i) {
        if (clean[i] == '/') ancestors.push_back(clean.substr(0, i));
    }
    // The last component is the directory itself, checked by the caller without following it.
    for (const std::string& anc : ancestors) {
        struct stat lst {};
        if (::lstat(anc.c_str(), &lst) != 0) {
            return {false, "missing_ancestor", "ancestor " + anc + " of " + path + ": " + std::strerror(errno)};
        }
        if (S_ISLNK(lst.st_mode)) {
            struct stat tst {};
            if (lst.st_uid != 0 || ::stat(anc.c_str(), &tst) != 0 || !trusted_dir_stat(tst, owner_uid)) {
                return {false, "untrusted_ancestor",
                        "ancestor " + anc + " of " + path + " is a symlink not owned by root, or to an unsafe directory"};
            }
        } else if (!trusted_dir_stat(lst, owner_uid)) {
            return {false, "untrusted_ancestor",
                    "ancestor " + anc + " of " + path +
                        " must be a directory owned by root or the owner and writable by no one else (or sticky)"};
        }
    }
    return {true, {}, {}};
}
#endif

class PosixFsOps final : public FsOps {
public:
    FsStat lstat_path(const std::string& path) const override {
        FsStat out;
#if !defined(_WIN32)
        struct stat st {};
        if (::lstat(path.c_str(), &st) != 0) return out;
        out.exists = true;
        out.is_symlink = S_ISLNK(st.st_mode);
        out.is_dir = S_ISDIR(st.st_mode);
        out.is_regular = S_ISREG(st.st_mode);
        out.uid = static_cast<std::uint32_t>(st.st_uid);
        out.gid = static_cast<std::uint32_t>(st.st_gid);
        out.mode = static_cast<std::uint32_t>(st.st_mode & 07777);
#else
        (void)path;
#endif
        return out;
    }

    Status ensure_dir_0700(const std::string& path, std::uint32_t uid, std::uint32_t gid,
                           bool allow_chown_from_owner, std::uint32_t owner_uid) override {
#if !defined(_WIN32)
        if (path.empty() || path[0] != '/') {
            return {false, "invalid_path", "path must be absolute: " + path};
        }
        if (Status as = check_trusted_ancestors(path, owner_uid); !as.ok) return as;
        struct stat lst {};
        if (::lstat(path.c_str(), &lst) == 0) {
            if (S_ISLNK(lst.st_mode)) {
                return {false, "symlink_refused", "refusing symlinked directory (O_NOFOLLOW): " + path};
            }
            if (!S_ISDIR(lst.st_mode)) {
                return {false, "not_directory", "path exists and is not a directory: " + path};
            }
        } else if (errno == ENOENT) {
            if (::mkdir(path.c_str(), 0700) != 0 && errno != EEXIST) {
                return {false, "mkdir_failed", "mkdir " + path + ": " + std::strerror(errno)};
            }
        } else {
            return {false, "lstat_failed", "lstat " + path + ": " + std::strerror(errno)};
        }

        const int fd = ::open(path.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        if (fd < 0) {
            return {false, "open_nofollow_failed",
                    "open O_NOFOLLOW|O_DIRECTORY " + path + ": " + std::strerror(errno)};
        }
        struct stat st {};
        if (::fstat(fd, &st) != 0 || !S_ISDIR(st.st_mode)) {
            const int err = errno;
            ::close(fd);
            return {false, "fstat_failed", "fstat " + path + ": " + std::strerror(err)};
        }
        const bool owner_ok = (static_cast<std::uint32_t>(st.st_uid) == uid) ||
                              (allow_chown_from_owner && static_cast<std::uint32_t>(st.st_uid) == owner_uid);
        if (!owner_ok) {
            ::close(fd);
            return {false, "foreign_owner",
                    "directory " + path + " owned by unexpected UID " + std::to_string(st.st_uid)};
        }
        if (static_cast<std::uint32_t>(st.st_uid) != uid || static_cast<std::uint32_t>(st.st_gid) != gid) {
            if (::fchown(fd, static_cast<uid_t>(uid), static_cast<gid_t>(gid)) != 0) {
                const int err = errno;
                ::close(fd);
                return {false, "fchown_failed", "fchown " + path + ": " + std::strerror(err)};
            }
        }
        if (::fchmod(fd, 0700) != 0) {
            const int err = errno;
            ::close(fd);
            return {false, "fchmod_failed", "fchmod 0700 " + path + ": " + std::strerror(err)};
        }
        struct stat after {};
        if (::fstat(fd, &after) != 0 || (after.st_mode & 077) != 0 ||
            static_cast<std::uint32_t>(after.st_uid) != uid) {
            ::close(fd);
            return {false, "verify_0700_failed", "directory did not converge to private 0700: " + path};
        }
        ::close(fd);
        return {true, {}, {}};
#else
        (void)path; (void)uid; (void)gid; (void)allow_chown_from_owner; (void)owner_uid;
        return {false, "unsupported", "POSIX required"};
#endif
    }

    Status secure_tree_0700(const std::string& path, std::uint32_t uid, std::uint32_t gid,
                            bool allow_chown_from_owner, std::uint32_t owner_uid) override {
#if !defined(_WIN32)
        Status top = ensure_dir_0700(path, uid, gid, allow_chown_from_owner, owner_uid);
        if (!top.ok) return top;

        auto walk_fd = [&](auto& self, int dirfd, const std::string& rel_ctx, int depth) -> Status {
            if (depth > 64) {
                return {false, "tree_too_deep", "directory tree exceeds maximum depth 64: " + rel_ctx};
            }
            const int dup_fd = ::dup(dirfd);
            if (dup_fd < 0) {
                return {false, "dup_failed", "dup dirfd failed at " + rel_ctx + ": " + std::strerror(errno)};
            }
            DIR* dp = ::fdopendir(dup_fd);
            if (dp == nullptr) {
                const int err = errno;
                ::close(dup_fd);
                return {false, "fdopendir_failed", "fdopendir failed at " + rel_ctx + ": " + std::strerror(err)};
            }
            std::vector<std::string> names;
            while (struct dirent* de = ::readdir(dp)) {
                if (std::strcmp(de->d_name, ".") == 0 || std::strcmp(de->d_name, "..") == 0) continue;
                names.emplace_back(de->d_name);
            }
            ::closedir(dp);

            for (const std::string& name : names) {
                const std::string child_ctx = rel_ctx + "/" + name;
                struct stat lst {};
                if (::fstatat(dirfd, name.c_str(), &lst, AT_SYMLINK_NOFOLLOW) != 0) {
                    return {false, "fstatat_failed", "fstatat " + child_ctx + ": " + std::strerror(errno)};
                }
                if (S_ISLNK(lst.st_mode)) {
                    return {false, "symlink_refused",
                            "refusing symlink inside AI directory tree (AT_SYMLINK_NOFOLLOW): " + child_ctx};
                }
                const bool owner_ok = (static_cast<std::uint32_t>(lst.st_uid) == uid) ||
                                      (allow_chown_from_owner && static_cast<std::uint32_t>(lst.st_uid) == owner_uid);
                if (!owner_ok) {
                    return {false, "foreign_owner",
                            "entry " + child_ctx + " owned by unexpected UID " + std::to_string(lst.st_uid)};
                }
                if (S_ISDIR(lst.st_mode)) {
                    const int subfd = ::openat(dirfd, name.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
                    if (subfd < 0) {
                        return {false, "openat_nofollow_failed",
                                "openat O_NOFOLLOW|O_DIRECTORY " + child_ctx + ": " + std::strerror(errno)};
                    }
                    struct stat dst {};
                    if (::fstat(subfd, &dst) != 0 || !S_ISDIR(dst.st_mode) ||
                        dst.st_dev != lst.st_dev || dst.st_ino != lst.st_ino) {
                        ::close(subfd);
                        return {false, "race_detected", "directory inode changed during walk: " + child_ctx};
                    }
                    if (static_cast<std::uint32_t>(dst.st_uid) != uid || static_cast<std::uint32_t>(dst.st_gid) != gid) {
                        if (::fchown(subfd, static_cast<uid_t>(uid), static_cast<gid_t>(gid)) != 0) {
                            const int err = errno;
                            ::close(subfd);
                            return {false, "fchown_failed", "fchown " + child_ctx + ": " + std::strerror(err)};
                        }
                    }
                    if (::fchmod(subfd, 0700) != 0) {
                        const int err = errno;
                        ::close(subfd);
                        return {false, "fchmod_failed", "fchmod 0700 " + child_ctx + ": " + std::strerror(err)};
                    }
                    Status ws = self(self, subfd, child_ctx, depth + 1);
                    ::close(subfd);
                    if (!ws.ok) return ws;
                } else if (S_ISREG(lst.st_mode)) {
                    if (lst.st_nlink != 1) {
                        return {false, "hardlink_refused", "refusing multi-linked regular file: " + child_ctx};
                    }
                    const int ffd = ::openat(dirfd, name.c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
                    if (ffd < 0) {
                        return {false, "openat_file_failed",
                                "openat O_NOFOLLOW " + child_ctx + ": " + std::strerror(errno)};
                    }
                    struct stat fst {};
                    if (::fstat(ffd, &fst) != 0 || !S_ISREG(fst.st_mode) ||
                        fst.st_dev != lst.st_dev || fst.st_ino != lst.st_ino || fst.st_nlink != 1) {
                        ::close(ffd);
                        return {false, "race_detected", "file inode changed during walk: " + child_ctx};
                    }
                    if (static_cast<std::uint32_t>(fst.st_uid) != uid || static_cast<std::uint32_t>(fst.st_gid) != gid) {
                        if (::fchown(ffd, static_cast<uid_t>(uid), static_cast<gid_t>(gid)) != 0) {
                            const int err = errno;
                            ::close(ffd);
                            return {false, "fchown_failed", "fchown " + child_ctx + ": " + std::strerror(err)};
                        }
                    }
                    const mode_t clean_mode = static_cast<mode_t>(fst.st_mode & 0700);
                    if ((fst.st_mode & 0777) != clean_mode) {
                        if (::fchmod(ffd, clean_mode) != 0) {
                            const int err = errno;
                            ::close(ffd);
                            return {false, "fchmod_failed", "fchmod go-rwx " + child_ctx + ": " + std::strerror(err)};
                        }
                    }
                    ::close(ffd);
                } else {
                    return {false, "special_file_refused", "refusing special file inside AI home: " + child_ctx};
                }
            }
            return {true, {}, {}};
        };

        const int root_fd = ::open(path.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        if (root_fd < 0) {
            return {false, "open_nofollow_failed",
                    "open O_NOFOLLOW|O_DIRECTORY " + path + ": " + std::strerror(errno)};
        }
        Status ws = walk_fd(walk_fd, root_fd, path, 0);
        ::close(root_fd);
        return ws;
#else
        (void)path; (void)uid; (void)gid; (void)allow_chown_from_owner; (void)owner_uid;
        return {false, "unsupported", "POSIX required"};
#endif
    }

    bool path_reachable_by(const std::string& dir, const std::string& user,
                           const std::vector<std::string>& groups) const override {
#if !defined(_WIN32)
        const std::string clean = detail::trim_slashes(dir);
        if (clean.empty() || clean[0] != '/') return false;

        bool have_uid = false;
        uid_t target_uid = 0;
        std::vector<gid_t> target_gids;

        if (!user.empty()) {
            char pwbuf[4096];
            struct passwd pw {};
            struct passwd* pwp = nullptr;
            if (::getpwnam_r(user.c_str(), &pw, pwbuf, sizeof(pwbuf), &pwp) == 0 && pwp != nullptr) {
                have_uid = true;
                target_uid = pw.pw_uid;
                target_gids.push_back(pw.pw_gid);
            }
        }
        for (const std::string& gname : groups) {
            if (gname.empty()) continue;
            char grbuf[4096];
            struct group gr {};
            struct group* grp = nullptr;
            if (::getgrnam_r(gname.c_str(), &gr, grbuf, sizeof(grbuf), &grp) == 0 && grp != nullptr) {
                if (std::find(target_gids.begin(), target_gids.end(), gr.gr_gid) == target_gids.end()) {
                    target_gids.push_back(gr.gr_gid);
                }
            }
        }

        auto check_dir_search = [&](const std::string& anc) -> bool {
            struct stat st {};
            if (::stat(anc.c_str(), &st) != 0 || !S_ISDIR(st.st_mode)) return false;
            if (have_uid && target_uid == 0) return true;

#if defined(__APPLE__)
            // Check Darwin extended ACL entries when present before falling back to mode bits.
            if (have_uid) {
                uuid_t user_uuid{};
                if (mbr_uid_to_uuid(target_uid, user_uuid) == 0) {
                    acl_t acl = ::acl_get_file(anc.c_str(), ACL_TYPE_EXTENDED);
                    if (acl != nullptr) {
                        acl_entry_t entry = nullptr;
                        int entry_id = ACL_FIRST_ENTRY;
                        int acl_verdict = 0; // 0 = undecided, 1 = allow, -1 = deny
                        while (::acl_get_entry(acl, entry_id, &entry) == 0) {
                            entry_id = ACL_NEXT_ENTRY;
                            acl_tag_t tag{};
                            if (::acl_get_tag_type(entry, &tag) != 0) continue;
                            uuid_t* qual = static_cast<uuid_t*>(::acl_get_qualifier(entry));
                            if (qual == nullptr) continue;
                            int match = 0;
                            if (tag == ACL_EXTENDED_ALLOW || tag == ACL_EXTENDED_DENY) {
                                int is_Member = 0;
                                if (::uuid_compare(*qual, user_uuid) == 0 ||
                                    (mbr_check_membership(user_uuid, *qual, &is_Member) == 0 && is_Member != 0)) {
                                    match = 1;
                                }
                            }
                            ::acl_free(qual);
                            if (!match) continue;
                            acl_permset_t perms{};
                            if (::acl_get_permset(entry, &perms) == 0 &&
                                ::acl_get_perm_np(perms, ACL_EXECUTE) == 1) {
                                acl_verdict = (tag == ACL_EXTENDED_ALLOW) ? 1 : -1;
                                break;
                            }
                        }
                        ::acl_free(acl);
                        if (acl_verdict == 1) return true;
                        if (acl_verdict == -1) return false;
                    }
                }
            }
#endif
            // Standard POSIX owner -> group -> other precedence!
            if (have_uid && st.st_uid == target_uid) {
                return (st.st_mode & S_IXUSR) != 0;
            }
            if (std::find(target_gids.begin(), target_gids.end(), st.st_gid) != target_gids.end()) {
                return (st.st_mode & S_IXGRP) != 0;
            }
            return (st.st_mode & S_IXOTH) != 0;
        };

        if (!check_dir_search("/")) return false;
        std::size_t pos = 1;
        while (pos < clean.size()) {
            const std::size_t slash = clean.find('/', pos);
            const std::string anc = (slash == std::string::npos) ? clean : clean.substr(0, slash);
            if (!check_dir_search(anc)) return false;
            pos = (slash == std::string::npos) ? clean.size() : slash + 1;
        }
        return true;
#else
        (void)dir; (void)user; (void)groups;
        return false;
#endif
    }
};

class PosixPrivilegeOps final : public PrivilegeOps {
public:
    std::uint32_t current_uid() const override {
#if !defined(_WIN32)
        return static_cast<std::uint32_t>(::getuid());
#else
        return 0;
#endif
    }
    std::uint32_t current_euid() const override {
#if !defined(_WIN32)
        return static_cast<std::uint32_t>(::geteuid());
#else
        return 0;
#endif
    }
    std::uint32_t current_gid() const override {
#if !defined(_WIN32)
        return static_cast<std::uint32_t>(::getgid());
#else
        return 0;
#endif
    }
    std::uint32_t current_egid() const override {
#if !defined(_WIN32)
        return static_cast<std::uint32_t>(::getegid());
#else
        return 0;
#endif
    }

    Status drop_setgroups(const std::vector<std::uint32_t>& gids) override {
#if !defined(_WIN32)
        std::vector<gid_t> raw;
        raw.reserve(gids.size());
        for (std::uint32_t g : gids) raw.push_back(static_cast<gid_t>(g));
#if defined(__APPLE__)
        const int rc = ::setgroups(static_cast<int>(raw.size()), raw.empty() ? nullptr : raw.data());
#else
        const int rc = ::setgroups(raw.size(), raw.empty() ? nullptr : raw.data());
#endif
        if (rc != 0) {
            return {false, "setgroups_failed", std::string("setgroups: ") + std::strerror(errno)};
        }
        return {true, {}, {}};
#else
        (void)gids;
        return {false, "unsupported", "POSIX required"};
#endif
    }

    Status drop_setgid(std::uint32_t gid) override {
#if !defined(_WIN32)
#if defined(__linux__)
        if (::setresgid(static_cast<gid_t>(gid), static_cast<gid_t>(gid), static_cast<gid_t>(gid)) != 0) {
            return {false, "setresgid_failed", std::string("setresgid: ") + std::strerror(errno)};
        }
#else
        if (::setgid(static_cast<gid_t>(gid)) != 0) {
            return {false, "setgid_failed", std::string("setgid: ") + std::strerror(errno)};
        }
#endif
        return {true, {}, {}};
#else
        (void)gid;
        return {false, "unsupported", "POSIX required"};
#endif
    }

    Status drop_setuid(std::uint32_t uid) override {
#if !defined(_WIN32)
#if defined(__linux__)
        if (::setresuid(static_cast<uid_t>(uid), static_cast<uid_t>(uid), static_cast<uid_t>(uid)) != 0) {
            return {false, "setresuid_failed", std::string("setresuid: ") + std::strerror(errno)};
        }
#else
        if (::setuid(static_cast<uid_t>(uid)) != 0) {
            return {false, "setuid_failed", std::string("setuid: ") + std::strerror(errno)};
        }
#endif
        return {true, {}, {}};
#else
        (void)uid;
        return {false, "unsupported", "POSIX required"};
#endif
    }

    Status verify_setuid0_fails(std::uint32_t expected_uid) override {
#if !defined(_WIN32)
        if (::getuid() != static_cast<uid_t>(expected_uid) || ::geteuid() != static_cast<uid_t>(expected_uid) ||
            ::geteuid() == 0) {
            return {false, "uid_mismatch", "UID/EUID after setuid did not settle at target non-root UID"};
        }
        if (::setuid(0) == 0) {
            return {false, "regain_root_possible", "setuid(0) succeeded after privilege drop; refusing to continue"};
        }
        return {true, {}, {}};
#else
        (void)expected_uid;
        return {false, "unsupported", "POSIX required"};
#endif
    }
};

class WallLaunchExecutor final : public LaunchExecutor {
public:
    LaunchExecution enter_wall(const wall::WallPolicySpec& spec, const wall::WallPlan& plan,
                               std::uint32_t uid, std::uint32_t gid,
                               const std::vector<std::uint32_t>& sup_gids,
                               const std::vector<std::string>& audit_events) override {
        LaunchExecution out;
        out.uid = uid;
        out.gid = gid;
        out.sup_gids = sup_gids;
        out.wall_plan = plan;
        out.argv = plan.argv;
        out.env = plan.env;
        out.audit_events = audit_events;
        wall::RunResult r = wall::run_walled(spec);
        out.ok = r.launched && r.exit_code == 0;
        out.dropped = !plan.unwalled;
        out.wall_entered = r.launched;
        out.detail = r.stderr_text;
        return out;
    }
};

}  // namespace

EnsureUserResult ensure_user(const EnsureUserSpec& spec, OsAccountBackend& os, FsOps& fs, UserObserver* observer) {
    EnsureUserResult res;
    res.plan = plan_ensure_user(spec, os, fs);
    if (observer != nullptr) observer->on_step(UserStep::ensure_user, spec.slug);
    if (!res.plan.ok()) {
        res.detail = res.plan.refusals.front().detail;
        return res;
    }

    if (!res.plan.os_commands.empty()) {
        const Status st = os.run_privileged(res.plan.os_commands, spec.os == wall::TargetOS::macos);
        if (!st.ok) {
            res.plan.refusals.push_back({st.code, st.message});
            res.detail = st.message;
            return res;
        }
    }

    // Create directories safely without following symlinks (owner UID first before ACL, or chown safely).
    for (const std::string& dir : {spec.home_dir, spec.tmp_dir}) {
        const FsStat existing = fs.lstat_path(dir);
        // Audit r1 (identity): the directory is looked at again here, after the plan, so whatever owns it now must
        // still be the owner or this AI. Taking its present owner as the expected one would accept a directory
        // another AI made in the gap (a shared /tmp) and hand it to this AI with whatever it holds.
        if (existing.exists && existing.uid != spec.owner_uid && existing.uid != res.plan.uid) {
            const std::string why = dir + " is owned by UID " + std::to_string(existing.uid) +
                                    ", neither the owner nor this AI";
            res.plan.refusals.push_back({"foreign_owner", why});
            res.detail = why;
            return res;
        }
        const std::uint32_t initial_uid = existing.exists ? existing.uid : spec.owner_uid;
        const std::uint32_t initial_gid = existing.exists ? existing.gid : spec.owner_uid;
        const Status mk = fs.ensure_dir_0700(dir, initial_uid == 0 ? spec.owner_uid : initial_uid,
                                             initial_gid == 0 ? spec.owner_uid : initial_gid, true, spec.owner_uid);
        if (!mk.ok) {
            res.plan.refusals.push_back({mk.code, mk.message});
            res.detail = mk.message;
            return res;
        }
    }

    if (!res.plan.acl_commands.empty()) {
        const Status acl_st = os.run_privileged(res.plan.acl_commands, spec.os == wall::TargetOS::macos);
        if (!acl_st.ok) {
            res.plan.refusals.push_back({acl_st.code, acl_st.message});
            res.detail = acl_st.message;
            return res;
        }
    }

    // Enforce target uid:gid and strict 0700 across the entire tree via descriptor-anchored openat(O_NOFOLLOW).
    for (const std::string& dir : {spec.home_dir, spec.tmp_dir}) {
        const Status sec = fs.secure_tree_0700(dir, res.plan.uid, res.plan.gid, true, spec.owner_uid);
        if (!sec.ok) {
            res.plan.refusals.push_back({sec.code, sec.message});
            res.detail = sec.message;
            return res;
        }
    }

    res.ok = true;
    res.audit_event = "ensured_user:" + res.plan.slug + ":uid=" + std::to_string(res.plan.uid);
    return res;
}

Status drop_privileges_forever(std::uint32_t target_uid, std::uint32_t target_gid,
                               const std::vector<std::uint32_t>& sup_gids, PrivilegeOps& priv,
                               std::vector<std::string>* audit, UserObserver* observer) {
    if (target_uid == 0 || target_uid < kMinUnprivUid) {
        return {false, "unsafe_target_uid", "refusing to drop to root or privileged UID"};
    }
    if (target_gid == 0 || target_gid < kMinUnprivUid) {
        return {false, "unsafe_target_gid", "refusing to drop to root or privileged GID"};
    }
    if (sup_gids.empty()) {
        return {false, "empty_sup_gids", "supplementary group list must be explicit non-privileged"};
    }
    for (std::uint32_t g : sup_gids) {
        if (g == 0) return {false, "priv_sup_gid", "supplementary groups cannot contain root/wheel GID 0"};
    }

    // Strict POSIX irreversible sequence: setgroups -> setgid -> setuid -> verify setuid(0) fails.
    if (observer != nullptr) observer->on_step(UserStep::drop_sup, std::to_string(target_uid));
    if (Status s = priv.drop_setgroups(sup_gids); !s.ok) return s;

    if (observer != nullptr) observer->on_step(UserStep::drop_gid, std::to_string(target_uid));
    if (Status s = priv.drop_setgid(target_gid); !s.ok) return s;
    if (priv.current_gid() != target_gid || priv.current_egid() != target_gid) {
        return {false, "gid_not_dropped", "real/effective GID did not match target GID"};
    }

    if (observer != nullptr) observer->on_step(UserStep::drop_uid, std::to_string(target_uid));
    if (Status s = priv.drop_setuid(target_uid); !s.ok) return s;
    if (priv.current_uid() != target_uid || priv.current_euid() != target_uid) {
        return {false, "uid_not_dropped", "real/effective UID did not match target UID"};
    }

    if (observer != nullptr) observer->on_step(UserStep::verify_drop, std::to_string(target_uid));
    if (Status s = priv.verify_setuid0_fails(target_uid); !s.ok) return s;

    if (audit != nullptr) {
        audit->push_back("dropped_privileges_forever:uid=" + std::to_string(target_uid) +
                         ":gid=" + std::to_string(target_gid));
    }
    return {true, {}, {}};
}

LaunchExecution launch_as(const LaunchAsSpec& spec, const wall::HostCapabilities& host, const OsAccountBackend& os,
                          const FsOps& fs, PrivilegeOps& priv, LaunchExecutor& exec,
                          const wall::SecretDetector& detector, UserObserver* observer) {
    LaunchExecution out;
    LaunchAsPlan plan = plan_launch_as(spec, host, os, fs, detector);
    if (observer != nullptr) observer->on_step(UserStep::begin_launch, spec.slug);
    out.wall_plan = plan.wall_plan;
    out.argv = plan.wall_plan.argv;
    out.env = plan.wall_plan.env;
    out.audit_events = plan.audit_events;

    if (!plan.ok()) {
        out.refusals = plan.refusals;
        out.detail = plan.refusals.front().detail;
        return out;
    }

    if (!plan.runs_as_owner) {
        const Status ds = drop_privileges_forever(plan.target_uid, plan.target_gid, plan.target_sup_gids, priv,
                                                  &plan.audit_events, observer);
        if (!ds.ok) {
            out.refusals.push_back({ds.code, ds.message});
            out.audit_events = plan.audit_events;
            out.detail = ds.message;
            return out;
        }
        out.dropped = true;
    }

    LaunchExecution entered =
        exec.enter_wall(plan.wall_spec, plan.wall_plan, plan.target_uid, plan.target_gid, plan.target_sup_gids,
                        plan.audit_events);
    entered.dropped = entered.dropped || out.dropped;
    if (observer != nullptr) observer->on_step(UserStep::finish, spec.slug);
    return entered;
}

std::unique_ptr<FsOps> make_posix_fs_ops() { return std::make_unique<PosixFsOps>(); }
std::unique_ptr<PrivilegeOps> make_posix_privilege_ops() { return std::make_unique<PosixPrivilegeOps>(); }
std::unique_ptr<LaunchExecutor> make_wall_launch_executor() { return std::make_unique<WallLaunchExecutor>(); }

}  // namespace nexus::app::users
