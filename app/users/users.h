// nexus engine, layer A4: per-AI Unix users & shared-machine user isolation
// (docs/design/nexus-2-layers.md "A4", docs/roadmap.sexp, docs/ai-users.md).
//
// Invariants formally modeled in app/users/models/AppUsers.tla and bound via users_walk.cpp:
//   - First configured AI = admin seat (runs as owner login with explicit audit; never hidden AI uid).
//   - Every non-admin AI gets a dedicated passwordless non-login Unix user (macOS hidden UIDs 451..499,
//     Linux system UID >= 451, private GID == UID, shared group nexus-ai = 450, zero privileged groups).
//   - Strict POSIX slug validation ^[a-z][a-z0-9_-]{0,30}$ blocking reserved, owner, numeric, and flag names.
//   - Shared-machine multi-owner separation (e.g. glenn vs patrick partitions) + strict 0700 O_NOFOLLOW homes.
//   - Single narrow privileged helper verb (`user-add` / `ai-launch`) performing setgroups -> setgid -> setuid
//     and permanent root-regain check before entering Engine A5 Wall.
#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "wall.h"

namespace nexus::app::users {

inline constexpr const char* kSharedGroup = "nexus-ai";
inline constexpr std::uint32_t kSharedGroupGid = 450;
inline constexpr std::uint32_t kMinUnprivUid = 400;
inline constexpr std::uint32_t kHiddenUidMin = 451;
inline constexpr std::uint32_t kHiddenUidMax = 499;
inline constexpr const char* kEnsureVerb = "user-add";
inline constexpr const char* kLaunchVerb = "ai-launch";
inline constexpr const char* kRunAsVerb = "run-as";
inline constexpr int kHoldFd = 3;
inline constexpr int kChannelFd = 4;

struct Refusal {
    std::string code;
    std::string detail;
};

struct [[nodiscard]] Status {
    bool ok = true;
    std::string code;
    std::string message;
};

struct UserRecord {
    bool exists = false;
    std::string name;
    std::uint32_t uid = 0;
    std::uint32_t gid = 0;
    std::string home_dir;
    std::string shell;
    std::vector<std::string> groups;
};

struct GroupRecord {
    bool exists = false;
    std::string name;
    std::uint32_t gid = 0;
    std::vector<std::string> members;
};

struct FsStat {
    bool exists = false;
    bool is_dir = false;
    bool is_symlink = false;
    bool is_regular = false;
    std::uint32_t uid = 0;
    std::uint32_t gid = 0;
    std::uint32_t mode = 0;
};

// Injected privileged OS account backend (real dscl/useradd or in-memory test mock).
class OsAccountBackend {
public:
    virtual ~OsAccountBackend() = default;
    virtual UserRecord lookup_user(const std::string& name) const = 0;
    virtual GroupRecord lookup_group(const std::string& name) const = 0;
    virtual bool uid_in_use(std::uint32_t uid) const = 0;
    virtual Status run_privileged(const std::vector<std::vector<std::string>>& commands, bool macos) = 0;
};

// Injected filesystem seam supporting non-following O_NOFOLLOW 0700 checks without root.
class FsOps {
public:
    virtual ~FsOps() = default;
    virtual FsStat lstat_path(const std::string& path) const = 0;
    virtual Status ensure_dir_0700(const std::string& path, std::uint32_t uid, std::uint32_t gid,
                                   bool allow_chown_from_owner, std::uint32_t owner_uid) = 0;
    virtual Status secure_tree_0700(const std::string& path, std::uint32_t uid, std::uint32_t gid,
                                    bool allow_chown_from_owner, std::uint32_t owner_uid) {
        return ensure_dir_0700(path, uid, gid, allow_chown_from_owner, owner_uid);
    }
    virtual bool path_reachable_by(const std::string& dir, const std::string& user,
                                   const std::vector<std::string>& groups) const = 0;
};

// Injected POSIX privilege-drop syscall seam (real setgroups/setgid/setuid or mock order verifier).
class PrivilegeOps {
public:
    virtual ~PrivilegeOps() = default;
    virtual std::uint32_t current_uid() const = 0;
    virtual std::uint32_t current_euid() const = 0;
    virtual std::uint32_t current_gid() const = 0;
    virtual std::uint32_t current_egid() const = 0;
    virtual Status drop_setgroups(const std::vector<std::uint32_t>& gids) = 0;
    virtual Status drop_setgid(std::uint32_t gid) = 0;
    virtual Status drop_setuid(std::uint32_t uid) = 0;
    virtual Status verify_setuid0_fails(std::uint32_t expected_uid) = 0;
};

struct [[nodiscard]] LaunchExecution {
    bool ok = false;
    bool dropped = false;
    bool wall_entered = false;
    std::uint32_t uid = 0;
    std::uint32_t gid = 0;
    std::vector<std::uint32_t> sup_gids;
    wall::WallPlan wall_plan;
    std::vector<std::string> argv;
    std::vector<std::string> env;
    std::vector<std::string> audit_events;
    std::vector<Refusal> refusals;
    std::string detail;
};

class LaunchExecutor {
public:
    virtual ~LaunchExecutor() = default;
    virtual LaunchExecution enter_wall(const wall::WallPolicySpec& spec, const wall::WallPlan& plan,
                                       std::uint32_t uid, std::uint32_t gid,
                                       const std::vector<std::uint32_t>& sup_gids,
                                       const std::vector<std::string>& audit_events) = 0;
};

enum class UserStep {
    select_seat = 1,
    ensure_user,
    begin_launch,
    drop_sup,
    drop_gid,
    drop_uid,
    verify_drop,
    finish,
};

class UserObserver {
public:
    virtual ~UserObserver() = default;
    virtual void on_step(UserStep step, const std::string& seat, const std::string& detail = {}) = 0;
};

// ---- Slug, UID, Group, and Roster Validation ----

[[nodiscard]] bool is_valid_owner_login(const std::string& name, std::string* out_why = nullptr);
[[nodiscard]] bool is_valid_unix_slug(const std::string& slug, const std::vector<std::string>& extra_reserved = {},
                        std::string* out_why = nullptr);
[[nodiscard]] bool is_privileged_group(const std::string& group);
[[nodiscard]] bool is_safe_unpriv_uid(std::uint32_t uid, std::uint32_t owner_uid);

struct SeatSpec {
    std::string ai_name;
    std::string unix_slug;  // empty for admin; required or normalized from ai_name for non-admin
    std::string owner_user;
    std::uint32_t owner_uid = 0;
    std::string owner_group;
    std::string owner_home;
    std::string home_dir;
    std::string tmp_dir;
    std::vector<std::string> old_read_dirs;
    std::uint32_t requested_uid = 0;  // from config; 0 = the next free 451..499 (no AI name has a built-in UID)
    std::vector<std::string> extra_groups;
    bool explicit_admin = false;
    wall::TargetOS os = wall::TargetOS::macos;
};

struct SeatAssignment {
    std::string ai_name;
    wall::SeatRole role = wall::SeatRole::ai;
    std::string unix_slug;
    std::string owner_user;
    std::uint32_t owner_uid = 0;
    std::uint32_t uid = 0;
    std::uint32_t gid = 0;
    std::string home_dir;
    std::string tmp_dir;
    std::string audit_note;
};

struct [[nodiscard]] RosterPlan {
    std::vector<SeatAssignment> seats;
    std::vector<Refusal> refusals;
    // Seats left out alone, the rest planned as ever: a name that folds onto an earlier seat's (fold_seat_name),
    // which would be that seat's home, key and user. Each names both seats. ok() does not count them: one bad
    // roster line never stops the others or the admin.
    std::vector<Refusal> dropped;
    bool ok() const { return refusals.empty(); }
};

// A seat name as one seat: ASCII A-Z folded to a-z (never the locale's), and trailing dots and spaces dropped, as
// Windows drops them, so "Emma", "emma" and "emma." are one home on a case-insensitive or Windows volume.
[[nodiscard]] std::string fold_seat_name(std::string_view name);

[[nodiscard]] RosterPlan plan_roster(const std::vector<SeatSpec>& specs, const std::vector<std::uint32_t>& existing_uids = {});


// ---- Fast Zero-Allocation Seat Capability Gate (A4 Hot Path) ----

struct CapabilityGrant {
    std::string principal;
    std::string capability;
};

class SeatCapabilityGate {
public:
    SeatCapabilityGate() = default;
    [[nodiscard]] Status configure(const RosterPlan& roster,
                                   const std::vector<CapabilityGrant>& grants,
                                   std::vector<Refusal>* out_refusals = nullptr);

    // Zero steady-state heap allocation hot-path checks over flat contiguous storage.
    [[nodiscard]] bool granted(std::string_view principal, std::string_view capability) const noexcept;
    [[nodiscard]] bool seat_role(std::string_view principal, wall::SeatRole& out_role,
                                 std::uint32_t* out_uid = nullptr) const noexcept;
    [[nodiscard]] std::size_t seat_count() const noexcept { return seats_.size(); }
    [[nodiscard]] std::size_t grant_count() const noexcept { return grants_.size(); }

private:
    struct IndexedSeat {
        std::size_t name_off = 0;
        std::size_t name_len = 0;
        std::size_t slug_off = 0;
        std::size_t slug_len = 0;
        wall::SeatRole role = wall::SeatRole::ai;
        std::uint32_t uid = 0;
    };
    struct IndexedGrant {
        std::size_t prin_off = 0;
        std::size_t prin_len = 0;
        std::size_t cap_off = 0;
        std::size_t cap_len = 0;
    };

    [[nodiscard]] std::string_view sv(std::size_t off, std::size_t len) const noexcept {
        return std::string_view(arena_.data() + off, len);
    }

    std::string arena_;
    std::vector<IndexedSeat> seats_;
    std::vector<IndexedGrant> grants_;
};

// ---- Narrow Helper Verbs, Runtime Root & Sudoers ----

enum class HelperVerb { invalid, user_add, ai_launch };

struct [[nodiscard]] ParsedHelperCall {
    bool ok = false;
    HelperVerb verb = HelperVerb::invalid;
    std::string slug;
    std::string why;
};

// owner_names: every owner login on the machine, from config. None named: every call is refused.
[[nodiscard]] ParsedHelperCall parse_helper_argv(const std::vector<std::string>& argv,
                                                 const std::vector<std::string>& owner_names);
std::string runtime_root(const std::string& owner_user, bool macos);
std::vector<std::string> sudo_launch_argv(const std::string& runtime, const std::string& slug);
std::string sudoers_text(const std::string& owner_user, const std::string& runtime,
                         const std::vector<std::string>& users);
std::vector<std::string> allowed_launch_env(const std::vector<std::string>& env,
                                            std::vector<std::string>* dropped = nullptr);

// ---- User Creation Plan & Execution (`user-add` / `ensure_user`) ----

struct EnsureUserSpec {
    wall::SeatRole role = wall::SeatRole::ai;
    std::string slug;
    std::uint32_t uid = 0;
    std::uint32_t gid = 0;
    std::string owner_user;
    std::uint32_t owner_uid = 0;
    std::string owner_home;
    std::string home_dir;
    std::string tmp_dir;
    std::vector<std::string> extra_groups;
    std::vector<std::string> owner_names;  // all owners on shared machine, from config (e.g. {"owner-one", "owner-two"})
    wall::TargetOS os = wall::TargetOS::macos;
    bool use_sysadminctl = false;
};

struct [[nodiscard]] EnsureUserPlan {
    bool already_exists = false;
    std::string slug;
    std::uint32_t uid = 0;
    std::uint32_t gid = 0;
    std::vector<std::string> groups;
    std::vector<std::vector<std::string>> os_commands;
    std::vector<std::vector<std::string>> acl_commands;
    std::vector<Refusal> refusals;
    bool ok() const { return refusals.empty(); }
};

struct [[nodiscard]] EnsureUserResult {
    bool ok = false;
    EnsureUserPlan plan;
    std::string audit_event;
    std::string detail;
};

[[nodiscard]] EnsureUserPlan plan_ensure_user(const EnsureUserSpec& spec, const OsAccountBackend& os, const FsOps& fs);
[[nodiscard]] EnsureUserResult ensure_user(const EnsureUserSpec& spec, OsAccountBackend& os, FsOps& fs,
                             UserObserver* observer = nullptr);

// ---- Privileged Launch & Permanent Drop (`ai-launch` / `launch_as`) ----

struct LaunchAsSpec {
    wall::SeatRole role = wall::SeatRole::ai;
    std::string ai_name;
    std::string slug;
    std::string owner_user;
    std::uint32_t owner_uid = 0;
    std::string owner_home;
    std::vector<std::string> owner_names;
    bool launch_as_owner = false;         // only valid for SeatRole::admin
    bool admin_unwalled = false;          // explicitly audited when role == admin
    std::string home_dir;
    std::string tmp_dir;
    std::vector<std::string> sibling_homes;
    std::vector<std::string> extra_read_dirs;
    std::vector<std::string> extra_write_dirs;
    std::vector<std::string> argv;
    std::vector<std::string> env;
    bool net_deny = true;
    std::vector<std::string> net_allow;
    bool no_ssh = true;
    std::string ssh_stand_in_dir;
    std::string push_guard_dir;
    bool require_push_guard = false;
    wall::TargetOS os = wall::TargetOS::macos;
};

struct [[nodiscard]] LaunchAsPlan {
    wall::SeatRole role = wall::SeatRole::ai;
    bool runs_as_owner = false;
    std::uint32_t target_uid = 0;
    std::uint32_t target_gid = 0;
    std::vector<std::uint32_t> target_sup_gids;
    std::vector<std::string> audit_events;
    wall::WallPolicySpec wall_spec;
    wall::WallPlan wall_plan;
    std::vector<Refusal> refusals;
    bool ok() const { return refusals.empty(); }
};

[[nodiscard]] Status drop_privileges_forever(std::uint32_t target_uid, std::uint32_t target_gid,
                               const std::vector<std::uint32_t>& sup_gids, PrivilegeOps& priv,
                               std::vector<std::string>* audit = nullptr, UserObserver* observer = nullptr);

[[nodiscard]] LaunchAsPlan plan_launch_as(const LaunchAsSpec& spec, const wall::HostCapabilities& host, const OsAccountBackend& os,
                            const FsOps& fs, const wall::SecretDetector& detector = wall::default_secret_detector());

[[nodiscard]] LaunchExecution launch_as(const LaunchAsSpec& spec, const wall::HostCapabilities& host, const OsAccountBackend& os,
                          const FsOps& fs, PrivilegeOps& priv, LaunchExecutor& exec,
                          const wall::SecretDetector& detector = wall::default_secret_detector(),
                          UserObserver* observer = nullptr);

std::unique_ptr<FsOps> make_posix_fs_ops();
std::unique_ptr<PrivilegeOps> make_posix_privilege_ops();
std::unique_ptr<LaunchExecutor> make_wall_launch_executor();

}  // namespace nexus::app::users
