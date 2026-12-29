// Comprehensive unit + integration tests for Engine Layer A4 (app/users/).
// Zero sudo calls, zero real system user mutations, zero sleeps.
#include "check.h"
#include "users.h"

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <map>
#include <string>
#include <vector>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#if defined(_WIN32)
#include <process.h>
#else
#include <unistd.h>
#endif

namespace {
struct ScopedUniqueTempDir {
    std::filesystem::path path;
    explicit ScopedUniqueTempDir(const char* prefix) {
        std::error_code ec;
        const std::filesystem::path base = std::filesystem::temp_directory_path(ec);
#if !defined(_WIN32)
        std::string tmpl = (base / (std::string(prefix) + "-XXXXXX")).string();
        if (char* created = ::mkdtemp(tmpl.data())) {
            path = created;
            return;
        }
#endif
        static std::atomic<std::uint64_t> seq{0};
        const auto now = static_cast<std::uint64_t>(
            std::chrono::steady_clock::now().time_since_epoch().count());
#if defined(_WIN32)
        const auto pid = static_cast<std::uint64_t>(::_getpid());
#else
        const auto pid = static_cast<std::uint64_t>(::getpid());
#endif
        path = base / (std::string(prefix) + "-" + std::to_string(pid) + "-" +
                       std::to_string(now) + "-" + std::to_string(++seq));
        std::filesystem::create_directories(path, ec);
    }
    ~ScopedUniqueTempDir() {
        if (!path.empty()) {
            std::error_code ec;
            std::filesystem::remove_all(path, ec);
        }
    }
    ScopedUniqueTempDir(const ScopedUniqueTempDir&) = delete;
    ScopedUniqueTempDir& operator=(const ScopedUniqueTempDir&) = delete;
};
}  // namespace


#if !defined(_WIN32)
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace fs = std::filesystem;
using namespace nexus::app::users;
namespace wall = nexus::app::wall;

namespace {

class RecordingBackend final : public OsAccountBackend {
public:
    std::map<std::string, UserRecord> users;
    std::map<std::string, GroupRecord> groups;
    std::vector<std::uint32_t> extra_used_uids;
    std::vector<std::vector<std::string>> ran_commands;
    bool fail_next_privileged = false;

    UserRecord lookup_user(const std::string& name) const override {
        auto it = users.find(name);
        return it == users.end() ? UserRecord{} : it->second;
    }
    GroupRecord lookup_group(const std::string& name) const override {
        auto it = groups.find(name);
        return it == groups.end() ? GroupRecord{} : it->second;
    }
    bool uid_in_use(std::uint32_t uid) const override {
        if (std::find(extra_used_uids.begin(), extra_used_uids.end(), uid) != extra_used_uids.end()) return true;
        for (const auto& kv : users) {
            if (kv.second.uid == uid) return true;
        }
        return false;
    }
    Status run_privileged(const std::vector<std::vector<std::string>>& commands, bool) override {
        if (fail_next_privileged) return {false, "sudo_denied", "injected privileged refusal"};
        for (const auto& c : commands) ran_commands.push_back(c);
        return {true, {}, {}};
    }
};

class MockFsOps final : public FsOps {
public:
    std::map<std::string, FsStat> stats;
    bool allow_traverse = true;

    FsStat lstat_path(const std::string& path) const override {
        auto it = stats.find(path);
        return it == stats.end() ? FsStat{} : it->second;
    }
    Status ensure_dir_0700(const std::string& path, std::uint32_t uid, std::uint32_t gid,
                           bool allow_chown_from_owner, std::uint32_t owner_uid) override {
        FsStat st = lstat_path(path);
        if (st.exists && st.is_symlink) {
            return {false, "symlink_refused", "refusing symlinked directory: " + path};
        }
        if (st.exists && !st.is_dir) {
            return {false, "not_dir", "not a directory: " + path};
        }
        if (st.exists && st.uid != uid && !(allow_chown_from_owner && st.uid == owner_uid)) {
            return {false, "foreign_owner", "wrong owner"};
        }
        stats[path] = FsStat{true, true, false, false, uid, gid, 0700};
        return {true, {}, {}};
    }
    bool path_reachable_by(const std::string&, const std::string&, const std::vector<std::string>&) const override {
        return allow_traverse;
    }
};

// Audit r1 (identity): between plan_ensure_user and the directory step, another AI makes the target directory.
class RaceBackend final : public OsAccountBackend {
public:
    MockFsOps* fs = nullptr;
    std::string plant_path;
    std::uint32_t plant_uid = 0;
    UserRecord lookup_user(const std::string&) const override { return {}; }
    GroupRecord lookup_group(const std::string&) const override { return {}; }
    bool uid_in_use(std::uint32_t) const override { return false; }
    std::uint32_t chown_uid = 0;  // what the planned "chown -h slug:slug dir" makes the owner, as the real one does
    Status run_privileged(const std::vector<std::vector<std::string>>& commands, bool) override {
        if (fs != nullptr && !plant_path.empty()) {
            fs->stats[plant_path] = FsStat{true, true, false, false, plant_uid, plant_uid, 0777};
            plant_path.clear();
            return {true, {}, {}};
        }
        for (const auto& c : commands) {
            if (fs != nullptr && c.size() == 4 && c[0] == "/usr/sbin/chown" && c[1] == "-h") {
                FsStat& st = fs->stats[c[3]];
                st.uid = chown_uid;
                st.gid = chown_uid;
            }
        }
        return {true, {}, {}};
    }
};

class RecordingPrivOps final : public PrivilegeOps {
public:
    std::uint32_t uid = 0;
    std::uint32_t euid = 0;
    std::uint32_t gid = 0;
    std::uint32_t egid = 0;
    std::vector<std::string> calls;
    bool fail_setgroups = false;
    bool fail_setgid = false;
    bool fail_setuid = false;
    bool allow_regain_root_bug = false;

    std::uint32_t current_uid() const override { return uid; }
    std::uint32_t current_euid() const override { return euid; }
    std::uint32_t current_gid() const override { return gid; }
    std::uint32_t current_egid() const override { return egid; }

    Status drop_setgroups(const std::vector<std::uint32_t>& gids) override {
        std::string item = "setgroups:[";
        for (std::size_t i = 0; i < gids.size(); ++i) {
            if (i > 0) item += ",";
            item += std::to_string(gids[i]);
        }
        calls.push_back(item + "]");
        if (fail_setgroups) return {false, "eperm_setgroups", "simulated EPERM in setgroups"};
        return {true, {}, {}};
    }
    Status drop_setgid(std::uint32_t g) override {
        calls.push_back("setgid:" + std::to_string(g));
        if (fail_setgid) return {false, "eperm_setgid", "simulated EPERM in setgid"};
        gid = g; egid = g;
        return {true, {}, {}};
    }
    Status drop_setuid(std::uint32_t u) override {
        calls.push_back("setuid:" + std::to_string(u));
        if (fail_setuid) return {false, "eperm_setuid", "simulated EPERM in setuid"};
        uid = u; euid = u;
        return {true, {}, {}};
    }
    Status verify_setuid0_fails(std::uint32_t expected_uid) override {
        calls.push_back("verify_setuid0_fails:" + std::to_string(expected_uid));
        if (allow_regain_root_bug) {
            return {false, "regain_root_possible", "simulated setuid(0) unexpectedly succeeded"};
        }
        return (uid == expected_uid && euid == expected_uid && euid != 0)
                   ? Status{true, {}, {}}
                   : Status{false, "uid_mismatch", "UID mismatch"};
    }
};

class CapturingExecutor final : public LaunchExecutor {
public:
    bool invoked = false;
    std::uint32_t seen_uid = 0;
    std::uint32_t seen_gid = 0;
    std::vector<std::uint32_t> seen_sup;
    wall::WallPolicySpec seen_spec;
    wall::WallPlan seen_plan;
    std::vector<std::string> seen_audit;

    LaunchExecution enter_wall(const wall::WallPolicySpec& spec, const wall::WallPlan& plan, std::uint32_t uid,
                               std::uint32_t gid, const std::vector<std::uint32_t>& sup_gids,
                               const std::vector<std::string>& audit_events) override {
        invoked = true;
        seen_uid = uid;
        seen_gid = gid;
        seen_sup = sup_gids;
        seen_spec = spec;
        seen_plan = plan;
        seen_audit = audit_events;
        LaunchExecution out;
        out.ok = true;
        out.wall_entered = true;
        out.uid = uid;
        out.gid = gid;
        out.sup_gids = sup_gids;
        out.wall_plan = plan;
        out.argv = plan.argv;
        out.env = plan.env;
        out.audit_events = audit_events;
        return out;
    }
};

bool has_code(const std::vector<Refusal>& r, const std::string& code) {
    for (const auto& x : r) {
        if (x.code == code) return true;
    }
    return false;
}

bool has_cmd_token(const std::vector<std::vector<std::string>>& cmds, const std::string& needle) {
    for (const auto& cmd : cmds) {
        for (const auto& tok : cmd) {
            if (tok.find(needle) != std::string::npos) return true;
        }
    }
    return false;
}

void test_slug_and_uid_matrix() {
    std::printf("-- POSIX slug, UID, and privileged group refusal matrix\n");
    std::string why;
    CHECK(is_valid_unix_slug("stella", {}, &why));
    CHECK(is_valid_unix_slug("emma", {}, &why));
    CHECK(is_valid_unix_slug("ai-worker_1", {}, &why));
    CHECK(is_valid_unix_slug("a123456789012345678901234567890"));  // 31 chars

    for (const char* bad : {"", "a1234567890123456789012345678901", "1user", "-o", "--flag", "_spotlight",
                            "Upper", "user.name", "a b", "a/b", "root", "daemon",
                            "wheel", "sudo", "admin", "adm", "docker", "sshd", "nobody"}) {
        CHECK_DETAIL(!is_valid_unix_slug(bad, {}, &why), bad);
    }
    CHECK(!is_valid_unix_slug("alice", {"alice"}));
    // Owner logins are refused as AI slugs because config names them, never by a built-in list.
    CHECK(!is_valid_unix_slug("quill", {"quill", "harbor"}) && !is_valid_unix_slug("harbor", {"quill", "harbor"}));
    CHECK(is_valid_unix_slug("quill", {}) && is_valid_unix_slug("glenn", {"quill"}) &&
          is_valid_unix_slug("patrick", {"quill"}));
    CHECK(is_valid_owner_login("glenn"));
    CHECK(is_valid_owner_login("patrick"));
    CHECK(!is_valid_owner_login("root"));

    CHECK(is_privileged_group("wheel"));
    CHECK(is_privileged_group("sudo"));
    CHECK(is_privileged_group("adm"));
    CHECK(is_privileged_group("docker"));
    CHECK(is_privileged_group("ADMIN"));
    CHECK(!is_privileged_group("nexus-ai"));
    CHECK(!is_privileged_group("emma"));

    CHECK(!is_safe_unpriv_uid(0, 501));
    CHECK(!is_safe_unpriv_uid(399, 501));
    CHECK(!is_safe_unpriv_uid(501, 501));
    CHECK(is_safe_unpriv_uid(451, 501));
}

void test_roster_and_shared_machine_isolation() {
    std::printf("-- admin-first-AI roster & shared-machine owner separation\n");
    std::vector<SeatSpec> specs{
        {"rowan", "", "glenn", 501, "staff", "/Users/person", "/Users/Shared/rowan", "/tmp/rowan", {}, 0, {}, true, wall::TargetOS::macos},
        {"emma", "emma", "glenn", 501, "staff", "/Users/person", "/Users/Shared/emma", "/tmp/emma", {}, 0, {}, false, wall::TargetOS::macos},
        {"stella", "stella", "glenn", 501, "staff", "/Users/person", "/Users/Shared/stella", "/tmp/stella", {}, 0, {}, false, wall::TargetOS::macos},
        {"pat-worker", "patbot", "patrick", 502, "staff", "/home/person2", "/srv/nexus/patbot", "/tmp/patbot", {}, 0, {}, false, wall::TargetOS::linux_os},
    };
    RosterPlan rp = plan_roster(specs);
    CHECK(rp.ok());
    CHECK(rp.seats.size() == 4);
    CHECK(rp.seats[0].role == wall::SeatRole::admin && rp.seats[0].uid == 501);
    CHECK(rp.seats[0].audit_note.find("admin_seat_runs_as_owner:glenn") != std::string::npos);
    // No AI name has a built-in UID: each takes the next free hidden slot in roster order.
    CHECK(rp.seats[1].role == wall::SeatRole::ai && rp.seats[1].uid == 451);
    CHECK(rp.seats[2].role == wall::SeatRole::ai && rp.seats[2].uid == 452);
    CHECK(rp.seats[3].role == wall::SeatRole::ai && rp.seats[3].uid == 453);

    // First AI cannot have a dedicated unix_slug, second AI cannot claim admin.
    auto bad_admin = specs;
    bad_admin[0].unix_slug = "rowan";
    CHECK(has_code(plan_roster(bad_admin).refusals, "admin_unix_slug"));

    auto two_admin = specs;
    two_admin[1].explicit_admin = true;
    CHECK(has_code(plan_roster(two_admin).refusals, "multiple_admin_seats"));

    // Cross-owner directory overlap and owner-name collision refused.
    auto overlap = specs;
    overlap[3].home_dir = "/Users/Shared/emma/sub";
    CHECK(has_code(plan_roster(overlap).refusals, "shared_ai_dir"));

    auto priv_grp = specs;
    priv_grp[1].extra_groups = {"docker"};
    CHECK(has_code(plan_roster(priv_grp).refusals, "privileged_group"));

    // A seat name that folds onto an earlier seat's (case, or a trailing dot) is that seat: it alone is left out,
    // named; the roster stays ok and every other seat, the admin first, is planned.
    auto folded = specs;
    folded.push_back({"Emma", "emma2", "glenn", 501, "staff", "/Users/person", "/Users/Shared/emma2", "/tmp/emma2", {}, 0, {}, false, wall::TargetOS::macos});
    folded.push_back({"stella.", "stella2", "glenn", 501, "staff", "/Users/person", "/Users/Shared/stella2", "/tmp/stella2", {}, 0, {}, false, wall::TargetOS::macos});
    folded.push_back({"ROWAN", "rowan2", "glenn", 501, "staff", "/Users/person", "/Users/Shared/rowan2", "/tmp/rowan2", {}, 0, {}, false, wall::TargetOS::macos});
    const RosterPlan fp = plan_roster(folded);
    CHECK(fp.ok());
    CHECK(fp.seats.size() == 4 && fp.seats[0].role == wall::SeatRole::admin);
    CHECK(fp.dropped.size() == 3 && has_code(fp.dropped, "case_folded_ai"));
    bool named = false;
    for (const auto& d : fp.dropped) named = named || d.detail.find("'Emma' left out: its name is seat 'emma'") != std::string::npos;
    CHECK(named);
    CHECK(plan_roster(specs).dropped.empty());
    CHECK(fold_seat_name("RoWaN. ") == "rowan" && fold_seat_name("\xC3\x89mile") == "\xC3\x89mile");
}

void test_helper_verbs_and_sudoers() {
    std::printf("-- narrow helper verbs & sudoers rules\n");
    const std::string root = runtime_root("glenn", true);
    CHECK(root == "/Users/Shared/nexus-glenn");
    CHECK(runtime_root("glenn", false) == "/var/lib/nexus-glenn");
    CHECK(runtime_root("root", true).empty());

    const auto argv = sudo_launch_argv(root, "emma");
    CHECK(argv.size() == 11);
    CHECK(argv[0] == "/usr/bin/sudo" && argv[1] == "-n" && argv[5] == "emma");

    const std::vector<std::string> owners{"glenn"};
    const ParsedHelperCall p1 = parse_helper_argv({root + "/bin/nexus", "server", "ai-launch", "emma"}, owners);
    CHECK(p1.ok && p1.verb == HelperVerb::ai_launch && p1.slug == "emma");
    const ParsedHelperCall p2 = parse_helper_argv({root + "/bin/nexus", "user-add", "stella"}, owners);
    CHECK(p2.ok && p2.verb == HelperVerb::user_add && p2.slug == "stella");

    CHECK(!parse_helper_argv({"nexus", "user-add", "emma"}, owners).ok);
    CHECK(!parse_helper_argv({root + "/bin/nexus", "server", "ai-launch", "-o"}, owners).ok);
    CHECK(!parse_helper_argv({root + "/bin/nexus", "server", "ai-launch", "root"}, owners).ok);
    CHECK(!parse_helper_argv({root + "/bin/nexus", "server", "bash", "emma"}, owners).ok);
    CHECK(!parse_helper_argv({root + "/bin/nexus", "server", "ai-launch", "emma", "--extra"}, owners).ok);
    // The owner login, as config names it, is never a helper slug; with no owner from config every call is refused.
    CHECK(!parse_helper_argv({root + "/bin/nexus", "server", "ai-launch", "glenn"}, owners).ok);
    CHECK(!parse_helper_argv({root + "/bin/nexus", "server", "ai-launch", "emma"}, {}).ok);
    CHECK(!parse_helper_argv({root + "/bin/nexus", "server", "ai-launch", "emma"}, {""}).ok);

    const std::string sud = sudoers_text("glenn", root, {"stella", "emma"});
    CHECK(sud.find("env_reset, closefrom_override, !use_pty, !log_output, !lecture") != std::string::npos);
    CHECK(sud.find("glenn ALL = (emma) NOPASSWD: /Users/Shared/nexus-glenn/bin/nexus server ai-launch emma") !=
          std::string::npos);
    CHECK(sud.find("SETENV") == std::string::npos);
    CHECK(sudoers_text("glenn", root, {"glenn"}).empty());

    std::vector<std::string> dropped;
    const auto kept = allowed_launch_env(
        {"NEXUS_WALL_DENY=1", "LANG=C.UTF-8", "SSH_AUTH_SOCK=/tmp/agent", "DYLD_INSERT_LIBRARIES=/evil.dylib"},
        &dropped);
    CHECK(kept.size() == 2 && dropped.size() == 2);
}

void test_ensure_user_plans_and_execution() {
    std::printf("-- ensure_user macOS dscl/sysadminctl & Linux useradd plans + refusals\n");
    RecordingBackend os;
    MockFsOps fs;

    EnsureUserSpec mac_spec;
    mac_spec.role = wall::SeatRole::ai;
    mac_spec.slug = "emma";
    mac_spec.uid = 453;
    mac_spec.gid = 453;
    mac_spec.owner_user = "glenn";
    mac_spec.owner_uid = 501;
    mac_spec.owner_home = "/Users/person";
    mac_spec.owner_names = {"glenn", "patrick"};
    mac_spec.home_dir = "/Users/Shared/nexus-ais/emma";
    mac_spec.tmp_dir = "/tmp/nexus-ais/emma";
    mac_spec.os = wall::TargetOS::macos;

    EnsureUserPlan mac_plan = plan_ensure_user(mac_spec, os, fs);
    CHECK(mac_plan.ok());
    CHECK(has_cmd_token(mac_plan.os_commands, "/usr/bin/dscl"));
    CHECK(has_cmd_token(mac_plan.os_commands, "IsHidden"));
    CHECK(has_cmd_token(mac_plan.os_commands, "/usr/bin/false"));
    CHECK(has_cmd_token(mac_plan.os_commands, "450"));
    CHECK(mac_plan.acl_commands.size() >= 4);
    CHECK(mac_plan.acl_commands[0][0] == "/bin/chmod" && mac_plan.acl_commands[1][0] == "/usr/sbin/chown");  // ACL before chown

    auto mac_sys = mac_spec;
    mac_sys.use_sysadminctl = true;
    CHECK(has_cmd_token(plan_ensure_user(mac_sys, os, fs).os_commands, "/usr/sbin/sysadminctl"));

    // Linux useradd plan
    auto lin_spec = mac_spec;
    lin_spec.os = wall::TargetOS::linux_os;
    EnsureUserPlan lin_plan = plan_ensure_user(lin_spec, os, fs);
    CHECK(lin_plan.ok());
    CHECK(has_cmd_token(lin_plan.os_commands, "/usr/sbin/useradd"));
    CHECK(has_cmd_token(lin_plan.os_commands, "/usr/sbin/nologin"));
    CHECK(has_cmd_token(lin_plan.os_commands, "/usr/bin/passwd"));
    CHECK(lin_plan.acl_commands[0][0] == "/usr/bin/setfacl");

    // Refusals: admin role, privileged UID, UID < 400, owner UID, sudo/docker group, symlink home, existing root user
    auto bad_admin = mac_spec;
    bad_admin.role = wall::SeatRole::admin;
    CHECK(has_code(plan_ensure_user(bad_admin, os, fs).refusals, "admin_no_create"));

    auto bad_root_uid = mac_spec;
    bad_root_uid.uid = 0; bad_root_uid.gid = 0;
    CHECK(has_code(plan_ensure_user(bad_root_uid, os, fs).refusals, "unsafe_uid"));

    auto bad_uid0 = mac_spec;
    bad_uid0.uid = 100; bad_uid0.gid = 100;
    CHECK(has_code(plan_ensure_user(bad_uid0, os, fs).refusals, "unsafe_uid"));

    auto bad_owner_uid = mac_spec;
    bad_owner_uid.uid = 501; bad_owner_uid.gid = 501; bad_owner_uid.os = wall::TargetOS::linux_os;
    CHECK(has_code(plan_ensure_user(bad_owner_uid, os, fs).refusals, "unsafe_uid"));

    auto bad_grp = mac_spec;
    bad_grp.extra_groups = {"sudo"};
    CHECK(has_code(plan_ensure_user(bad_grp, os, fs).refusals, "sudoer_group"));

    MockFsOps sym_fs;
    sym_fs.stats[mac_spec.home_dir] = FsStat{true, false, true, false, 501, 501, 0777};
    CHECK(has_code(plan_ensure_user(mac_spec, os, sym_fs).refusals, "symlink_home"));

    RecordingBackend bad_existing = os;
    bad_existing.users["emma"] = UserRecord{true, "emma", 453, 453, mac_spec.home_dir, "/bin/false", {"nexus-ai", "wheel"}};
    CHECK(has_code(plan_ensure_user(mac_spec, bad_existing, fs).refusals, "existing_user_privileged_group"));

    EnsureUserResult res = ensure_user(mac_spec, os, fs);
    CHECK(res.ok && !os.ran_commands.empty());
    CHECK(fs.lstat_path(mac_spec.home_dir).uid == 453 && fs.lstat_path(mac_spec.home_dir).mode == 0700);
}

void test_real_posix_nofollow_0700(const std::string& base) {
    std::printf("-- real PosixFsOps O_NOFOLLOW + 0700 directory enforcement on temp tree\n");
    std::unique_ptr<FsOps> fs_real = make_posix_fs_ops();
    const std::string real_dir = base + "/emma_real_home";
    const std::string target = base + "/outside_target";
    const std::string link_dir = base + "/symlink_home";
    fs::create_directories(target);
#if !defined(_WIN32)
    CHECK(::symlink(target.c_str(), link_dir.c_str()) == 0);
    const std::uint32_t self_uid = static_cast<std::uint32_t>(::getuid());
    const std::uint32_t self_gid = static_cast<std::uint32_t>(::getgid());

    const FsStat link_st = fs_real->lstat_path(link_dir);
    CHECK(link_st.exists && link_st.is_symlink);
    Status sym_st = fs_real->ensure_dir_0700(link_dir, self_uid, self_gid, false, self_uid);
    CHECK(!sym_st.ok && sym_st.code == "symlink_refused");

    Status ok_st = fs_real->ensure_dir_0700(real_dir, self_uid, self_gid, false, self_uid);
    CHECK(ok_st.ok);
    const FsStat d_st = fs_real->lstat_path(real_dir);
    CHECK(d_st.exists && d_st.is_dir && !d_st.is_symlink && (d_st.mode & 0777) == 0700);

    // Widen to 0755 and verify PosixFsOps tightens back to 0700 via O_NOFOLLOW fd.
    CHECK(::chmod(real_dir.c_str(), 0755) == 0);
    CHECK((fs_real->lstat_path(real_dir).mode & 077) != 0);
    CHECK(fs_real->ensure_dir_0700(real_dir, self_uid, self_gid, false, self_uid).ok);
    CHECK((fs_real->lstat_path(real_dir).mode & 0777) == 0700);
#endif
}

void test_drop_sequence_and_wall_launch(const std::string& base) {
    std::printf("-- setgroups -> setgid -> setuid -> verify_setuid0_fails & A5 wall launch integration\n");
    RecordingPrivOps priv;
    std::vector<std::string> audit;
    CHECK(drop_privileges_forever(453, 453, {453, 450}, priv, &audit).ok);
    CHECK(priv.calls.size() == 4);
    CHECK(priv.calls[0] == "setgroups:[453,450]");
    CHECK(priv.calls[1] == "setgid:453");
    CHECK(priv.calls[2] == "setuid:453");
    CHECK(priv.calls[3] == "verify_setuid0_fails:453");
    CHECK(!audit.empty());

    // Refuse invalid drop targets or privileged sup GIDs without calling setgroups.
    RecordingPrivOps priv_bad;
    CHECK(!drop_privileges_forever(0, 453, {453, 450}, priv_bad).ok && priv_bad.calls.empty());
    CHECK(!drop_privileges_forever(453, 453, {453, 0}, priv_bad).ok && priv_bad.calls.empty());

    // Abort on EPERM in setgroups BEFORE setgid or setuid.
    RecordingPrivOps priv_sg_fail;
    priv_sg_fail.fail_setgroups = true;
    CHECK(!drop_privileges_forever(453, 453, {453, 450}, priv_sg_fail).ok);
    CHECK(priv_sg_fail.calls.size() == 1);

    // Full launch_as -> app/wall::WallPolicySpec integration.
    RecordingBackend os;
    os.groups[kSharedGroup] = GroupRecord{true, kSharedGroup, kSharedGroupGid, {"glenn", "emma"}};
    os.users["emma"] = UserRecord{true, "emma", 453, 453, base + "/emma_h", "/usr/bin/false", {"nexus-ai"}};
    os.users["stella"] = UserRecord{true, "stella", 451, 451, base + "/stella_h", "/usr/bin/false", {"nexus-ai"}};

    MockFsOps fs;
    const std::string emma_h = base + "/emma_h";
    const std::string emma_t = base + "/emma_t";
    const std::string pat_h = base + "/pat_h";
    fs::create_directories(emma_h);
    fs::create_directories(emma_t);
    fs::create_directories(pat_h);
    fs::create_directories(base + "/stella_h");
    fs::create_directories(base + "/owner_glenn");
    fs.stats[emma_h] = FsStat{true, true, false, false, 453, 453, 0700};
    fs.stats[emma_t] = FsStat{true, true, false, false, 453, 453, 0700};
    fs.stats[pat_h] = FsStat{true, true, false, false, 452, 452, 0700};

    wall::HostCapabilities host;
    host.os = wall::TargetOS::linux_os;
    host.arch = wall::CpuArch::x86_64;
    host.landlock_available = true;
    host.landlock_abi = 8;
    host.seccomp_available = true;

    LaunchAsSpec spec;
    spec.role = wall::SeatRole::ai;
    spec.ai_name = "emma";
    spec.slug = "emma";
    spec.owner_user = "glenn";
    spec.owner_uid = 501;
    spec.owner_home = base + "/owner_glenn";
    spec.owner_names = {"glenn", "patrick"};
    spec.home_dir = emma_h;
    spec.tmp_dir = emma_t;
    spec.sibling_homes = {base + "/stella_h", pat_h};
    spec.extra_read_dirs = {base + "/sdk"};
    spec.argv = {base + "/sdk/tool"};
    spec.env = {"LANG=C", "SSH_AUTH_SOCK=/tmp/sock"};
    spec.net_deny = true;
    spec.no_ssh = true;
    spec.os = wall::TargetOS::linux_os;

    // 1) Refuses if home directory mode is 0755 (sharedhomeread).
    fs.stats[emma_h].mode = 0755;
    RecordingPrivOps priv_run;
    CapturingExecutor exec;
    LaunchExecution bad_mode = launch_as(spec, host, os, fs, priv_run, exec);
    CHECK(!bad_mode.ok && has_code(bad_mode.refusals, "wide_mode_home") && !exec.invoked && priv_run.calls.empty());
    fs.stats[emma_h].mode = 0700;

    // 2) Refuses non-admin trying launch_as_owner or admin_unwalled.
    auto bad_owner = spec;
    bad_owner.launch_as_owner = true;
    CHECK(has_code(plan_launch_as(bad_owner, host, os, fs).refusals, "non_admin_as_owner"));
    auto bad_unwalled = spec;
    bad_unwalled.admin_unwalled = true;
    CHECK(has_code(plan_launch_as(bad_unwalled, host, os, fs).refusals, "non_admin_unwalled"));

    // 3) Refuses secret literal in env before drop via A5 EnvArgvGuard.
    auto bad_secret = spec;
    bad_secret.env.push_back("LEAK=sk-ant-api03-12345678901234567890");
    CHECK(!launch_as(bad_secret, host, os, fs, priv_run, exec).ok && !exec.invoked && priv_run.calls.empty());

    // 4) Refuses if setuid(0) unexpectedly succeeds (regainroot) BEFORE entering wall.
    RecordingPrivOps priv_regain;
    priv_regain.allow_regain_root_bug = true;
    LaunchExecution bad_regain = launch_as(spec, host, os, fs, priv_regain, exec);
    CHECK(!bad_regain.ok && !exec.invoked);

    // 5) Clean non-admin AI launch drops privileges irreversibly then enters A5 wall.
    RecordingPrivOps priv_ok;
    CapturingExecutor exec_ok;
    LaunchExecution good = launch_as(spec, host, os, fs, priv_ok, exec_ok);
    CHECK(good.ok && good.dropped && good.wall_entered && exec_ok.invoked);
    CHECK(exec_ok.seen_uid == 453 && exec_ok.seen_gid == 453);
    CHECK(exec_ok.seen_spec.role == wall::SeatRole::ai && !exec_ok.seen_spec.admin_unwalled);
    CHECK(exec_ok.seen_plan.ok() && exec_ok.seen_plan.ssh_env_stripped);
    CHECK(std::find(exec_ok.seen_spec.sibling_homes.begin(), exec_ok.seen_spec.sibling_homes.end(), pat_h) !=
          exec_ok.seen_spec.sibling_homes.end());

    // 6) Admin AI launches as host owner with explicit audit events.
    LaunchAsSpec adm = spec;
    adm.role = wall::SeatRole::admin;
    adm.ai_name = "rowan";
    adm.slug = "glenn";
    adm.launch_as_owner = true;
    adm.admin_unwalled = true;
    RecordingPrivOps priv_adm;
    CapturingExecutor exec_adm;
    LaunchExecution adm_res = launch_as(adm, host, os, fs, priv_adm, exec_adm);
    CHECK(adm_res.ok && !adm_res.dropped && exec_adm.invoked && exec_adm.seen_uid == 501);
    CHECK(std::find_if(adm_res.audit_events.begin(), adm_res.audit_events.end(),
                       [](const std::string& e) { return e.find("admin_seat_as_owner") != std::string::npos; }) !=
          adm_res.audit_events.end());
}

}  // namespace

// Owner and AI names come from config only. A made-up owner and made-up AIs (and the names the users code once
// hard-coded, now plain AI names) plan the same way: UIDs in roster order unless config requests one, and the
// configured owner logins, never a built-in list, are refused as AI slugs.
void test_roster_owner_and_names_from_config() {
    std::printf("-- owner and AI names from config, none built in\n");
    std::vector<SeatSpec> specs{
        {"lark", "", "quill", 601, "staff", "/home/quill", "/srv/nexus/lark", "/tmp/lark", {}, 0, {}, true, wall::TargetOS::linux_os},
        {"wren", "wren", "quill", 601, "staff", "/home/quill", "/srv/nexus/wren", "/tmp/wren", {}, 0, {}, false, wall::TargetOS::linux_os},
        {"stella", "stella", "quill", 601, "staff", "/home/quill", "/srv/nexus/stella", "/tmp/stella", {}, 470, {}, false, wall::TargetOS::linux_os},
        {"glenn", "glenn", "quill", 601, "staff", "/home/quill", "/srv/nexus/glenn", "/tmp/glenn", {}, 0, {}, false, wall::TargetOS::linux_os},
        {"tern", "tern", "harbor", 602, "staff", "/home/harbor", "/srv/nexus/tern", "/tmp/tern", {}, 0, {}, false, wall::TargetOS::linux_os},
    };
    RosterPlan rp = plan_roster(specs);
    CHECK(rp.ok());
    CHECK(rp.seats.size() == 5);
    CHECK(rp.seats[0].role == wall::SeatRole::admin && rp.seats[0].uid == 601 && rp.seats[0].unix_slug == "quill");
    CHECK(rp.seats[1].unix_slug == "wren" && rp.seats[1].uid == 451);
    CHECK(rp.seats[2].unix_slug == "stella" && rp.seats[2].uid == 470);  // config's requested_uid, not a built-in one
    CHECK(rp.seats[3].unix_slug == "glenn" && rp.seats[3].uid == 452);
    CHECK(rp.seats[4].unix_slug == "tern" && rp.seats[4].uid == 453 && rp.seats[4].owner_user == "harbor");

    // Either configured owner's login is refused as an AI slug.
    auto owner_slug = specs;
    owner_slug[1].unix_slug = "harbor";
    CHECK(has_code(plan_roster(owner_slug).refusals, "invalid_slug"));
    owner_slug = specs;
    owner_slug[4].unix_slug = "quill";
    CHECK(has_code(plan_roster(owner_slug).refusals, "invalid_slug"));
}

int main() {
    std::error_code ec;
    const ScopedUniqueTempDir base_guard("nexus_app_users_test");
    const std::string base = base_guard.path.string();
    fs::create_directories(base + "/sdk", ec);
#if !defined(_WIN32)
    ::chmod(base.c_str(), 0755);  // under any umask: an AI home's ancestors are writable by their owner alone
    if (std::FILE* tf = std::fopen((base + "/sdk/tool").c_str(), "wb")) {
        std::fputs("#!/bin/sh\necho ok\n", tf);
        std::fclose(tf);
        ::chmod((base + "/sdk/tool").c_str(), 0700);
    }
#endif

    test_slug_and_uid_matrix();
    test_roster_and_shared_machine_isolation();
    test_roster_owner_and_names_from_config();
    test_helper_verbs_and_sudoers();
    test_ensure_user_plans_and_execution();
    test_real_posix_nofollow_0700(base);
    test_drop_sequence_and_wall_launch(base);

    fs::remove_all(base, ec);
    {
        SeatSpec s0;
        s0.ai_name = "rowan";
        s0.owner_user = "glenn";
        s0.owner_uid = 501;
        s0.owner_home = "/Users/person";
        s0.home_dir = "/Volumes/nova/ai/rowan";
        s0.tmp_dir = "/Volumes/nova/tmp/rowan";

        SeatSpec s1;
        s1.ai_name = "emma";
        s1.unix_slug = "emma";
        s1.owner_user = "glenn";
        s1.owner_uid = 501;
        s1.owner_home = "/Users/person";
        s1.home_dir = "/Volumes/nova/ai/emma";
        s1.tmp_dir = "/Volumes/nova/tmp/emma";

        const RosterPlan rp = plan_roster({s0, s1});
        CHECK(rp.ok());

        SeatCapabilityGate gate;
        CHECK(!gate.configure(rp, {{"emma", "jobs.unwalled"}}).ok);
        CHECK(!gate.configure(rp, {{"unknown", "bus.send"}}).ok);
        CHECK(gate.configure(rp, {{"emma", "bus.send"}, {"emma", "ssh.run"}}).ok);
        CHECK(gate.granted("rowan", "admin"));
        CHECK(gate.granted("rowan", "jobs.unwalled"));
        CHECK(gate.granted("emma", "bus.send"));
        CHECK(!gate.granted("emma", "admin"));
        CHECK(!gate.granted("emma", "jobs.unwalled"));
        CHECK(!gate.granted("stranger", "bus.send"));

        std::string nul_bin("/usr/local/bin/nexus");
        nul_bin.push_back('\0');
        CHECK(!parse_helper_argv({nul_bin, "user-add", "emma"}, {"owner-one"}).ok);
    }
    // F4-F6 Slice 2 audit regression suite:
    // - Zero '-R' flags in plan.acl_commands (no recursive pathname chown/chmod/setfacl)
    // - PosixFsOps::secure_tree_0700 walks via openat(O_NOFOLLOW | O_DIRECTORY) and refuses symlinks inside tree
    // - PosixFsOps::path_reachable_by enforces real POSIX mode/ACL bits (0700 owned by current user blocks stranger)
    {
        RecordingBackend os_chk;
        os_chk.users["glenn"] = {true, "glenn", 501, 20, "/Users/person", "/bin/zsh", {"staff"}};
        MockFsOps fs_chk;
        EnsureUserSpec sp;
        sp.slug = "emma";
        sp.uid = 451;
        sp.gid = 451;
        sp.owner_user = "glenn";
        sp.owner_uid = 501;
        sp.home_dir = "/Users/Shared/nexus-ais/emma";
        sp.tmp_dir = "/tmp/nexus-ais/emma";
        sp.os = wall::TargetOS::macos;
        const auto pl = plan_ensure_user(sp, os_chk, fs_chk);
        CHECK(pl.ok());
        for (const auto& cmd : pl.acl_commands) {
            for (const auto& tok : cmd) {
                CHECK(tok != "-R");
            }
        }
#if !defined(_WIN32)
        auto real_fs = make_posix_fs_ops();
        const std::string troot = "/tmp/nexus-users-f4-" + std::to_string(static_cast<long>(::getpid()));
        std::filesystem::remove_all(troot);
        std::filesystem::create_directories(troot + "/sub");
        ::chmod(troot.c_str(), 0700);
        ::chmod((troot + "/sub").c_str(), 0755);
        const auto cur_u = static_cast<std::uint32_t>(::getuid());
        const auto cur_g = static_cast<std::uint32_t>(::getgid());
        CHECK(real_fs->secure_tree_0700(troot, cur_u, cur_g, true, cur_u).ok);
        struct stat sub_st {};
        CHECK(::lstat((troot + "/sub").c_str(), &sub_st) == 0 && (sub_st.st_mode & 077) == 0);

        // Plant a symlink inside troot/sub -> /etc and prove secure_tree_0700 refuses with symlink_refused!
        CHECK(::symlink("/etc", (troot + "/sub/escape").c_str()) == 0);
        const Status sym_st = real_fs->secure_tree_0700(troot, cur_u, cur_g, true, cur_u);
        CHECK(!sym_st.ok && sym_st.code == "symlink_refused");

        // path_reachable_by: troot is 0700 owned by cur_u -> unreachable by nonexistent/other user "nobody_nonexistent_xyz"!
        CHECK(!real_fs->path_reachable_by(troot + "/sub", "nobody_nonexistent_xyz", {}));
        ::chmod(troot.c_str(), 0755);
        ::chmod((troot + "/sub").c_str(), 0755);
        CHECK(real_fs->path_reachable_by(troot + "/sub", "nobody_nonexistent_xyz", {}));
        std::filesystem::remove_all(troot);
#endif
    }
    // Audit r1 (identity): a directory another AI made after the plan is refused, not handed over.
    {
        MockFsOps race_fs;
        RaceBackend race_os;
        race_os.fs = &race_fs;
        race_os.plant_path = "/tmp/nexus-race-emma";
        race_os.plant_uid = 452;  // johnny's UID, a different AI
        race_os.chown_uid = 453;
        EnsureUserSpec sp;
        sp.slug = "emma";
        sp.uid = 453;
        sp.gid = 453;
        sp.owner_user = "glenn";
        sp.owner_uid = 501;
        sp.home_dir = "/Users/Shared/nexus-ais/emma";
        sp.tmp_dir = "/tmp/nexus-race-emma";
        sp.os = wall::TargetOS::macos;
        const EnsureUserResult rr = ensure_user(sp, race_os, race_fs);
        CHECK(!rr.ok);
        CHECK(has_code(rr.plan.refusals, "foreign_owner"));
    }
#if !defined(_WIN32)
    // Audit r1 (identity): an ancestor an AI could change (a symlink that is not root's, or a directory writable by
    // others without the sticky bit) is refused before anything is made or chowned under it.
    {
        auto real_fs = make_posix_fs_ops();
        const std::string troot = (fs::temp_directory_path() / ("nexus-users-anc-" + std::to_string(static_cast<long>(::getpid())))).string();
        std::filesystem::remove_all(troot);
        std::filesystem::create_directories(troot + "/victim");
        std::filesystem::create_directories(troot + "/open");
        ::chmod(troot.c_str(), 0755);
        ::chmod((troot + "/victim").c_str(), 0755);
        ::chmod((troot + "/open").c_str(), 0777);  // writable by every AI, not sticky
        const auto cur_u = static_cast<std::uint32_t>(::getuid());
        const auto cur_g = static_cast<std::uint32_t>(::getgid());
        CHECK(::symlink((troot + "/victim").c_str(), (troot + "/swapped").c_str()) == 0);
        const Status via_link = real_fs->ensure_dir_0700(troot + "/swapped/home", cur_u, cur_g, true, cur_u);
        CHECK_DETAIL(!via_link.ok && via_link.code == "untrusted_ancestor", via_link.code + ": " + via_link.message);
        CHECK(!fs::exists(troot + "/victim/home"));
        const Status via_tree = real_fs->secure_tree_0700(troot + "/swapped/home", cur_u, cur_g, true, cur_u);
        CHECK(!via_tree.ok && via_tree.code == "untrusted_ancestor");
        const Status via_open = real_fs->ensure_dir_0700(troot + "/open/home", cur_u, cur_g, true, cur_u);
        CHECK(!via_open.ok && via_open.code == "untrusted_ancestor");
        ::chmod((troot + "/open").c_str(), 01777);  // sticky: others cannot replace what is there
        CHECK(real_fs->ensure_dir_0700(troot + "/open/home", cur_u, cur_g, true, cur_u).ok);
        CHECK(real_fs->ensure_dir_0700(troot + "/victim/home", cur_u, cur_g, true, cur_u).ok);
        std::filesystem::remove_all(troot);
    }
#endif
    return wall_check::finish("app_users_test");
}
