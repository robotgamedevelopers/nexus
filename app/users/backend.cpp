// Privileged OS helpers and seams for Engine Layer A4: safe O_NOFOLLOW 0700 home preparation,
// ensure_user execution, irreversible setgroups -> setgid -> setuid privilege drop, and
// launch_as handoff into Engine Layer A5 Wall.
#include "internal.h"

#include <algorithm>
#include <cerrno>
#include <cstring>

#if !defined(_WIN32)
#include <fcntl.h>
#include <grp.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>
#endif

namespace nexus::app::users {
namespace {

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

    bool path_reachable_by(const std::string& dir, const std::string& /*user*/,
                           const std::vector<std::string>& /*groups*/) const override {
#if !defined(_WIN32)
        const std::string clean = detail::trim_slashes(dir);
        if (clean.empty() || clean[0] != '/') return false;
        std::size_t pos = 1;
        while (pos < clean.size()) {
            const std::size_t slash = clean.find('/', pos);
            const std::string anc = (slash == std::string::npos) ? clean : clean.substr(0, slash);
            struct stat st {};
            if (::stat(anc.c_str(), &st) != 0 || !S_ISDIR(st.st_mode)) return false;
            pos = (slash == std::string::npos) ? clean.size() : slash + 1;
        }
        return true;
#else
        (void)dir;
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

    // Enforce target uid:gid and strict 0700 without following symlinks after ACL/chown.
    for (const std::string& dir : {spec.home_dir, spec.tmp_dir}) {
        const Status sec = fs.ensure_dir_0700(dir, res.plan.uid, res.plan.gid, true, spec.owner_uid);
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
