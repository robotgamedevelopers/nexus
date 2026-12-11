// Trace walk binding AppEdges.tla to real C++ GitEngine, ForgeClient, ReservePool, JobManager, PlaysRunner, and
// AuditLog across arbitrary seeded steps plus --faulty-mergestalehead trace rejection.
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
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

class WalkPlayRunStore final : public PlayRunStore {
public:
    std::function<void(const PlayRunResult&)> on_upsert;
    bool fail_next_terminal_upsert = false;

    Status load_all(std::vector<PlayRunResult>& out) override {
        out = records_;
        return Status{};
    }

    Status upsert(const PlayRunResult& rec) override {
        if (fail_next_terminal_upsert && rec.state != "running") {
            fail_next_terminal_upsert = false;
            return Status{Code::os, 0, "walk: simulated crash before terminal persist"};
        }
        bool updated = false;
        for (PlayRunResult& r : records_) {
            if (r.run_id == rec.run_id) {
                r = rec;
                updated = true;
                break;
            }
        }
        if (!updated) records_.push_back(rec);
        if (on_upsert) on_upsert(rec);
        return Status{};
    }

    const PlayRunResult* find(const std::string& run_id) const {
        for (const PlayRunResult& r : records_) {
            if (r.run_id == run_id) return &r;
        }
        return nullptr;
    }

private:
    std::vector<PlayRunResult> records_;
};

}  // namespace

int main(int argc, char** argv) {
    const int sub = run_helper(argc, argv);
    if (sub >= 0) return sub;

    walk::Args args;
    if (!walk::parse(argc, argv, args)) return 2;
    const bool faulty_mergestalehead = args.faulty == "mergestalehead";
    const bool faulty_unauthorizedcancel = args.faulty == "unauthorizedcancel";
    const bool faulty = faulty_mergestalehead || faulty_unauthorizedcancel;
    if (!args.faulty.empty() && !faulty) return 2;

    std::string self_exe = argv[0];
    if (!is_absolute_executable_path(self_exe)) {
        (void)nexus::core::platform::self_path(self_exe);
    }
    const std::string git_bin = find_pinned({"/usr/bin/git", "/opt/homebrew/bin/git", "/usr/local/bin/git"});
    const std::string ssh_bin = find_pinned({"/usr/bin/ssh", "/opt/homebrew/bin/ssh", "/usr/local/bin/ssh"});
    if (git_bin.empty() || ssh_bin.empty()) return 1;

    const std::string walk_dir =
        (fs::current_path() / ("edges_walk_" + std::to_string(args.seed))).lexically_normal().string();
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
    WalkPlayRunStore play_store;
    auto plays = std::make_unique<PlaysRunner>(jobs, git, clock, audit, pcfg, &play_store);
    if (!plays->load().ok()) return 1;

    CallerIdentity patrick{"patrick-ai", "PATRICK_AI", AiOwner::patrick, "sp", "robotgamedevelopers", false};
    CallerIdentity glenn{"emma", "EMMA", AiOwner::glenn, "sg", "mas-bandwidth", false};
    CallerIdentity glenn_other{"glenn-other", "GLENN_OTHER", AiOwner::glenn, "sg2", "mas-bandwidth", false};
    CallerIdentity glenn_admin{"glenn-admin", "GLENN_ADMIN", AiOwner::glenn, "sa", "mas-bandwidth", true};

    int pr_head = 0;
    int ci_head = 0;
    bool ci_green = false;
    std::string pr_state = "none";
    int bench_reserved = 0;
    std::vector<std::pair<std::string, std::string>> res_tokens;
    bool bench_active = false;
    std::string bench_result = "none";
    std::string play_state[3] = {"none", "none", "none"};
    std::string play_owner[3] = {"none", "none", "none"};
    bool play_persisted[3] = {false, false, false};
    int audit_step_count = 0;

    auto read_plays_from_runner = [&]() {
        for (int i = 0; i < 3; ++i) {
            const std::string run_id = "play-" + std::to_string(i + 1);
            PlayRunResult insp;
            const PlayRunResult* stored = play_store.find(run_id);
            play_persisted[i] = (stored != nullptr);
            if (plays->inspect(run_id, insp).ok()) {
                if (insp.state == "completed") {
                    play_state[i] = insp.check_mode ? "check" : "applied";
                } else {
                    play_state[i] = insp.state;
                }
                play_owner[i] = (insp.owner == AiOwner::glenn) ? "glenn" : "patrick";
            } else if (stored != nullptr) {
                if (stored->state == "completed") {
                    play_state[i] = stored->check_mode ? "check" : "applied";
                } else {
                    play_state[i] = stored->state;
                }
                play_owner[i] = (stored->owner == AiOwner::glenn) ? "glenn" : "patrick";
            } else {
                play_state[i] = "none";
                play_owner[i] = "none";
            }
        }
    };

    std::vector<std::string> records;
    auto emit = [&](const std::string& op, const std::string& c = "\"glenn\"", const std::string& r = "\"mas\"",
                    const std::string& m = "\"mas\"", int h = 1, bool gr = false, int slots = 1,
                    bool paths_ok = true, int pid = 1, bool ck = false, bool pq = true, bool g = false,
                    bool adm = false) {
        const auto leases = reserve.active_leases();
        int used = 0;
        for (const ReserveLease& l : leases) used += l.slots;
        const int res_free = 2 - used;
        records.push_back("[op |-> \"" + op + "\", c |-> " + c + ", r |-> " + r + ", m |-> " + m +
                          ", h |-> " + std::to_string(h) + ", gr |-> " + walk::boolean(gr) +
                          ", slots |-> " + std::to_string(slots) + ", pathsOk |-> " + walk::boolean(paths_ok) +
                          ", pid |-> " + std::to_string(pid) + ", ck |-> " + walk::boolean(ck) +
                          ", pq |-> " + walk::boolean(pq) + ", g |-> " + walk::boolean(g) +
                          ", adm |-> " + walk::boolean(adm) +
                          ", prState |-> \"" + pr_state + "\"" +
                          ", prHead |-> " + std::to_string(pr_head) +
                          ", ciHead |-> " + std::to_string(ci_head) +
                          ", ciGreen |-> " + walk::boolean(ci_green) +
                          ", resFree |-> " + std::to_string(res_free) +
                          ", benchReserved |-> " + std::to_string(bench_reserved) +
                          ", benchActive |-> " + walk::boolean(bench_active) +
                          ", benchResult |-> \"" + bench_result + "\"" +
                          ", playState |-> <<\"" + play_state[0] + "\", \"" + play_state[1] + "\", \"" +
                          play_state[2] + "\">>" +
                          ", playOwner |-> <<\"" + play_owner[0] + "\", \"" + play_owner[1] + "\", \"" +
                          play_owner[2] + "\">>" +
                          ", playPersisted |-> <<" + walk::boolean(play_persisted[0]) + ", " +
                          walk::boolean(play_persisted[1]) + ", " + walk::boolean(play_persisted[2]) + ">>" +
                          ", auditLen |-> " + std::to_string(audit_step_count) + "]");
    };

    play_store.on_upsert = [&](const PlayRunResult& rec) {
        if (rec.state == "running") {
            int rec_pid = 1;
            if (rec.run_id == "play-2") rec_pid = 2;
            else if (rec.run_id == "play-3") rec_pid = 3;
            read_plays_from_runner();
            ++audit_step_count;
            const std::string c_lit = (play_owner[rec_pid - 1] == "glenn") ? "\"glenn\"" : "\"patrick\"";
            emit("play_start", c_lit, "\"mas\"", "\"mas\"", 1, false, 1, true, rec_pid, rec.check_mode);
        }
    };

    read_plays_from_runner();
    emit("init");
    walk::Random rnd(args.seed);
    bool faulted = false;

    while (static_cast<int>(records.size()) - 1 < args.steps || (faulty && !faulted)) {
        if (faulty_unauthorizedcancel && !faulted) {
            const FleetHostRecord hr{"vision", "10.0.0.10", "emma", 22, {"linux"}, AccessDomain::robot, ""};
            const PlaySpec ps{"play-1", patrick, walk_dir + "/playrepo", "site.yml", {hr}, {}, {},
                              false, true, walk_dir + "/scratch", 30};
            PlayRunResult pres;
            if (!plays->run(ps, pres).ok()) return 1;
            read_plays_from_runner();
            ++audit_step_count;
            emit("play_finish", "\"patrick\"", "\"mas\"", "\"mas\"", 1, false, 1, true, 1, false);
            PlayRunResult refused_res;
            if (plays->cancel(glenn, "play-1", refused_res).ok()) return 1;
            // Faulty trace claims non-owner non-admin cancel succeeded.
            play_state[0] = "cancelled";
            ++audit_step_count;
            emit("play_cancel_by", "\"glenn\"", "\"mas\"", "\"mas\"", 1, false, 1, true, 1, false,
                 true, false, false);
            faulted = true;
            break;
        }
        const unsigned act = rnd.below(12);
        if (act == 0) {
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
            const bool prot = rnd.below(2) == 0;
            PushRequest pr_req{"/tmp/nonexistent", {"mas-bandwidth", "nexus"}, "origin", "https://github.com/mas-bandwidth/nexus.git",
                               prot ? "main" : "feat/walk", false, false};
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
            if (faulty_mergestalehead) {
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
            read_plays_from_runner();
            std::vector<int> avail_pids;
            for (int i = 0; i < 3; ++i) {
                if (play_state[i] == "none") avail_pids.push_back(i + 1);
            }
            if (!avail_pids.empty()) {
                const int pid = avail_pids[rnd.below(static_cast<unsigned>(avail_pids.size()))];
                const bool ck = rnd.below(2) == 1;
                const CallerIdentity& starter =
                    (pid == 1) ? patrick : (pid == 2 ? glenn : (rnd.below(2) == 1 ? glenn : patrick));
                const FleetHostRecord hr{"vision", "10.0.0.10", "emma", 22, {"linux"}, AccessDomain::robot, ""};
                const PlaySpec ps{"play-" + std::to_string(pid), starter, walk_dir + "/playrepo", "site.yml", {hr}, {},
                                  {}, ck, true, walk_dir + "/scratch", 30};
                if (pid == 3) {
                    // Simulate process crash after pre-spawn "running" persist, then reload and verify "interrupted".
                    play_store.fail_next_terminal_upsert = true;
                    PlayRunResult pres;
                    if (plays->run(ps, pres).ok()) return 1;
                    plays = std::make_unique<PlaysRunner>(jobs, git, clock, audit, pcfg, &play_store);
                    if (!plays->load().ok()) return 1;
                    read_plays_from_runner();
                    if (play_state[pid - 1] != "interrupted") return 1;
                    ++audit_step_count;
                    emit("play_crash_restart");
                } else {
                    PlayRunResult pres;
                    if (plays->run(ps, pres).ok() && pres.state == "completed") {
                        read_plays_from_runner();
                        if (play_state[pid - 1] != (ck ? "check" : "applied")) return 1;
                        ++audit_step_count;
                        const std::string c_lit = (play_owner[pid - 1] == "glenn") ? "\"glenn\"" : "\"patrick\"";
                        emit("play_finish", c_lit, "\"mas\"", "\"mas\"", 1, false, 1, true, pid, ck);
                    } else {
                        return 1;
                    }
                }
            }
        } else if (act == 11) {
            read_plays_from_runner();
            std::vector<int> cancellable;
            for (int i = 0; i < 3; ++i) {
                if (play_state[i] == "check" || play_state[i] == "applied") cancellable.push_back(i + 1);
            }
            if (!cancellable.empty()) {
                const int pid = cancellable[rnd.below(static_cast<unsigned>(cancellable.size()))];
                const std::string run_id = "play-" + std::to_string(pid);
                const std::string pre_state = play_state[pid - 1];
                // Refuse non-owner non-admin cancel and verify real PlaysRunner::inspect() state is unchanged.
                PlayRunResult refused_res;
                if (play_owner[pid - 1] == "patrick") {
                    if (plays->cancel(glenn, run_id, refused_res).ok()) return 1;
                } else {
                    if (plays->cancel(patrick, run_id, refused_res).ok()) return 1;
                    if (plays->cancel(glenn_other, run_id, refused_res).ok()) return 1;
                }
                read_plays_from_runner();
                if (play_state[pid - 1] != pre_state) return 1;

                // Cancel via explicit admin (when play is owned by patrick) or owner (when owned by glenn).
                const bool use_admin = (play_owner[pid - 1] == "patrick");
                const CallerIdentity& canceller = use_admin ? glenn_admin : glenn;
                PlayRunResult pres;
                if (plays->cancel(canceller, run_id, pres).ok()) {
                    // Reload from play_store after cancel so skipping store_->upsert() on cancel cannot hide behind inspect().
                    plays = std::make_unique<PlaysRunner>(jobs, git, clock, audit, pcfg, &play_store);
                    if (!plays->load().ok()) return 1;
                    read_plays_from_runner();
                    if (play_state[pid - 1] != "cancelled") return 1;
                    if (plays->cancel(canceller, run_id, refused_res).ok()) return 1;
                    ++audit_step_count;
                    emit("play_cancel_by", "\"glenn\"", "\"mas\"", "\"mas\"", 1, false, 1, true, pid, false,
                         true, false, use_admin);
                } else {
                    return 1;
                }
            }
        }
    }

    (void)held.shutdown();
    fs::remove_all(walk_dir);
    return walk::write(args.out, "AppEdgesTraceData", records, "") ? 0 : 1;
}
