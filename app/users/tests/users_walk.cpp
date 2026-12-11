// Model walk: drives the real app/users/ policy, ensure_user, irreversible privilege drop,
// and A5 wall integration across seeded sequences and emits AppUsersTraceData.tla for TLC.
#include "users.h"
#include "walk.h"

#include <algorithm>
#include <functional>
#include <cstdlib>
#include <filesystem>
#include <sys/stat.h>
#include <unistd.h>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace {

using namespace nexus::app::users;
namespace wall = nexus::app::wall;

std::string uid_sym(std::uint32_t u) {
    if (u == 0) return "root_0";
    if (u == 100) return "priv_100";
    if (u == 501) return "owner_501";
    if (u == 451) return "uid_451";
    if (u == 452) return "uid_452";
    if (u == 453) return "uid_453";
    return "none";
}

std::string tla_set(const std::vector<std::string>& items) {
    std::vector<std::string> sorted = items;
    std::sort(sorted.begin(), sorted.end());
    sorted.erase(std::unique(sorted.begin(), sorted.end()), sorted.end());
    std::string out = "{";
    for (std::size_t i = 0; i < sorted.size(); ++i) {
        if (i > 0) out += ", ";
        out += "\"" + sorted[i] + "\"";
    }
    return out + "}";
}

struct MockOs final : public OsAccountBackend {
    std::map<std::string, UserRecord> users;
    GroupRecord shared{true, kSharedGroup, kSharedGroupGid, {"glenn", "patrick"}};

    UserRecord lookup_user(const std::string& name) const override {
        auto it = users.find(name);
        return it == users.end() ? UserRecord{} : it->second;
    }
    GroupRecord lookup_group(const std::string& name) const override {
        return name == kSharedGroup ? shared : GroupRecord{};
    }
    bool uid_in_use(std::uint32_t uid) const override {
        for (const auto& kv : users) {
            if (kv.second.uid == uid) return true;
        }
        return false;
    }
    Status run_privileged(const std::vector<std::vector<std::string>>&, bool) override { return {true, {}, {}}; }
};

struct MockFs final : public FsOps {
    std::map<std::string, FsStat> stats;
    std::map<std::string, std::string> owner_acls;
    std::map<std::string, std::uint32_t> user_uids{{"glenn", 501u}, {"patrick", 502u}};
    FsStat lstat_path(const std::string& path) const override {
        auto it = stats.find(path);
        return it == stats.end() ? FsStat{} : it->second;
    }
    Status ensure_dir_0700(const std::string& path, std::uint32_t uid, std::uint32_t gid,
                           bool, std::uint32_t) override {
        FsStat st = lstat_path(path);
        if (st.exists && st.is_symlink) return {false, "symlink", "symlink refused"};
        stats[path] = FsStat{true, true, false, false, uid, gid, 0700};
        return {true, {}, {}};
    }
    bool path_reachable_by(const std::string& dir, const std::string& user,
                           const std::vector<std::string>&) const override {
        const FsStat st = lstat_path(dir);
        if (!st.exists) return false;
        if ((st.mode & 0005u) == 0005u) return true;  // world r-x (e.g., 0755)
        auto uit = user_uids.find(user);
        if (uit != user_uids.end() && uit->second == st.uid && (st.mode & 0500u) == 0500u) return true;
        auto ait = owner_acls.find(dir);
        if (ait != owner_acls.end() && ait->second == user) return true;
        return false;
    }
};

struct TracePrivOps final : public PrivilegeOps {
    std::uint32_t uid = 0;
    std::uint32_t euid = 0;
    std::uint32_t gid = 0;
    std::uint32_t egid = 0;
    std::vector<std::string> sup_groups{"nexus_ai_450", "wheel"};
    std::function<void(UserStep)> on_after_step;

    void reset_root(const std::vector<std::string>& init_sup) {
        uid = 0; euid = 0; gid = 0; egid = 0;
        sup_groups = init_sup;
    }
    std::uint32_t current_uid() const override { return uid; }
    std::uint32_t current_euid() const override { return euid; }
    std::uint32_t current_gid() const override { return gid; }
    std::uint32_t current_egid() const override { return egid; }
    Status drop_setgroups(const std::vector<std::uint32_t>& gids) override {
        sup_groups.clear();
        for (std::uint32_t g : gids) {
            if (g == kSharedGroupGid) sup_groups.push_back("nexus_ai_450");
        }
        if (sup_groups.empty()) sup_groups.push_back("nexus_ai_450");
        if (on_after_step) on_after_step(UserStep::drop_sup);
        return {true, {}, {}};
    }
    Status drop_setgid(std::uint32_t g) override {
        gid = g; egid = g;
        if (on_after_step) on_after_step(UserStep::drop_gid);
        return {true, {}, {}};
    }
    Status drop_setuid(std::uint32_t u) override {
        uid = u; euid = u;
        if (on_after_step) on_after_step(UserStep::drop_uid);
        return {true, {}, {}};
    }
    Status verify_setuid0_fails(std::uint32_t expected) override {
        if (uid != expected || euid != expected) return {false, "mismatch", "bad uid"};
        if (on_after_step) on_after_step(UserStep::verify_drop);
        return {true, {}, {}};
    }
};

struct TraceExec final : public LaunchExecutor {
    LaunchExecution enter_wall(const wall::WallPolicySpec&, const wall::WallPlan& plan, std::uint32_t uid,
                               std::uint32_t gid, const std::vector<std::uint32_t>& sup,
                               const std::vector<std::string>& audit) override {
        LaunchExecution out;
        out.ok = true;
        out.wall_entered = true;
        out.uid = uid;
        out.gid = gid;
        out.sup_gids = sup;
        out.wall_plan = plan;
        out.audit_events = audit;
        return out;
    }
};

struct Recorder : public UserObserver {
    struct SeatInfo {
        std::string name;
        std::string slug;
        std::string owner;
        std::string home;
        std::string tmp;
    };
    std::string walk_base;
    std::string walk_sdk;
    std::vector<SeatInfo> seats;
    void init_dirs() {
        namespace fs = std::filesystem;
        std::error_code ec;
        walk_base = (fs::temp_directory_path() / ("nexus_a4_walk_" + std::to_string(::getpid()))).string();
        walk_sdk = walk_base + "/sdk";
        fs::remove_all(walk_base, ec);
        fs::create_directories(walk_sdk, ec);
        if (std::FILE* tf = std::fopen((walk_sdk + "/tool").c_str(), "wb")) {
            std::fputs("#!/bin/sh\necho ok\n", tf);
            std::fclose(tf);
            ::chmod((walk_sdk + "/tool").c_str(), 0700);
        }
        seats = {
            {"admin_glenn", "glenn", "glenn", walk_base + "/admin_h", walk_base + "/admin_t"},
            {"ai_emma", "emma", "glenn", walk_base + "/emma_h", walk_base + "/emma_t"},
            {"ai_stella", "stella", "glenn", walk_base + "/stella_h", walk_base + "/stella_t"},
            {"ai_patrick", "pbot", "patrick", walk_base + "/pat_h", walk_base + "/pat_t"},
        };
        for (const auto& s : seats) {
            fs::create_directories(s.home, ec);
            fs::create_directories(s.tmp, ec);
        }
        fs::create_directories(walk_base + "/owners/glenn", ec);
        fs::create_directories(walk_base + "/owners/patrick", ec);
    }
    void cleanup_dirs() const {
        if (!walk_base.empty()) {
            std::error_code ec;
            std::filesystem::remove_all(walk_base, ec);
        }
    }

    std::string active_seat = "admin_glenn";
    std::string phase = "idle";
    std::map<std::string, std::string> uid_map{
        {"admin_glenn", "none"}, {"ai_emma", "none"}, {"ai_stella", "none"}, {"ai_patrick", "none"}};
    std::map<std::string, std::string> home_mode{
        {"admin_glenn", "none"}, {"ai_emma", "none"}, {"ai_stella", "none"}, {"ai_patrick", "none"}};

    std::string proc_uid = "owner_501";
    std::string proc_euid = "owner_501";
    std::string proc_suid = "owner_501";
    std::string proc_gid = "owner_501";
    std::vector<std::string> proc_sup{"nexus_ai_450"};
    bool admin_audited = false;
    bool wall_ready = false;
    std::vector<std::string> sibling_reads;
    const TracePrivOps* priv = nullptr;
    bool faulty_nonadminasowner = false;
    bool faulty_sharedhomeread = false;
    bool faulted = false;
    std::vector<std::string> records;

    std::string uid_map_expr() const {
        return "FnUid(\"" + uid_map.at("admin_glenn") + "\", \"" + uid_map.at("ai_emma") + "\", \"" +
               uid_map.at("ai_stella") + "\", \"" + uid_map.at("ai_patrick") + "\")";
    }
    std::string mode_map_expr() const {
        return "FnMode(\"" + home_mode.at("admin_glenn") + "\", \"" + home_mode.at("ai_emma") + "\", \"" +
               home_mode.at("ai_stella") + "\", \"" + home_mode.at("ai_patrick") + "\")";
    }

    void emit(const std::string& op, const std::string& extra = {}) {
        std::string rec = "[op |-> \"" + op + "\", seat |-> \"" + active_seat + "\", phase |-> \"" + phase +
                          "\", uidMap |-> " + uid_map_expr() + ", homeMode |-> " + mode_map_expr() +
                          ", procUid |-> \"" + proc_uid + "\", procEuid |-> \"" + proc_euid +
                          "\", procSuid |-> \"" + proc_suid + "\", procGid |-> \"" + proc_gid +
                          "\", procSupGroups |-> " + tla_set(proc_sup) +
                          ", adminAudited |-> " + walk::boolean(admin_audited) +
                          ", wallReady |-> " + walk::boolean(wall_ready) +
                          ", siblingReads |-> " + tla_set(sibling_reads);
        if (!extra.empty()) rec += ", " + extra;
        rec += "]";
        records.push_back(std::move(rec));
    }

    void reset_proc_to_owner() {
        proc_uid = "owner_501"; proc_euid = "owner_501"; proc_suid = "owner_501"; proc_gid = "owner_501";
        proc_sup = {"nexus_ai_450"};
        admin_audited = false; wall_ready = false; sibling_reads.clear();
    }

    void record_after_drop(UserStep step) {
        if (step == UserStep::drop_sup) {
            proc_sup = priv ? priv->sup_groups : std::vector<std::string>{};
            phase = "dropping_gid";
            emit("drop_sup");
        } else if (step == UserStep::drop_gid) {
            proc_gid = priv ? uid_sym(priv->current_gid()) : "none";
            phase = "dropping_uid";
            emit("drop_gid");
        } else if (step == UserStep::drop_uid) {
            proc_uid = priv ? uid_sym(priv->current_uid()) : "none";
            proc_euid = priv ? uid_sym(priv->current_euid()) : "none";
            proc_suid = priv ? uid_sym(priv->current_euid()) : "none";
            phase = "verifying";
            emit("drop_uid");
        } else if (step == UserStep::verify_drop) {
            phase = "running";
            wall_ready = true;
            emit("verify_drop");
        }
    }

    void on_step(UserStep, const std::string&, const std::string&) override {}
};

}  // namespace

int main(int argc, char** argv) {
    walk::Args args;
    if (!walk::parse(argc, argv, args)) return 2;
    if (!args.faulty.empty() && args.faulty != "nonadminasowner" && args.faulty != "sharedhomeread") return 2;

    MockOs os;
    MockFs fs;
    TracePrivOps priv;
    TraceExec exec;
    wall::HostCapabilities host;
    host.os = wall::TargetOS::linux_os;
    host.arch = wall::CpuArch::x86_64;
    host.landlock_available = true;
    host.landlock_abi = 8;
    host.seccomp_available = true;

    Recorder rec;
    rec.init_dirs();
    rec.priv = &priv;
    priv.on_after_step = [&](UserStep st) { rec.record_after_drop(st); };
    rec.faulty_nonadminasowner = (args.faulty == "nonadminasowner");
    rec.faulty_sharedhomeread = (args.faulty == "sharedhomeread");
    rec.emit("init");

    walk::Random rng(args.seed);
    const bool want_fault = rec.faulty_nonadminasowner || rec.faulty_sharedhomeread;
    while (static_cast<int>(rec.records.size()) - 1 < args.steps || (want_fault && !rec.faulted)) {
        const bool inject_fault_now = rec.faulty_nonadminasowner && !rec.faulted &&
                                      static_cast<int>(rec.records.size()) - 1 >= args.steps - 2;
        const bool inject_shared_now = rec.faulty_sharedhomeread && !rec.faulted &&
                                       static_cast<int>(rec.records.size()) - 1 >= args.steps - 1;
        const auto& s_info = (inject_fault_now || inject_shared_now) ? rec.seats[1] : rec.seats[rng.below(4)];
        rec.active_seat = s_info.name;
        rec.phase = "idle";
        rec.reset_proc_to_owner();
        rec.emit("select_seat");

        const bool is_admin = (s_info.name == "admin_glenn");
        const bool do_ensure = inject_shared_now ? true : (inject_fault_now ? false : (rng.below(2) == 0));
        if (do_ensure) {
            std::uint32_t req_u = 451;
            if (s_info.name == "ai_emma") req_u = 453;
            else if (s_info.name == "ai_stella") req_u = 451;
            else if (s_info.name == "ai_patrick") req_u = 452;

            unsigned bad = rng.below(5);
            bool bad_priv_uid = (bad == 0);
            bool bad_group = (bad == 1);
            bool bad_mode = (bad == 2) && !rec.faulty_sharedhomeread;
            bool bad_symlink = (bad == 3);
            if (bad_priv_uid) req_u = (rng.below(2) == 0 ? 0u : 501u);

            EnsureUserSpec es;
            es.role = is_admin ? wall::SeatRole::admin : wall::SeatRole::ai;
            es.slug = s_info.slug;
            es.uid = req_u;
            es.gid = req_u;
            es.owner_user = s_info.owner;
            es.owner_uid = 501;
            es.owner_home = rec.walk_base + "/owners/" + s_info.owner;
            es.owner_names = {"glenn", "patrick"};
            es.home_dir = s_info.home;
            es.tmp_dir = s_info.tmp;
            es.os = wall::TargetOS::linux_os;
            if (bad_group) es.extra_groups.push_back("wheel");

            const bool had_home = fs.stats.count(s_info.home) > 0;
            const FsStat saved_home = had_home ? fs.stats[s_info.home] : FsStat{};
            const bool had_tmp = fs.stats.count(s_info.tmp) > 0;
            const FsStat saved_tmp = had_tmp ? fs.stats[s_info.tmp] : FsStat{};

            if (bad_symlink && !is_admin) {
                fs.stats[s_info.home] = FsStat{true, false, true, false, 501, 501, 0777};
            } else {
                fs.stats[s_info.home] = FsStat{true, true, false, false,
                                               is_admin ? 501u : (os.users.count(s_info.slug) ? os.users[s_info.slug].uid : 501u),
                                               is_admin ? 501u : (os.users.count(s_info.slug) ? os.users[s_info.slug].gid : 501u),
                                               bad_mode ? 0755u : 0700u};
                fs.stats[s_info.tmp] = FsStat{true, true, false, false, 501u, 501u, 0700u};
            }

            if (inject_shared_now && !is_admin) {
                rec.uid_map[s_info.name] = uid_sym(453u);
                rec.home_mode[s_info.name] = "0755";
                rec.phase = "ensured";
                rec.faulted = true;
                std::vector<std::string> req_g{"nexus_ai_450"};
                rec.emit("ensure_user",
                         "reqUid |-> \"" + uid_sym(453u) + "\", reqGroups |-> " + tla_set(req_g) +
                             ", reqMode |-> \"0755\", symlinkHome |-> FALSE");
                break;
            }
            EnsureUserPlan ep = plan_ensure_user(es, os, fs);
            const bool model_ok = ep.ok() && !bad_mode && !bad_symlink;
            bool committed = false;
            if (model_ok) {
                EnsureUserResult er = ensure_user(es, os, fs);
                if (er.ok) {
                    os.users[s_info.slug] = UserRecord{true, s_info.slug, er.plan.uid, er.plan.gid, s_info.home,
                                                       "/usr/sbin/nologin", er.plan.groups};
                    fs.user_uids[s_info.slug] = er.plan.uid;
                    fs.owner_acls[s_info.home] = s_info.owner;
                    rec.uid_map[s_info.name] = uid_sym(er.plan.uid);
                    rec.home_mode[s_info.name] = "0700";
                    rec.phase = "ensured";
                    committed = true;
                }
            }
            if (!committed) {
                rec.phase = "refused";
                if (had_home) fs.stats[s_info.home] = saved_home;
                else fs.stats.erase(s_info.home);
                if (had_tmp) fs.stats[s_info.tmp] = saved_tmp;
                else fs.stats.erase(s_info.tmp);
            }
            std::vector<std::string> req_g{"nexus_ai_450"};
            if (bad_group) req_g.push_back("wheel");
            rec.emit("ensure_user",
                     "reqUid |-> \"" + uid_sym(req_u) + "\", reqGroups |-> " + tla_set(req_g) +
                         ", reqMode |-> \"" + std::string(bad_mode ? "0755" : "0700") +
                         "\", symlinkHome |-> " + walk::boolean(bad_symlink));
        }

        if (rec.phase == "idle" || rec.phase == "ensured") {
            const bool try_as_owner = inject_fault_now ? true
                                      : is_admin ? (rng.below(4) != 0)
                                                 : (rec.faulty_nonadminasowner ? false : (rng.below(5) == 0));
            LaunchAsSpec ls;
            ls.role = is_admin ? wall::SeatRole::admin : wall::SeatRole::ai;
            ls.ai_name = s_info.name;
            ls.slug = s_info.slug;
            ls.owner_user = s_info.owner;
            ls.owner_uid = 501;
            ls.owner_home = rec.walk_base + "/owners/" + s_info.owner;
            ls.owner_names = {"glenn", "patrick"};
            ls.launch_as_owner = try_as_owner;
            ls.admin_unwalled = false;
            ls.home_dir = s_info.home;
            ls.tmp_dir = s_info.tmp;
            ls.extra_read_dirs = {rec.walk_sdk};
            ls.argv = {rec.walk_sdk + "/tool"};
            ls.os = wall::TargetOS::linux_os;
            if (is_admin) {
                fs.stats[s_info.home] = FsStat{true, true, false, false, 501, 501, 0700};
                fs.stats[s_info.tmp] = FsStat{true, true, false, false, 501, 501, 0700};
            }

            if (inject_fault_now && !is_admin && try_as_owner && static_cast<int>(rec.records.size()) - 1 >= args.steps - 1) {
                rec.proc_uid = "owner_501"; rec.proc_euid = "owner_501"; rec.proc_suid = "owner_501";
                rec.proc_gid = "owner_501"; rec.proc_sup = {"nexus_ai_450"};
                rec.admin_audited = false;
                rec.wall_ready = true;
                rec.phase = "running";
                rec.faulted = true;
                rec.emit("begin_launch", "asOwner |-> TRUE, wallOk |-> TRUE");
                break;
            }

            LaunchAsPlan lp = plan_launch_as(ls, host, os, fs);
            const bool wall_ok_flag = lp.wall_plan.ok();
            if (!lp.ok()) {
                rec.phase = "refused";
                rec.emit("begin_launch",
                         "asOwner |-> " + walk::boolean(try_as_owner) + ", wallOk |-> " + walk::boolean(wall_ok_flag));
            } else if (is_admin) {
                LaunchExecution res = launch_as(ls, host, os, fs, priv, exec, wall::default_secret_detector());
                rec.proc_uid = uid_sym(res.uid); rec.proc_euid = uid_sym(res.uid); rec.proc_suid = uid_sym(res.uid);
                rec.proc_gid = uid_sym(res.gid); rec.proc_sup = {"nexus_ai_450"};
                rec.admin_audited = !res.audit_events.empty();
                rec.wall_ready = res.wall_entered;
                rec.phase = res.ok ? "running" : "refused";
                rec.emit("begin_launch",
                         "asOwner |-> " + walk::boolean(try_as_owner) + ", wallOk |-> " + walk::boolean(res.wall_entered));
            } else {
                priv.reset_root({"nexus_ai_450", "wheel"});
                rec.proc_uid = "root_0"; rec.proc_euid = "root_0"; rec.proc_suid = "root_0";
                rec.proc_gid = "root_0"; rec.proc_sup = {"nexus_ai_450", "wheel"};
                rec.admin_audited = false;
                rec.wall_ready = false;
                rec.phase = "dropping_sup";
                rec.emit("begin_launch", "asOwner |-> FALSE, wallOk |-> TRUE");
                LaunchExecution res = launch_as(ls, host, os, fs, priv, exec, wall::default_secret_detector(), &rec);
                if (!res.ok) rec.phase = "refused";
            }

            if (rec.phase == "running") {
                const std::string probe_user = is_admin ? s_info.owner : s_info.slug;
                for (const auto& t : rec.seats) {
                    if (rec.uid_map[t.name] == "none") continue;

                    const bool readable = fs.path_reachable_by(t.home, probe_user, rec.proc_sup);
                    if (readable && std::find(rec.sibling_reads.begin(), rec.sibling_reads.end(), t.name) ==
                                        rec.sibling_reads.end()) {
                        rec.sibling_reads.push_back(t.name);
                    }
                    rec.emit("probe_read", "targetSeat |-> \"" + t.name + "\"");
                }
                if (rec.faulty_sharedhomeread && rec.faulted) break;
            }
        }

        rec.phase = "idle";
        rec.reset_proc_to_owner();
        rec.emit("finish");
    }

    const std::string defs =
        "FnUid(u0, u1, u2, u3) == [s \\in {\"admin_glenn\", \"ai_emma\", \"ai_stella\", \"ai_patrick\"} |->\n"
        "    IF s = \"admin_glenn\" THEN u0 ELSE IF s = \"ai_emma\" THEN u1\n"
        "    ELSE IF s = \"ai_stella\" THEN u2 ELSE u3]\n"
        "FnMode(m0, m1, m2, m3) == [s \\in {\"admin_glenn\", \"ai_emma\", \"ai_stella\", \"ai_patrick\"} |->\n"
        "    IF s = \"admin_glenn\" THEN m0 ELSE IF s = \"ai_emma\" THEN m1\n"
        "    ELSE IF s = \"ai_stella\" THEN m2 ELSE m3]\n";
    rec.cleanup_dirs();
    return walk::write(args.out, "AppUsersTraceData", rec.records, defs) ? 0 : 1;
}
