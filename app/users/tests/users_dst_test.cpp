// Deterministic Simulation Testing (DST) for Engine Layer A4 (app/users/).
// Exercises SimClock + SimRng across 10,000+ (and 100,000+) seeds of multi-owner roster planning,
// TouchID/Passkey/OAuth secret injection, SeatCapabilityGate invariants, symlink/permission
// races on homes, and partial setgroups/setgid/setuid + root-regain fault injection.
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "check.h"
#include "users.h"

using namespace nexus::app::users;
namespace wall = nexus::app::wall;

namespace {

struct SimClock {
    std::uint64_t now_ms = 1700000000000ULL;
    void advance(std::uint64_t d) noexcept { now_ms += d; }
};

struct SimRng {
    std::uint64_t state;
    explicit SimRng(std::uint64_t seed) noexcept : state(seed ? seed : 0x6a09e667f3bcc909ULL) {}
    std::uint64_t next_u64() noexcept {
        std::uint64_t z = (state += 0x9e3779b97f4a7c15ULL);
        z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
        z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
        return z ^ (z >> 31);
    }
    std::uint32_t uniform(std::uint32_t bound) noexcept {
        return bound == 0 ? 0 : static_cast<std::uint32_t>(next_u64() % bound);
    }
    bool coin(std::uint32_t pct = 50) noexcept { return uniform(100) < pct; }
};

class SimOsBackend final : public OsAccountBackend {
public:
    std::map<std::string, UserRecord> users;
    std::map<std::string, GroupRecord> groups;
    std::set<std::uint32_t> uids;
    bool fail_privileged = false;

    UserRecord lookup_user(const std::string& name) const override {
        auto it = users.find(name);
        return it == users.end() ? UserRecord{} : it->second;
    }
    GroupRecord lookup_group(const std::string& name) const override {
        auto it = groups.find(name);
        return it == groups.end() ? GroupRecord{} : it->second;
    }
    bool uid_in_use(std::uint32_t uid) const override { return uids.count(uid) > 0; }
    Status run_privileged(const std::vector<std::vector<std::string>>& commands, bool /*macos*/) override {
        if (fail_privileged) return {false, "priv_cmd_failed", "simulated privileged helper failure"};
        (void)commands;
        return {true, {}, {}};
    }
};

class SimFsOps final : public FsOps {
public:
    std::map<std::string, FsStat> stats;
    bool inject_symlink = false;
    bool inject_wide_mode = false;

    FsStat lstat_path(const std::string& path) const override {
        auto it = stats.find(path);
        return it == stats.end() ? FsStat{} : it->second;
    }
    Status ensure_dir_0700(const std::string& path, std::uint32_t uid, std::uint32_t gid,
                           bool /*allow_chown_from_owner*/, std::uint32_t /*owner_uid*/) override {
        if (inject_symlink) return {false, "symlink_refused", "simulated symlink attack"};
        FsStat st;
        st.exists = true;
        st.is_dir = true;
        st.is_symlink = false;
        st.uid = uid;
        st.gid = gid;
        st.mode = inject_wide_mode ? 0755u : 0700u;
        stats[path] = st;
        return inject_wide_mode ? Status{false, "verify_0700_failed", "wide mode"} : Status{true, {}, {}};
    }
    bool path_reachable_by(const std::string&, const std::string&, const std::vector<std::string>&) const override {
        return true;
    }
};

class SimPrivilegeOps final : public PrivilegeOps {
public:
    std::uint32_t uid = 0, euid = 0, gid = 0, egid = 0;
    int step = 0;
    int fail_at_step = -1;
    bool allow_regain_root = false;

    std::uint32_t current_uid() const override { return uid; }
    std::uint32_t current_euid() const override { return euid; }
    std::uint32_t current_gid() const override { return gid; }
    std::uint32_t current_egid() const override { return egid; }

    Status drop_setgroups(const std::vector<std::uint32_t>& gids) override {
        if (step != 0) return {false, "bad_order", "setgroups must be first"};
        if (fail_at_step == 0) return {false, "setgroups_err", "simulated setgroups error"};
        if (gids.empty()) return {false, "empty_groups", "empty gids"};
        step = 1;
        return {true, {}, {}};
    }
    Status drop_setgid(std::uint32_t g) override {
        if (step != 1) return {false, "bad_order", "setgid must follow setgroups"};
        if (fail_at_step == 1) return {false, "setgid_err", "simulated setgid error"};
        gid = egid = g;
        step = 2;
        return {true, {}, {}};
    }
    Status drop_setuid(std::uint32_t u) override {
        if (step != 2) return {false, "bad_order", "setuid must follow setgid"};
        if (fail_at_step == 2) return {false, "setuid_err", "simulated setuid error"};
        uid = euid = u;
        step = 3;
        return {true, {}, {}};
    }
    Status verify_setuid0_fails(std::uint32_t expected_uid) override {
        if (step != 3 || uid != expected_uid) return {false, "bad_order", "verify_setuid0 before drop"};
        if (allow_regain_root) return {false, "regained_root", "simulated kernel allowed setuid(0)!"};
        step = 4;
        return {true, {}, {}};
    }
};

class SimLaunchExec final : public LaunchExecutor {
public:
    bool entered = false;
    LaunchExecution enter_wall(const wall::WallPolicySpec&, wall::WallPlan&& plan,
                               std::uint32_t uid, std::uint32_t gid,
                               const std::vector<std::uint32_t>& sup_gids,
                               const std::vector<std::string>& audit_events) override {
        entered = true;
        LaunchExecution out;
        out.ok = true;
        out.wall_entered = true;
        out.uid = uid;
        out.gid = gid;
        out.sup_gids = sup_gids;
        out.wall_plan = std::move(plan);
        out.argv = plan.argv;
        out.env = plan.env;
        out.audit_events = audit_events;
        return out;
    }
};

LaunchExecution dst_launch_with_host(const LaunchAsSpec& spec, const wall::HostCapabilities& host,
                                     const OsAccountBackend& os, const FsOps& fs, PrivilegeOps& priv,
                                     LaunchExecutor& exec) {
    LaunchAsPlan plan = plan_launch_as(spec, host, os, fs);
    LaunchExecution out;
    out.argv = plan.wall_plan.argv;
    out.env = plan.wall_plan.env;
    out.audit_events = plan.audit_events;
    if (!plan.ok()) {
        out.wall_plan = std::move(plan.wall_plan);
        out.refusals = plan.refusals;
        out.detail = plan.refusals.front().detail;
        return out;
    }
    if (!plan.runs_as_owner) {
        const Status ds = drop_privileges_forever(plan.target_uid, plan.target_gid, plan.target_sup_gids, priv,
                                                  &plan.audit_events);
        if (!ds.ok) {
            out.wall_plan = std::move(plan.wall_plan);
            out.refusals.push_back({ds.code, ds.message});
            out.audit_events = plan.audit_events;
            out.detail = ds.message;
            return out;
        }
        out.dropped = true;
    }
    LaunchExecution entered =
        exec.enter_wall(plan.wall_spec, std::move(plan.wall_plan), plan.target_uid, plan.target_gid,
                        plan.target_sup_gids, plan.audit_events);
    entered.dropped = entered.dropped || out.dropped;
    return entered;
}

}  // namespace

int main(int argc, char** argv) {
    std::uint64_t seeds = 10000;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--seeds") == 0 && i + 1 < argc) {
            seeds = static_cast<std::uint64_t>(std::strtoull(argv[++i], nullptr, 10));
        }
    }

    namespace fs = std::filesystem;
    const fs::path sb = fs::current_path() / "users_dst_sb";
    std::error_code ec;
    fs::remove_all(sb, ec);
    const fs::path d_rowan_home = sb / "ai" / "rowan";
    const fs::path d_rowan_tmp = sb / "tmp" / "rowan";
    const fs::path d_emma_home = sb / "ai" / "emma";
    const fs::path d_emma_tmp = sb / "tmp" / "emma";
    for (const fs::path& p : {d_rowan_home, d_rowan_tmp, d_emma_home, d_emma_tmp}) {
        fs::create_directories(p, ec);
    }
    const std::string s_rowan_home = fs::canonical(d_rowan_home).string();
    const std::string s_rowan_tmp = fs::canonical(d_rowan_tmp).string();
    const std::string s_emma_home = fs::canonical(d_emma_home).string();
    const std::string s_emma_tmp = fs::canonical(d_emma_tmp).string();
    const std::string s_owner_glenn = (sb / "owners" / "glenn").string();
    const std::string s_owner_patrick = (sb / "owners" / "patrick").string();

    std::uint64_t verified = 0;
    for (std::uint64_t seed = 1; seed <= seeds; ++seed) {
        SimRng rng(seed);
        SimClock clock;
        clock.advance(rng.uniform(10000));

        // 1. Multi-owner roster + SeatCapabilityGate invariants
        SeatSpec admin_seat;
        admin_seat.ai_name = "rowan";
        admin_seat.owner_user = "glenn";
        admin_seat.owner_uid = 501;
        admin_seat.owner_home = s_owner_glenn;
        admin_seat.home_dir = s_rowan_home;
        admin_seat.tmp_dir = s_rowan_tmp;
        admin_seat.os = rng.coin() ? wall::TargetOS::macos : wall::TargetOS::linux_os;

        SeatSpec ai_seat;
        ai_seat.ai_name = "emma";
        ai_seat.unix_slug = rng.coin(10) ? (rng.coin() ? "root" : "-bad") : "emma";
        ai_seat.owner_user = rng.coin(30) ? "patrick" : "glenn";
        ai_seat.owner_uid = (ai_seat.owner_user == "patrick") ? 502u : 501u;
        ai_seat.owner_home = (ai_seat.owner_user == "patrick") ? s_owner_patrick : s_owner_glenn;
        ai_seat.home_dir = rng.coin(10) ? ai_seat.owner_home + "/emma" : s_emma_home;
        ai_seat.tmp_dir = s_emma_tmp;
        ai_seat.explicit_admin = rng.coin(8);
        if (rng.coin(10)) ai_seat.extra_groups.push_back("wheel");
        ai_seat.os = admin_seat.os;

        const RosterPlan roster = plan_roster({admin_seat, ai_seat});
        const bool bad_roster_fault = (ai_seat.unix_slug != "emma") ||
                                      (ai_seat.home_dir != s_emma_home) ||
                                      ai_seat.explicit_admin || !ai_seat.extra_groups.empty();
        if (bad_roster_fault) {
            if (roster.ok()) {
                CHECK_DETAIL(false, "faulty roster spec accepted");
                break;
            }
            ++verified;
            continue;
        }
        if (!roster.ok() || roster.seats.size() != 2) {
            CHECK_DETAIL(false, "valid roster spec rejected");
            break;
        }

        // Non-admin UID must never be 0 or owner_uid.
        const SeatAssignment& emma = roster.seats[1];
        if (emma.role != wall::SeatRole::ai || emma.uid < kHiddenUidMin || emma.uid == emma.owner_uid) {
            CHECK_DETAIL(false, "emma UID isolation violated");
            break;
        }

        // SeatCapabilityGate: test escalation refusal vs valid capability grant
        SeatCapabilityGate gate;
        const bool try_escalate = rng.coin(20);
        std::vector<CapabilityGrant> grants = {{"emma", "bus.send"}, {"emma", "ssh.run"}};
        if (try_escalate) {
            grants.push_back({"emma", rng.coin() ? "jobs.unwalled" : "users.launch_as_owner"});
        }
        const Status gs = gate.configure(roster, grants);
        if (try_escalate) {
            if (gs.ok) {
                CHECK_DETAIL(false, "SeatCapabilityGate allowed admin escalation on non-admin AI");
                break;
            }
        } else {
            if (!gs.ok || !gate.granted("rowan", "admin") || !gate.granted("emma", "bus.send") ||
                gate.granted("emma", "admin") || gate.granted("emma", "jobs.unwalled") ||
                gate.granted("stranger", "bus.send")) {
                CHECK_DETAIL(false, "SeatCapabilityGate authorization mismatch");
                break;
            }
        }

        // 2. Privilege-drop & O_NOFOLLOW launch fault injection
        SimOsBackend os;
        os.users["emma"] = UserRecord{true, "emma", emma.uid, emma.gid, emma.home_dir, "/usr/bin/false", {kSharedGroup}};
        os.groups[kSharedGroup] = GroupRecord{true, kSharedGroup, kSharedGroupGid, {"emma"}};

        SimFsOps fs;
        const bool symlink_attack = rng.coin(15);
        const bool wide_mode_attack = rng.coin(15);
        fs.stats[emma.home_dir] = FsStat{true, !symlink_attack, symlink_attack, false, emma.uid, emma.gid,
                                         wide_mode_attack ? 0755u : 0700u};
        fs.stats[emma.tmp_dir] = FsStat{true, true, false, false, emma.uid, emma.gid, 0700u};

        SimPrivilegeOps priv;
        if (rng.coin(20)) priv.fail_at_step = static_cast<int>(rng.uniform(3));
        if (rng.coin(15)) priv.allow_regain_root = true;

        SimLaunchExec exec;
        wall::HostCapabilities host;
        host.os = wall::TargetOS::linux_os;
        host.arch = wall::CpuArch::x86_64;
        host.landlock_available = true;
        host.landlock_abi = 6;
        host.seccomp_available = true;

        LaunchAsSpec lspec;
        lspec.role = wall::SeatRole::ai;
        lspec.ai_name = "emma";
        lspec.slug = "emma";
        lspec.owner_user = emma.owner_user;
        lspec.owner_uid = emma.owner_uid;
        lspec.owner_home = ai_seat.owner_home;
        lspec.owner_names = {"glenn", "patrick"};
        lspec.launch_as_owner = rng.coin(10);  // Fault: non-admin requesting launch_as_owner!
        lspec.home_dir = emma.home_dir;
        lspec.tmp_dir = emma.tmp_dir;
        lspec.sibling_homes = {s_rowan_home};
        lspec.argv = {"/bin/echo", "ok"};
        if (rng.coin(15)) {
            // Fault: TouchID/Passkey/OAuth token leaked in env!
            lspec.env.push_back("NEXUS_TOOL_ANSWER=gho_1234567890abcdefABCDEF123456");
        } else {
            lspec.env.push_back("LANG=C");
        }
        lspec.os = wall::TargetOS::linux_os;

        const LaunchExecution lex = dst_launch_with_host(lspec, host, os, fs, priv, exec);
        const bool any_launch_fault = symlink_attack || wide_mode_attack || (priv.fail_at_step >= 0) ||
                                      priv.allow_regain_root || lspec.launch_as_owner ||
                                      (lspec.env.front().find("gho_") != std::string::npos);
        if (any_launch_fault) {
            if (lex.ok || exec.entered) {
                CHECK_DETAIL(false, "launch_as entered wall despite injected security/drop fault");
                break;
            }
        } else {
            if (!lex.ok || !lex.dropped || !exec.entered || priv.step != 4 || lex.uid != emma.uid) {
                CHECK_DETAIL(false, "clean launch_as failed: " + lex.detail);
                break;
            }
        }
        ++verified;
    }

    fs::remove_all(sb, ec);
    CHECK(verified == seeds);
    std::printf("users_dst_test: %llu seeds verified\n", static_cast<unsigned long long>(verified));
    return wall_check::finish("app_users_dst");
}
