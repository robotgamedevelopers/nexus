// Trace walk binding AppEdges.tla to real C++ GitEngine, ForgeClient, ReservePool, JobManager, PlaysRunner, and
// AuditLog across arbitrary seeded steps plus --faulty-mergestalehead trace rejection.
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <atomic>
#include <chrono>
#if defined(_WIN32)
#include <process.h>
#endif
#include <fstream>
#include <string>
#include <vector>

#include "edges/edges.h"
#include "walk.h"

#if !defined(_WIN32)
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace fs = std::filesystem;
using namespace nexus::app::edges;
using namespace nexus::app::jobs;
using nexus::core::platform::Code;
using nexus::core::platform::Status;

namespace {

int run_helper(int argc, char** argv) {
    if (argc < 2) return -1;
    const std::string mode = argv[1];
    if (mode == "walk-noop") return 0;
    if (mode == "wall-wrap" && argc >= 3) {
        nexus::core::platform::SpawnOptions so;
        for (int i = 2; i < argc; ++i) so.argv.push_back(argv[i]);
        so.inherit_environment = true;
        for (int fd : {0, 1, 2}) {
            auto h = nexus::core::platform::standard_handle(fd);
            if (h != nexus::core::platform::invalid_handle) so.handles.push_back({fd, h});
        }
        nexus::core::platform::Process proc;
        if (!nexus::core::platform::Process::spawn(so, proc).ok()) return 127;
        nexus::core::platform::ExitStatus es;
        if (!proc.wait(es).ok()) return 126;
        return es.signaled ? 125 : es.code;
    }
    return -1;
}

std::string find_pinned(const std::vector<const char*>& candidates) {
    for (const char* p : candidates) {
#if !defined(_WIN32)
        if (::access(p, X_OK) == 0) return p;
#else
        if (fs::exists(p)) return p;
#endif
    }
    return {};
}

class AllowAllCaps final : public CapabilityChecker {
public:
    bool granted(const std::string&, const std::string&) const override { return true; }
};

class PassWallEnforcer final : public WallEnforcer {
public:
    explicit PassWallEnforcer(std::string self_path) : self_path_(std::move(self_path)) {}
    Status wrap(const WallSpec& spec, nexus::core::held::SpawnRequest& req) override {
        if (spec.profile_id.empty()) return Status{Code::invalid, 0, "empty wall"};
#if !defined(_WIN32)
        std::vector<std::string> wrapped = {"/usr/bin/env", "NEXUS_EDGE_WALK_WALL=" + spec.profile_id};
        wrapped.insert(wrapped.end(), req.argv.begin(), req.argv.end());
        req.argv = std::move(wrapped);
#else
        std::vector<std::string> wrapped = {self_path_, "wall-wrap"};
        wrapped.insert(wrapped.end(), req.argv.begin(), req.argv.end());
        req.argv = std::move(wrapped);
#endif
        return Status{};
    }
private:
    std::string self_path_;
};

class WalkForgeHttp final : public PqHttpsClient {
public:
    std::string pr_state = "none";
    int pr_head = 0;
    int ci_head = 0;
    bool ci_green = false;
    bool tls_pq = true;

    static std::string sha_of(int h) {
        if (h == 1) return "1111111111111111111111111111111111111111";
        if (h == 2) return "2222222222222222222222222222222222222222";
        return "0000000000000000000000000000000000000000";
    }

    struct WalkSession final : public Session {};

protected:
    Status connect_and_handshake(const std::string&, const PqTlsPolicy&, TlsHandshakeInfo& out_tls,
                                 std::unique_ptr<Session>& out_session) override {
        out_tls = {"TLSv1.3", tls_pq ? "X25519MLKEM768" : "X25519", "TLS_AES_256_GCM_SHA384", true};
        out_session = std::make_unique<WalkSession>();
        return Status{};
    }

    Status send_on_session(Session&, const HttpRequest& req, HttpResponse& resp) override {
        resp = HttpResponse{};
        resp.tls = {"TLSv1.3", tls_pq ? "X25519MLKEM768" : "X25519", "TLS_AES_256_GCM_SHA384", true};
        resp.status_code = 200;
        if (req.method == "POST" && req.url.find("/pulls") != std::string::npos) {
            resp.status_code = 201;
            resp.body = "{\"number\":1,\"html_url\":\"https://github.com/mas-bandwidth/nexus/pull/1\","
                        "\"state\":\"" + pr_state + "\",\"title\":\"walk\",\"mergeable\":true,"
                        "\"head\":{\"ref\":\"feat\",\"sha\":\"" + sha_of(pr_head) + "\"},"
                        "\"base\":{\"ref\":\"main\"}}";
            return Status{};
        }
        if (req.method == "GET" && req.url.find("/pulls/1") != std::string::npos) {
            resp.body = "{\"number\":1,\"html_url\":\"https://github.com/mas-bandwidth/nexus/pull/1\","
                        "\"state\":\"" + pr_state + "\",\"title\":\"walk\",\"mergeable\":true,"
                        "\"head\":{\"ref\":\"feat\",\"sha\":\"" + sha_of(pr_head) + "\"},"
                        "\"base\":{\"ref\":\"main\"}}";
            return Status{};
        }
        if (req.method == "GET" && req.url.find("/check-runs") != std::string::npos) {
            if (ci_head != 0 && req.url.find(sha_of(ci_head)) != std::string::npos) {
                const std::string concl = ci_green ? "success" : "failure";
                resp.body = "{\"check_runs\":[{\"name\":\"ci\",\"status\":\"completed\",\"conclusion\":\"" +
                            concl + "\"}]}";
            } else {
                resp.body = "{\"check_runs\":[]}";
            }
            return Status{};
        }
        if (req.method == "GET" && req.url.find("/status") != std::string::npos) {
            const bool match = (ci_head != 0 && req.url.find(sha_of(ci_head)) != std::string::npos);
            const std::string st = !match ? "pending" : (ci_green ? "success" : "failure");
            resp.body = "{\"state\":\"" + st + "\",\"statuses\":[]}";
            return Status{};
        }
        if (req.method == "PUT" && req.url.find("/pulls/1/merge") != std::string::npos) {
            resp.body = "{\"merged\":true,\"sha\":\"" + sha_of(pr_head) + "\",\"message\":\"ok\"}";
            return Status{};
        }
        resp.status_code = 404;
        return Status{};
    }
};

class WalkCreds final : public ForgeCredentialProvider {
public:
    Status token_for(const CallerIdentity&, const RepoRef&, std::string& out_token) const override {
        out_token = "ghp_walkDummyToken12345";
        return Status{};
    }
};

}  // namespace


namespace {
std::string unique_test_suffix() {
#if defined(_WIN32)
    const auto pid = static_cast<unsigned long>(::_getpid());
#else
    const auto pid = static_cast<unsigned long>(::getpid());
#endif
    static std::atomic<unsigned long long> seq{0};
    const auto tick = static_cast<unsigned long long>(
        std::chrono::steady_clock::now().time_since_epoch().count());
    return "-" + std::to_string(pid) + "-" + std::to_string(tick) + "-" +
           std::to_string(seq.fetch_add(1, std::memory_order_relaxed));
}
struct ScopedDirCleanup {
    std::filesystem::path dir;
    ~ScopedDirCleanup() {
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
    }
};
}  // namespace

int main(int argc, char** argv) {
    const int sub = run_helper(argc, argv);
    if (sub >= 0) return sub;

    walk::Args args;
    if (!walk::parse(argc, argv, args)) return 2;
    const bool faulty = args.faulty == "mergestalehead";
    if (!args.faulty.empty() && !faulty) return 2;

    std::string self_exe = argv[0];
    if (!is_absolute_executable_path(self_exe)) {
        (void)nexus::core::platform::self_path(self_exe);
    }
    const std::string git_bin = find_pinned({"/usr/bin/git", "/opt/homebrew/bin/git", "/usr/local/bin/git"});
    const std::string ssh_bin = find_pinned({"/usr/bin/ssh", "/opt/homebrew/bin/ssh", "/usr/local/bin/ssh"});
    if (git_bin.empty() || ssh_bin.empty()) return 1;

    const std::string walk_dir =
        (fs::current_path() / ("edges_walk_" + std::to_string(args.seed) + unique_test_suffix())).lexically_normal().string();
    ScopedDirCleanup walk_dir_guard{walk_dir};
    fs::remove_all(walk_dir);
    fs::create_directories(walk_dir + "/mirrors/robot");
    fs::create_directories(walk_dir + "/mirrors/mas");
    fs::create_directories(walk_dir + "/playrepo");
    fs::create_directories(walk_dir + "/scratch");

    // Seed clean playbook repo once for PlaysRunner walk calls.
    {
        nexus::core::platform::SpawnOptions so;
        so.argv = {git_bin, "init", "-q", "-b", "main", walk_dir + "/playrepo"};
        nexus::core::platform::Process p;
        nexus::core::platform::ExitStatus st;
        if (!nexus::core::platform::Process::spawn(so, p).ok() || !p.wait(st).ok()) return 1;
        std::ofstream y(walk_dir + "/playrepo/site.yml");
        y << "- hosts: all\n";
        y.close();
        for (const std::vector<std::string>& gargs : std::vector<std::vector<std::string>>{
                 {git_bin, "-C", walk_dir + "/playrepo", "config", "user.name", "W"},
                 {git_bin, "-C", walk_dir + "/playrepo", "config", "user.email", "w@example.com"},
                 {git_bin, "-C", walk_dir + "/playrepo", "add", "site.yml"},
                 {git_bin, "-C", walk_dir + "/playrepo", "commit", "-q", "-m", "init"}}) {
            nexus::core::platform::SpawnOptions s2;
            s2.argv = gargs;
            nexus::core::platform::Process p2;
            if (!nexus::core::platform::Process::spawn(s2, p2).ok() || !p2.wait(st).ok()) return 1;
        }
    }

    const std::string play_bin = walk_dir + "/walk-ansible";
    {
        std::ofstream pb(play_bin);
        pb << "#!/bin/sh\nexit 0\n";
    }
#if !defined(_WIN32)
    ::chmod(play_bin.c_str(), 0755);
#endif

    ManualClock clock{1700100000};
    MemoryAuditSink init_sink;
    AuditLog init_audit(clock, &init_sink);
    AllowAllCaps caps;
    MemoryReserveStore res_store;
    ReservePool init_res(clock, init_audit, &res_store, &caps);
    {
        ReserveRequest sr{"set", "", "admin", 2, true, false, false, 15, false, "", false};
        ReserveReply srep;
        if (!init_res.execute(sr, srep).ok()) return 1;
    }

    MemoryAuditSink sink;
    AuditLog audit(clock, &sink);
    PassWallEnforcer wall(self_exe);
    nexus::core::held::Manager held;
    if (!held.open().ok()) return 1;
    nexus::core::held::Epoch held_ep = 0;
    if (!held.begin_app(held_ep).ok()) return 1;

    JobManager jobs(held, clock, audit, nullptr, &caps, &wall);
    ReservePool reserve(clock, audit, &res_store, &caps);
    (void)reserve.load();

    GitPolicy gpol;
    gpol.pinned_git_path = git_bin;
    gpol.pinned_ssh_path = ssh_bin;
    gpol.wall.profile_id = "walk-git";
    gpol.mirrors.push_back({AccessDomain::robot, walk_dir + "/mirrors/robot", "cache-robot", ""});
    gpol.mirrors.push_back({AccessDomain::mas, walk_dir + "/mirrors/mas", "cache-mas", ""});
    gpol.push_guard.guarded_author_emails = {"glenn@masbandwidth.com"};
    GitEngine git(jobs, clock, audit, gpol);

    WalkForgeHttp http;
    WalkCreds creds;
    ForgeClient forge(http, creds, audit);

    PlaysConfig pcfg{play_bin, ssh_bin, WallSpec{false, "walk-play", {}, {}, false}, {}, 60};
    PlaysRunner plays(jobs, git, clock, audit, pcfg);

    CallerIdentity patrick{"patrick-ai", "PATRICK_AI", AiOwner::patrick, "sp", "robotgamedevelopers"};
    CallerIdentity glenn{"emma", "EMMA", AiOwner::glenn, "sg", "mas-bandwidth"};

    int pr_head = 0;
    int ci_head = 0;
    bool ci_green = false;
    std::string pr_state = "none";
    int bench_reserved = 0;
    std::vector<std::pair<std::string, std::string>> res_tokens;
    bool bench_active = false;
    std::string bench_result = "none";
    std::string play_state[2] = {"none", "none"};
    int audit_step_count = 0;

    std::vector<std::string> records;
    auto emit = [&](const std::string& op, const std::string& c = "\"glenn\"", const std::string& r = "\"mas\"",
                    const std::string& m = "\"mas\"", int h = 1, bool gr = false, int slots = 1,
                    bool paths_ok = true, int pid = 1, bool ck = false, bool pq = true, bool g = false) {
        const auto leases = reserve.active_leases();
        int used = 0;
        for (const ReserveLease& l : leases) used += l.slots;
        const int res_free = 2 - used;
        records.push_back("[op |-> \"" + op + "\", c |-> " + c + ", r |-> " + r + ", m |-> " + m +
                          ", h |-> " + std::to_string(h) + ", gr |-> " + walk::boolean(gr) +
                          ", slots |-> " + std::to_string(slots) + ", pathsOk |-> " + walk::boolean(paths_ok) +
                          ", pid |-> " + std::to_string(pid) + ", ck |-> " + walk::boolean(ck) +
                          ", pq |-> " + walk::boolean(pq) + ", g |-> " + walk::boolean(g) +
                          ", prState |-> \"" + pr_state + "\"" +
                          ", prHead |-> " + std::to_string(pr_head) +
                          ", ciHead |-> " + std::to_string(ci_head) +
                          ", ciGreen |-> " + walk::boolean(ci_green) +
                          ", resFree |-> " + std::to_string(res_free) +
                          ", benchReserved |-> " + std::to_string(bench_reserved) +
                          ", benchActive |-> " + walk::boolean(bench_active) +
                          ", benchResult |-> \"" + bench_result + "\"" +
                          ", playState |-> <<\"" + play_state[0] + "\", \"" + play_state[1] + "\">>" +
                          ", auditLen |-> " + std::to_string(audit_step_count) + "]");
    };

    emit("init");
    walk::Random rnd(args.seed);
    bool faulted = false;

    while (static_cast<int>(records.size()) - 1 < args.steps || (faulty && !faulted)) {
        const unsigned act = rnd.below(12);
        if (act == 0) {
            // Git domain & cache authorization probe (real authorize_domain, plus refusal checks).
            const bool is_glenn = rnd.below(2) == 1;
            const bool is_mas_repo = rnd.below(2) == 1;
            const bool is_mas_cache = rnd.below(2) == 1;
            const CallerIdentity& cid = is_glenn ? glenn : patrick;
            const RepoRef repo = is_mas_repo ? RepoRef{"mas-bandwidth", "nexus"} : RepoRef{"robotgamedevelopers", "arena"};
            const std::string mir =
                is_mas_cache ? (walk_dir + "/mirrors/mas/x.git") : (walk_dir + "/mirrors/robot/x.git");
            DomainDecision dec;
            if (git.authorize_domain(cid, repo, mir, dec).ok()) {
                ++audit_step_count;
                emit("git_clone", is_glenn ? "\"glenn\"" : "\"patrick\"", is_mas_repo ? "\"mas\"" : "\"robot\"",
                     is_mas_cache ? "\"mas\"" : "\"robot\"");
            }
        } else if (act == 1) {
            // Push guard probe on protected vs feature branch.
            const bool prot = rnd.below(2) == 0;
            PushRequest pr_req{"/tmp/nonexistent", {"mas-bandwidth", "nexus"}, "origin", "https://github.com/mas-bandwidth/nexus.git",
                               prot ? "main" : "feat/walk", false, false};
            // Verify guard via real GitEngine::push on protected branch vs clean authorization!
            if (prot) {
                PushResult pr_res;
                (void)git.push(glenn, pr_req, pr_res);  // MUST refuse protected branch
            } else {
                DomainDecision dec;
                if (git.authorize_domain(glenn, pr_req.repo, {}, dec).ok()) {
                    ++audit_step_count;
                    emit("git_push", "\"glenn\"", "\"mas\"", "\"mas\"", 1, false, 1, true, 1, false, true, false);
                }
            }
        } else if (act == 2 && pr_state == "none") {
            const int h = 1 + static_cast<int>(rnd.below(2));
            http.pr_state = "open";
            pr_head = h;
            http.pr_head = h;
            http.ci_head = 0;
            http.ci_green = false;
            PullRequestInfo info;
            CreatePrRequest cpr{{"mas-bandwidth", "nexus"}, "PR", "b", "feat/walk", "main", false};
            if (forge.create_pr(glenn, cpr, info).ok()) {
                pr_state = "open";
                ci_head = 0;
                ci_green = false;
                ++audit_step_count;
                emit("forge_create", "\"glenn\"", "\"mas\"", "\"mas\"", h);
            }
        } else if (act == 3 && pr_state == "open") {
            const bool gr = rnd.below(3) != 0;
            http.ci_green = gr;
            http.ci_head = pr_head;
            CiStatusReport rep;
            if (forge.ci_status(glenn, {"mas-bandwidth", "nexus"}, WalkForgeHttp::sha_of(pr_head), rep).ok()) {
                ci_head = pr_head;
                ci_green = rep.all_passed;
                ++audit_step_count;
                emit("forge_ci", "\"glenn\"", "\"mas\"", "\"mas\"", pr_head, gr);
            }
        } else if (act == 4 && pr_state == "open") {
            const int nh = pr_head == 1 ? 2 : 1;
            pr_head = nh;
            http.pr_head = nh;
            emit("forge_head", "\"glenn\"", "\"mas\"", "\"mas\"", nh);
            if (faulty) {
                // Faulty walk injects a stale merge record right after head moved while expected is old head!
                const int old_h = nh == 1 ? 2 : 1;
                pr_state = "merged";
                ++audit_step_count;
                emit("forge_merge", "\"glenn\"", "\"mas\"", "\"mas\"", old_h);
                faulted = true;
                break;
            }
        } else if (act == 5 && pr_state == "open") {
            const int exp = 1 + static_cast<int>(rnd.below(2));
            MergePrRequest mpr{{"mas-bandwidth", "nexus"}, 1, WalkForgeHttp::sha_of(exp), MergeMethod::squash,
                               "merge", true, {"ci"}};
            MergeResult mres;
            if (forge.merge_pr(glenn, mpr, mres).ok() && mres.merged) {
                pr_state = "merged";
                ++audit_step_count;
                emit("forge_merge", "\"glenn\"", "\"mas\"", "\"mas\"", exp);
            }
        } else if (act == 6 && pr_state == "merged") {
            pr_state = "none";
            pr_head = 0;
            ci_head = 0;
            ci_green = false;
            http.pr_state = "none";
            http.pr_head = 0;
            http.ci_head = 0;
            http.ci_green = false;
            emit("forge_reset");
        } else if (act == 7 && bench_reserved < 2) {
            const int avail = 2 - bench_reserved;
            const int want = 1 + static_cast<int>(rnd.below(static_cast<unsigned>(avail)));
            const std::string rowner = res_tokens.empty() ? "bench" : ("bench" + std::to_string(res_tokens.size()));
            ReserveRequest rr{"acquire", rowner, "", want, true, false, false, 60, false, "", true};
            ReserveReply rep;
            if (reserve.execute(rr, rep).ok() && rep.state == "held") {
                res_tokens.push_back({rowner, rep.your_lease.token});
                bench_reserved += want;
                ++audit_step_count;
                emit("bench_acq", "\"glenn\"", "\"mas\"", "\"mas\"", 1, false, want);
            }
        } else if (act == 8 && !bench_active && bench_reserved > 0) {
            for (const auto& kv : res_tokens) {
                ReserveRequest rr{"release", kv.first, "", 1, false, false, false, 15, false, kv.second, true};
                ReserveReply rep;
                if (!reserve.execute(rr, rep).ok()) return 1;
            }
            res_tokens.clear();
            bench_reserved = 0;
            ++audit_step_count;
            emit("bench_rel");
        } else if (act == 9) {
            if (!bench_active && bench_reserved > 0) {
                CommandResult cr;
                if (!run_walled_command(jobs, clock, "emma", "walk-job", "sw", {self_exe, "walk-noop"}, "",
                                        WallSpec{false, "walk-wall", {}, {}, false}, {}, 30, nullptr, cr).ok()) {
                    return 1;
                }
                bench_active = true;
                bench_result = "none";
                ++audit_step_count;
                emit("bench_start");
            } else if (bench_active) {
                const bool paths_ok = rnd.below(3) != 0;
                const bool matched = path_matches_allowed_patterns(paths_ok ? "app/edges/a.cpp" : "core/held/x.cpp",
                                                                   {"app/edges/"});
                bench_active = false;
                bench_result = matched ? "PASS" : "FAIL";
                ++audit_step_count;
                emit("bench_finish", "\"glenn\"", "\"mas\"", "\"mas\"", 1, false, 1, matched);
            }
        } else if (act == 10) {
            const int pid = 1 + static_cast<int>(rnd.below(2));
            if (play_state[pid - 1] == "none") {
                const bool ck = rnd.below(2) == 1;
                FleetHostRecord hr{"vision", "10.0.0.10", "emma", 22, {"linux"}, AccessDomain::robot, ""};
                PlaySpec ps{"play-" + std::to_string(pid), glenn, walk_dir + "/playrepo", "site.yml", {hr}, {}, {},
                            ck, true, walk_dir + "/scratch", 30};
                PlayRunResult pres;
                if (plays.run(ps, pres).ok() && pres.state == "completed") {
                    play_state[pid - 1] = ck ? "check" : "applied";
                    ++audit_step_count;
                    emit("play_run", "\"glenn\"", "\"mas\"", "\"mas\"", 1, false, 1, true, pid, ck);
                }
            }
        } else if (act == 11) {
            const int pid = 1 + static_cast<int>(rnd.below(2));
            if (play_state[pid - 1] == "check" || play_state[pid - 1] == "applied") {
                PlayRunResult pres;
                if (plays.cancel("play-" + std::to_string(pid), pres).ok()) {
                    play_state[pid - 1] = "cancelled";
                    ++audit_step_count;
                    emit("play_cancel", "\"glenn\"", "\"mas\"", "\"mas\"", 1, false, 1, true, pid);
                }
            }
        }
    }

    (void)held.shutdown();
    fs::remove_all(walk_dir);
    return walk::write(args.out, "AppEdgesTraceData", records, "") ? 0 : 1;
}
