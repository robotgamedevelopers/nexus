// Audited edges fail closed (app/edges/audit_gate.h; AppEdges.tla GuardedActionsAudited): an audit sink that refuses
// a record stops the action that record was for. For each guarded action (git clone, fetch and push; forge create_pr
// and merge_pr; a bench deal's command) the intent record is refused and the test shows the action did not happen
// (no git process wrapped for it, the remote's refs unchanged, no HTTP request sent, the card's command never ran);
// then the outcome record is refused and the action's caller gets an error naming the cause. A refusal whose record is
// refused still refuses, and says the record was not written. Local repositories only: no network, no sleeps.
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "check.h"
#include "edges/audit_gate.h"
#include "edges/edges.h"

#if !defined(_WIN32)
#include <unistd.h>
#endif

namespace fs = std::filesystem;
using namespace nexus::app::edges;
using namespace nexus::app::jobs;
using nexus::core::platform::Code;
using nexus::core::platform::Status;

namespace {

void phase(const char* name) {
    std::printf("-- %s\n", name);
    std::fflush(stdout);
}

bool contains(const std::string& hay, const std::string& needle) { return hay.find(needle) != std::string::npos; }

// A sink that refuses every record the predicate names (and keeps the rest), so a test fails exactly the intent
// record, or exactly the outcome record, of one action.
class FailingAuditSink final : public AuditSink {
public:
    std::function<bool(const AuditRecord&)> fail_when = [](const AuditRecord&) { return true; };
    int refused = 0;

    Status append(const AuditRecord& record) override {
        if (fail_when(record)) {
            ++refused;
            return Status{Code::os, 28, "audit append: no space left on device"};
        }
        records_.push_back(record);
        return Status{};
    }
    std::vector<AuditRecord> all() const override { return records_; }

    // The outcome of the last record written under the subject prefix.
    std::string last_outcome(const std::string& subject_prefix) const {
        std::string out;
        for (const AuditRecord& r : records_) {
            if (r.subject.rfind(subject_prefix, 0) == 0) out = r.outcome;
        }
        return out;
    }

    bool has(const std::string& subject_prefix, const std::string& outcome) const {
        for (const AuditRecord& r : records_) {
            if (r.subject.rfind(subject_prefix, 0) == 0 && r.outcome == outcome) return true;
        }
        return false;
    }

private:
    std::vector<AuditRecord> records_;
};

std::function<bool(const AuditRecord&)> fail_on(std::string subject_prefix, std::string outcome) {
    return [subject_prefix, outcome](const AuditRecord& r) {
        return r.subject.rfind(subject_prefix, 0) == 0 && r.outcome == outcome;
    };
}

class AllowAllCaps final : public CapabilityChecker {
public:
    bool granted(const std::string&, const std::string&) const override { return true; }
};

// ---- Refusals: the refusal stands, and says its record was not written ----

void refusals_say_their_record_was_not_written() {
    phase("refusals_say_their_record_was_not_written");
    ManualClock clock{1700050000};
    FailingAuditSink sink;
    AuditLog audit(clock, &sink);
    AllowAllCaps caps;
    nexus::core::held::Manager held;
    CHECK_OK(held.open());
    nexus::core::held::Epoch ep = 0;
    CHECK_OK(held.begin_app(ep));
    JobManager jobs(held, clock, audit, nullptr, &caps, nullptr);
    GitPolicy pol;
    pol.pinned_git_path = "/usr/bin/git";
    GitEngine git(jobs, clock, audit, pol);

    CallerIdentity patrick{"patrick-ai", "PATRICK_AI", AiOwner::patrick, "s1", "robotgamedevelopers"};
    DomainDecision dec;
    const Status s = git.authorize_domain(patrick, RepoRef{"mas-bandwidth", "nexus"}, {}, dec);
    CHECK_REFUSED(s, Code::invalid);
    CHECK(contains(s.what, "robot/patrick owner cannot read mas-bandwidth"));
    CHECK(contains(s.what, "; audit not written: audit append: no space left on device"));
    CHECK(sink.refused == 1);

    // With a working sink the refusal's text is exactly as before.
    sink.fail_when = [](const AuditRecord&) { return false; };
    const Status s2 = git.authorize_domain(patrick, RepoRef{"mas-bandwidth", "nexus"}, {}, dec);
    CHECK_REFUSED(s2, Code::invalid);
    CHECK(s2.what == "git domain: robot/patrick owner cannot read mas-bandwidth");
    CHECK(sink.has("git:domain:mas-bandwidth", "refused"));
    CHECK_OK(held.shutdown());
}

// ---- Forge: a mock transport that counts every connection and request ----

class CountingForgeHttp final : public PqHttpsClient {
public:
    TlsHandshakeInfo tls{"TLSv1.3", "X25519MLKEM768", "TLS_AES_256_GCM_SHA384", true};
    std::string head_sha = "1111111111111111111111111111111111111111";
    std::vector<HttpRequest> seen;
    int connects = 0;

    int count(const std::string& method) const {
        int n = 0;
        for (const HttpRequest& r : seen) n += r.method == method ? 1 : 0;
        return n;
    }

protected:
    struct Sess final : public Session {};
    Status connect_and_handshake(const std::string&, const PqTlsPolicy&, TlsHandshakeInfo& out_tls,
                                 std::unique_ptr<Session>& out_session) override {
        ++connects;
        out_tls = tls;
        out_session = std::make_unique<Sess>();
        return Status{};
    }
    Status send_on_session(Session&, const HttpRequest& req, HttpResponse& resp) override {
        seen.push_back(req);
        resp = HttpResponse{};
        resp.tls = tls;
        resp.status_code = 200;
        const std::string pr = "{\"number\":42,\"html_url\":\"https://github.com/mas-bandwidth/nexus/pull/42\","
                               "\"state\":\"open\",\"title\":\"t\",\"mergeable\":true,"
                               "\"head\":{\"ref\":\"feat/x\",\"sha\":\"" + head_sha + "\"},\"base\":{\"ref\":\"main\"}}";
        if (req.method == "POST") {
            resp.status_code = 201;
            resp.body = pr;
        } else if (req.method == "GET") {
            resp.body = pr;
        } else if (req.method == "PUT") {
            resp.body = "{\"merged\":true,\"sha\":\"" + head_sha + "\",\"message\":\"merged\"}";
        } else {
            resp.status_code = 404;
            resp.body = "{}";
        }
        return Status{};
    }
};

class StaticCreds final : public ForgeCredentialProvider {
public:
    Status token_for(const CallerIdentity&, const RepoRef&, std::string& out_token) const override {
        out_token = "ghp_testTokenValue0123456789";
        return Status{};
    }
};

void forge_writes_fail_closed() {
    phase("forge_writes_fail_closed");
    ManualClock clock{1700051000};
    FailingAuditSink sink;
    AuditLog audit(clock, &sink);
    CountingForgeHttp http;
    StaticCreds creds;
    ForgeClient forge(http, creds, audit);
    CallerIdentity emma{"emma", "EMMA", AiOwner::glenn, "s1", "mas-bandwidth"};
    CallerIdentity patrick{"patrick-ai", "PATRICK_AI", AiOwner::patrick, "s2", "robotgamedevelopers"};
    RepoRef mas_repo{"mas-bandwidth", "nexus"};
    CreatePrRequest cpr{mas_repo, "title", "body", "feat/x", "main", false};
    PullRequestInfo pr;

    // create_pr: the intent record refused, so no connection is opened and no request is sent.
    sink.fail_when = fail_on("forge:pr#new", "intent");
    Status s = forge.create_pr(emma, cpr, pr);
    CHECK(!s.ok());
    CHECK(contains(s.what, "forge create_pr: audit not written (") && contains(s.what, "); not done"));
    CHECK(http.connects == 0 && http.seen.empty());
    CHECK(pr.number == 0);

    // create_pr: the outcome record refused after the POST: the PR exists and the caller is told the record failed.
    sink.fail_when = fail_on("forge:pr#42", "created");
    s = forge.create_pr(emma, cpr, pr);
    CHECK(!s.ok());
    CHECK(contains(s.what, "done, but its outcome audit record was not written"));
    CHECK(http.count("POST") == 1);
    CHECK(pr.number == 42);
    CHECK(sink.has("forge:pr#new", "intent"));

    // merge_pr: the view (a read) goes; the intent record refused, so no PUT is sent.
    const std::size_t seen_before = http.seen.size();
    MergePrRequest mreq;
    mreq.repo = mas_repo;
    mreq.pr_number = 42;
    mreq.expected_head_sha = http.head_sha;
    mreq.require_ci_green = false;
    MergeResult mr;
    sink.fail_when = fail_on("forge:pr#42", "intent");
    s = forge.merge_pr(emma, mreq, mr);
    CHECK(!s.ok());
    CHECK(contains(s.what, "forge merge_pr #42: audit not written (") && contains(s.what, "); not done"));
    CHECK(http.count("PUT") == 0);
    CHECK(http.seen.size() == seen_before + 1 && http.seen.back().method == "GET");
    CHECK(!mr.merged);

    // merge_pr: the outcome record refused after the PUT.
    sink.fail_when = fail_on("forge:pr#42", "merged");
    s = forge.merge_pr(emma, mreq, mr);
    CHECK(!s.ok());
    CHECK(contains(s.what, "forge merge_pr #42: done, but its outcome audit record was not written"));
    CHECK(http.count("PUT") == 1 && mr.merged);
    CHECK(sink.has("forge:pr#42", "intent"));

    // A working sink: both writes succeed, each with an intent before its outcome.
    sink.fail_when = [](const AuditRecord&) { return false; };
    CHECK_OK(forge.create_pr(emma, cpr, pr));
    CHECK_OK(forge.merge_pr(emma, mreq, mr));
    CHECK(sink.has("forge:pr#42", "created") && sink.has("forge:pr#42", "merged"));

    // A refusal (cross-domain read) whose record is refused still refuses, with no request sent.
    const std::size_t seen_now = http.seen.size();
    sink.fail_when = [](const AuditRecord&) { return true; };
    s = forge.view_pr(patrick, mas_repo, 42, pr);
    CHECK_REFUSED(s, Code::invalid);
    CHECK(contains(s.what, "; audit not written: "));
    CHECK(http.seen.size() == seen_now);
    // A create_pr the domain check refuses leaves no intent behind: the check comes before the intent.
    sink.fail_when = [](const AuditRecord&) { return false; };
    const std::size_t intents_before = [&] {
        std::size_t n = 0;
        for (const AuditRecord& r : sink.all()) n += r.outcome == "intent" ? 1 : 0;
        return n;
    }();
    s = forge.create_pr(patrick, cpr, pr);
    CHECK_REFUSED(s, Code::invalid);
    std::size_t intents_after = 0;
    for (const AuditRecord& r : sink.all()) intents_after += r.outcome == "intent" ? 1 : 0;
    CHECK(intents_after == intents_before);
    CHECK(http.seen.size() == seen_now);

    // A create_pr refused at the PQ handshake, after its intent: the refusal is written under the intent's subject.
    http.tls.kex_group = "X25519";
    s = forge.create_pr(emma, cpr, pr);
    CHECK_REFUSED(s, Code::invalid);
    const std::vector<AuditRecord> recs = sink.all();
    CHECK(recs.size() >= 2);
    if (recs.size() >= 2) {
        CHECK(recs[recs.size() - 2].subject == "forge:pr#new" && recs[recs.size() - 2].outcome == "intent");
        CHECK(recs.back().subject == "forge:pr#new" && recs.back().outcome == "refused");
        CHECK(contains(recs.back().detail, "forge:pq-tls: "));
    }
    CHECK(http.seen.size() == seen_now);
}

#if !defined(_WIN32)

// A wall that records every argv it is asked to wrap, so a test can say which git commands were (and were not) run.
class RecordingWall final : public WallEnforcer {
public:
    std::vector<std::vector<std::string>> argvs;
    Status wrap(const WallSpec& spec, nexus::core::held::SpawnRequest& req) override {
        argvs.push_back(req.argv);
        std::vector<std::string> wrapped = {"/usr/bin/env", "NEXUS_EDGE_WALL=" + spec.profile_id};
        wrapped.insert(wrapped.end(), req.argv.begin(), req.argv.end());
        req.argv = std::move(wrapped);
        return Status{};
    }
    // How many wrapped argvs hold every one of the words.
    int ran(const std::vector<std::string>& words) const {
        int n = 0;
        for (const auto& argv : argvs) {
            bool all = true;
            for (const std::string& w : words) {
                bool found = false;
                for (const std::string& a : argv) found = found || a == w;
                all = all && found;
            }
            n += all ? 1 : 0;
        }
        return n;
    }
};

int run_sync(const std::vector<std::string>& argv) {
    nexus::core::platform::SpawnOptions so;
    so.argv = argv;
    nexus::core::platform::Process proc;
    if (!nexus::core::platform::Process::spawn(so, proc).ok()) return 127;
    nexus::core::platform::ExitStatus st;
    if (!proc.wait(st).ok()) return 126;
    return st.signaled ? 125 : st.code;
}

int run_git(const std::string& git_bin, std::vector<std::string> args) {
    args.insert(args.begin(), git_bin);
    return run_sync(args);
}

std::string read_ref(const std::string& git_bin, const std::string& git_dir, const std::string& ref) {
    const std::string out = (fs::current_path() / "ref.out").string();
    nexus::core::platform::SpawnOptions so;
    so.argv = {"/bin/sh", "-c", "\"$0\" --git-dir=\"$1\" rev-parse --verify -q \"$2\" > \"$3\" 2>/dev/null; true",
               git_bin, git_dir, ref, out};
    nexus::core::platform::Process proc;
    if (!nexus::core::platform::Process::spawn(so, proc).ok()) return "spawn-failed";
    nexus::core::platform::ExitStatus st;
    if (!proc.wait(st).ok()) return "wait-failed";
    std::ifstream in(out);
    std::string line;
    std::getline(in, line);
    return line;
}

void commit_file(const std::string& git_bin, const std::string& dir, const std::string& name,
                 const std::string& msg) {
    {
        std::ofstream f(dir + "/" + name, std::ios::app);
        f << msg << "\n";
    }
    CHECK(run_git(git_bin, {"-C", dir, "add", name}) == 0);
    CHECK(run_git(git_bin, {"-C", dir, "commit", "-q", "-m", msg}) == 0);
}

void git_clone_fetch_push_fail_closed(const std::string& git_bin) {
    phase("git_clone_fetch_push_fail_closed");
    const std::string base = (fs::current_path() / "work_audit_git").lexically_normal().string();
    fs::remove_all(base);
    fs::create_directories(base + "/git-home");
    const std::string bare = base + "/remote/nexus.git";
    CHECK(run_git(git_bin, {"init", "--bare", "-q", "-b", "main", bare}) == 0);
    const std::string seed = base + "/seed";
    CHECK(run_git(git_bin, {"clone", "-q", bare, seed}) == 0);
    CHECK(run_git(git_bin, {"-C", seed, "config", "user.name", "Seed"}) == 0);
    CHECK(run_git(git_bin, {"-C", seed, "config", "user.email", "seed@example.com"}) == 0);
    commit_file(git_bin, seed, "README.md", "init");
    CHECK(run_git(git_bin, {"-C", seed, "push", "-q", "origin", "HEAD:main"}) == 0);

    ManualClock clock{1700052000};
    FailingAuditSink sink;
    sink.fail_when = [](const AuditRecord&) { return false; };
    AuditLog audit(clock, &sink);
    AllowAllCaps caps;
    RecordingWall wall;
    nexus::core::held::Manager held;
    CHECK_OK(held.open());
    nexus::core::held::Epoch ep = 0;
    CHECK_OK(held.begin_app(ep));
    JobManager jobs(held, clock, audit, nullptr, &caps, &wall);

    GitPolicy pol;
    pol.pinned_git_path = git_bin;
    pol.pinned_ssh_path = "/usr/bin/ssh";
    pol.wall.profile_id = "git-wall";
    pol.git_home_dir = base + "/git-home";
    pol.local_repo_grants.push_back({bare, {"mas-bandwidth", "nexus"}});
    pol.push_guard.enabled = false;
    GitEngine git(jobs, clock, audit, pol);
    CallerIdentity emma{"emma", "EMMA", AiOwner::glenn, "se", "mas-bandwidth"};
    const RepoRef repo{"mas-bandwidth", "nexus"};

    // 1. clone: intent refused: git clone never runs and the destination is never made.
    const std::string ws_a = base + "/ws-a";
    CloneRequest cl{bare, repo, ws_a, "main", "", ""};
    CloneResult cres;
    sink.fail_when = fail_on("edge:git:clone:", "intent");
    Status s = git.clone(emma, cl, cres);
    CHECK(!s.ok());
    CHECK(contains(s.what, "git clone: audit not written (") && contains(s.what, "); not done"));
    CHECK(s.code == Code::os);
    CHECK(wall.ran({"clone"}) == 0);
    CHECK(!fs::exists(ws_a));

    // clone: outcome refused: the clone happened, the caller is told its record failed, the intent stands.
    sink.fail_when = fail_on("edge:git:clone:", "ok");
    s = git.clone(emma, cl, cres);
    CHECK(!s.ok());
    CHECK(contains(s.what, "git clone: done, but its outcome audit record was not written"));
    CHECK(wall.ran({"clone"}) == 1);
    CHECK(fs::exists(ws_a + "/README.md"));
    CHECK(sink.has("edge:git:clone:mas-bandwidth/nexus", "intent"));

    // A working sink: clone succeeds as before, intent then ok.
    sink.fail_when = [](const AuditRecord&) { return false; };
    const std::string ws_b = base + "/ws-b";
    CHECK_OK(git.clone(emma, CloneRequest{bare, repo, ws_b, "main", "", ""}, cres));
    CHECK(sink.has("edge:git:clone:mas-bandwidth/nexus", "ok"));

    // Only the job layer's "exited" records refused (git outlives its lend, so poll sees its exit): a clone that lands
    // is recorded ok, filled in, and told unrecorded; a clone that fails (git exits 128: the destination is not empty)
    // is recorded failed and told as a failure, never as landed. Landed is the exit itself, never the answer's text.
    const auto exited_only = [](const AuditRecord& r) { return r.kind == AuditKind::job_exit && r.outcome == "exited"; };
    sink.fail_when = exited_only;
    const std::string ws_c = base + "/ws-c";
    int refused_before = sink.refused;
    s = git.clone(emma, CloneRequest{bare, repo, ws_c, "main", "", ""}, cres);
    CHECK(audit_gate::is_done_unrecorded(s));
    CHECK(fs::exists(ws_c + "/README.md") && cres.head_sha.size() == 40);
    CHECK(sink.last_outcome("edge:git:clone:mas-bandwidth/nexus") == "ok");
    CHECK(sink.refused > refused_before);
    refused_before = sink.refused;
    s = git.clone(emma, CloneRequest{bare, repo, ws_c, "main", "", ""}, cres);
    CHECK(!s.ok() && !audit_gate::is_done_unrecorded(s));
    CHECK(s.os_error == 128);
    CHECK(sink.last_outcome("edge:git:clone:mas-bandwidth/nexus") == "failed");
    CHECK(sink.refused > refused_before);  // the failing git's exit went through poll, and its record was refused
    sink.fail_when = [](const AuditRecord&) { return false; };

    // 2. fetch: the remote moves on; intent refused: no network fetch runs and the workspace's tracking ref stays.
    commit_file(git_bin, seed, "README.md", "second");
    CHECK(run_git(git_bin, {"-C", seed, "push", "-q", "origin", "HEAD:main"}) == 0);
    const std::string remote_main = read_ref(git_bin, bare, "refs/heads/main");
    const std::string ws_b_git = ws_b + "/.git";
    const std::string tracked_before = read_ref(git_bin, ws_b_git, "refs/remotes/origin/main");
    CHECK(!remote_main.empty() && !tracked_before.empty() && remote_main != tracked_before);
    FetchRequest fr{ws_b, repo, bare, "origin", "main"};
    sink.fail_when = fail_on("edge:git:fetch:", "intent");
    s = git.fetch(emma, fr);
    CHECK(!s.ok());
    CHECK(contains(s.what, "git fetch: audit not written (") && contains(s.what, "); not done"));
    CHECK(wall.ran({"fetch", bare}) == 0);
    CHECK(read_ref(git_bin, ws_b_git, "refs/remotes/origin/main") == tracked_before);

    // fetch: outcome refused: the network fetch ran, the caller is told, and the workspace is not updated from it.
    sink.fail_when = fail_on("edge:git:fetch:", "ok");
    s = git.fetch(emma, fr);
    CHECK(!s.ok());
    CHECK(contains(s.what, "git fetch: done, but its outcome audit record was not written"));
    CHECK(wall.ran({"fetch", bare}) == 1);
    CHECK(sink.has("edge:git:fetch:mas-bandwidth/nexus", "intent"));

    sink.fail_when = [](const AuditRecord&) { return false; };
    CHECK_OK(git.fetch(emma, fr));
    CHECK(read_ref(git_bin, ws_b_git, "refs/remotes/origin/main") == remote_main);

    // 3. push: a new branch; intent refused: git push never runs and the remote has no such branch.
    CHECK(run_git(git_bin, {"-C", ws_b, "config", "user.name", "Emma"}) == 0);
    CHECK(run_git(git_bin, {"-C", ws_b, "config", "user.email", "emma@example.com"}) == 0);
    CHECK(run_git(git_bin, {"-C", ws_b, "checkout", "-q", "-B", "feat/audit", "origin/main"}) == 0);
    commit_file(git_bin, ws_b, "edge.txt", "edge work");
    PushRequest pr{ws_b, repo, "origin", bare, "feat/audit", false, false};
    PushResult pres;
    sink.fail_when = fail_on("edge:git:push:", "intent");
    s = git.push(emma, pr, pres);
    CHECK(!s.ok());
    CHECK(contains(s.what, "git push: audit not written (") && contains(s.what, "); not done"));
    CHECK(wall.ran({"push", bare}) == 0);
    CHECK(read_ref(git_bin, bare, "refs/heads/feat/audit").empty());

    // push: outcome refused: the branch landed, the caller is told, the intent stands.
    sink.fail_when = fail_on("edge:git:push:", "ok");
    s = git.push(emma, pr, pres);
    CHECK(!s.ok());
    CHECK(contains(s.what, "git push: done, but its outcome audit record was not written"));
    CHECK(wall.ran({"push", bare}) == 1);
    CHECK(read_ref(git_bin, bare, "refs/heads/feat/audit") == read_ref(git_bin, ws_b_git, "HEAD"));
    CHECK(sink.has("edge:git:push:mas-bandwidth/nexus", "intent"));

    // "exited" records refused: a push the remote rejects (a pre-receive hook exits 1) is recorded failed and told as a
    // failure; once the hook is gone the same kind of push lands, is recorded ok, and is told unrecorded.
    const std::string hook = bare + "/hooks/pre-receive";
    {
        std::ofstream h(hook);
        h << "#!/bin/sh\necho rejected-by-hook >&2\nexit 1\n";
    }
    fs::permissions(hook, fs::perms::owner_all | fs::perms::group_read | fs::perms::group_exec);
    CHECK(run_git(git_bin, {"-C", ws_b, "checkout", "-q", "-B", "feat/exitrec", "origin/main"}) == 0);
    commit_file(git_bin, ws_b, "exitrec.txt", "exit record");
    PushRequest pr2{ws_b, repo, "origin", bare, "feat/exitrec", false, false};
    sink.fail_when = exited_only;
    refused_before = sink.refused;
    s = git.push(emma, pr2, pres);
    CHECK(!s.ok() && !audit_gate::is_done_unrecorded(s));
    CHECK(sink.last_outcome("edge:git:push:mas-bandwidth/nexus") == "failed");
    CHECK(read_ref(git_bin, bare, "refs/heads/feat/exitrec").empty());
    CHECK(sink.refused > refused_before);
    fs::remove(hook);
    s = git.push(emma, pr2, pres);
    CHECK(audit_gate::is_done_unrecorded(s));
    CHECK(sink.last_outcome("edge:git:push:mas-bandwidth/nexus") == "ok");
    CHECK(read_ref(git_bin, bare, "refs/heads/feat/exitrec") == read_ref(git_bin, ws_b_git, "HEAD"));
    CHECK(pres.head_sha == read_ref(git_bin, ws_b_git, "HEAD"));
    sink.fail_when = [](const AuditRecord&) { return false; };

    // A push refusal (protected branch) whose record is refused still refuses, and git push never runs.
    pol.push_guard.enabled = true;
    GitEngine guarded(jobs, clock, audit, pol);
    // (Only the refusal record fails: the job manager's own spawn record must be written for HEAD to be read first.)
    sink.fail_when = [](const AuditRecord& r) { return r.kind == AuditKind::capability_refused; };
    const int pushes = wall.ran({"push", bare});
    s = guarded.push(emma, PushRequest{ws_b, repo, "origin", bare, "main", false, false}, pres);
    CHECK_REFUSED(s, Code::invalid);
    CHECK(contains(s.what, "protected branch") && contains(s.what, "; audit not written: "));
    CHECK(wall.ran({"push", bare}) == pushes);

    CHECK_OK(held.shutdown());
}

void bench_deal_fails_closed(const std::string& git_bin) {
    phase("bench_deal_fails_closed");
    const std::string base = (fs::current_path() / "work_audit_bench").lexically_normal().string();
    fs::remove_all(base);
    fs::create_directories(base + "/worktrees");
    const std::string repo_dir = base + "/repo";
    CHECK(run_git(git_bin, {"init", "-q", "-b", "main", repo_dir}) == 0);
    CHECK(run_git(git_bin, {"-C", repo_dir, "config", "user.name", "Base"}) == 0);
    CHECK(run_git(git_bin, {"-C", repo_dir, "config", "user.email", "base@example.com"}) == 0);
    fs::create_directories(repo_dir + "/app/edges");
    commit_file(git_bin, repo_dir, "app/edges/allowed.txt", "base");

    ManualClock clock{1700053000};
    FailingAuditSink sink;
    sink.fail_when = [](const AuditRecord&) { return false; };
    AuditLog audit(clock, &sink);
    AllowAllCaps caps;
    RecordingWall wall;
    nexus::core::held::Manager held;
    CHECK_OK(held.open());
    nexus::core::held::Epoch ep = 0;
    CHECK_OK(held.begin_app(ep));
    JobManager jobs(held, clock, audit, nullptr, &caps, &wall);
    ReservePool reserve(clock, audit, nullptr, &caps);
    GitPolicy gpol;
    gpol.pinned_git_path = git_bin;
    gpol.wall.profile_id = "git-wall";
    GitEngine git(jobs, clock, audit, gpol);
    BenchConfig bcfg;
    bcfg.machine_name = "vision";
    bcfg.worker_wall.profile_id = "bench-wall";
    BenchWorker worker(git, jobs, reserve, clock, audit, bcfg);

    CallerIdentity emma{"emma", "EMMA", AiOwner::glenn, "sb", "mas-bandwidth"};
    const std::string marker = base + "/card-ran";
    WorkDealRequest deal{"d-audit", "c-audit", emma, {"TLSv1.3", "X25519MLKEM768", "TLS_AES_256_GCM_SHA384", true},
                         RepoRef{"mas-bandwidth", "nexus"}, repo_dir, "", "main", "deal/audit", base + "/worktrees",
                         {"/usr/bin/touch", marker}, {"app/edges/"}, 1, false, 60};
    WorkDealResult res;

    // Intent refused: the card's command never runs, its worktree is removed and its slot released.
    sink.fail_when = fail_on("edge:bench:", "intent");
    Status s = worker.run_deal(deal, res);
    CHECK(!s.ok());
    CHECK(contains(s.what, "bench d-audit: audit not written (") && contains(s.what, "); not done"));
    CHECK(res.verdict == Verdict::refused && res.reason == s.what);
    CHECK(wall.ran({"/usr/bin/touch"}) == 0);
    CHECK(!fs::exists(marker));
    CHECK(!fs::exists(base + "/worktrees/deal-d-audit"));
    CHECK(reserve.active_leases().empty());

    // Outcome refused: the command ran, the verdict is kept, and the caller is told the record failed.
    sink.fail_when = fail_on("edge:bench:", "PASS");
    s = worker.run_deal(deal, res);
    CHECK(!s.ok());
    CHECK(contains(s.what, "bench d-audit: done, but its outcome audit record was not written"));
    CHECK(wall.ran({"/usr/bin/touch"}) == 1);
    CHECK(fs::exists(marker));
    CHECK(res.verdict == Verdict::pass);
    CHECK(sink.has("edge:bench:d-audit", "intent"));
    CHECK(reserve.active_leases().empty());

    // A working sink: the deal passes, intent then PASS.
    sink.fail_when = [](const AuditRecord&) { return false; };
    fs::remove(marker);
    CHECK_OK(worker.run_deal(deal, res));
    CHECK(res.verdict == Verdict::pass && fs::exists(marker));
    CHECK(sink.has("edge:bench:d-audit", "PASS"));

    // A refusal (classical channel TLS) whose record is refused still refuses, before any slot or command.
    sink.fail_when = [](const AuditRecord&) { return true; };
    WorkDealRequest classical = deal;
    classical.channel_tls.kex_group = "X25519";
    const int runs = wall.ran({"/usr/bin/touch"});
    s = worker.run_deal(classical, res);
    CHECK_REFUSED(s, Code::invalid);
    CHECK(contains(s.what, "; audit not written: "));
    CHECK(res.verdict == Verdict::refused);
    CHECK(wall.ran({"/usr/bin/touch"}) == runs);

    CHECK_OK(held.shutdown());
}

// A job's exit record refused: the job ran, and its exit code and output are kept, with the failed record told beside
// them (audit_gate::is_done_unrecorded), never in their place. seq writes more than a pipe holds, so it is still
// running when the engine lends its outputs and its exit is seen by poll, which writes the "exited" record.
void exit_record_refused_keeps_the_outcome(const std::string& git_bin) {
    phase("exit_record_refused_keeps_the_outcome");
    const std::string base = (fs::current_path() / "work_audit_exit").lexically_normal().string();
    fs::remove_all(base);
    fs::create_directories(base + "/worktrees");
    const std::string repo_dir = base + "/repo";
    CHECK(run_git(git_bin, {"init", "-q", "-b", "main", repo_dir}) == 0);
    CHECK(run_git(git_bin, {"-C", repo_dir, "config", "user.name", "Base"}) == 0);
    CHECK(run_git(git_bin, {"-C", repo_dir, "config", "user.email", "base@example.com"}) == 0);
    fs::create_directories(repo_dir + "/app/edges");
    commit_file(git_bin, repo_dir, "app/edges/allowed.txt", "base");

    ManualClock clock{1700054000};
    FailingAuditSink sink;
    sink.fail_when = [](const AuditRecord& r) { return r.kind == AuditKind::job_exit && r.outcome == "exited"; };
    AuditLog audit(clock, &sink);
    AllowAllCaps caps;
    RecordingWall wall;
    nexus::core::held::Manager held;
    CHECK_OK(held.open());
    nexus::core::held::Epoch ep = 0;
    CHECK_OK(held.begin_app(ep));
    JobManager jobs(held, clock, audit, nullptr, &caps, &wall);

    // run_walled_command: the exit code and output stand.
    WallSpec ws;
    ws.profile_id = "edge-wall";
    CommandResult cr;
    Status s = run_walled_command(jobs, clock, "emma", "seq", "s1", {"/usr/bin/seq", "1", "40000"}, base, ws, {}, 60,
                                  nullptr, cr);
    CHECK(audit_gate::is_done_unrecorded(s));
    CHECK(contains(s.what, "job exit: done, but its outcome audit record was not written"));
    CHECK(cr.exit_code == 0 && !cr.timed_out && !cr.signaled);
    CHECK(contains(cr.output, "40000"));
    CHECK(sink.refused >= 1);

    // A bench deal: the finished command is judged PASS, its worktree removed, its outcome recorded, and the failed
    // exit records are told beside the verdict.
    ReservePool reserve(clock, audit, nullptr, &caps);
    GitPolicy gpol;
    gpol.pinned_git_path = git_bin;
    gpol.wall.profile_id = "git-wall";
    GitEngine git(jobs, clock, audit, gpol);
    BenchConfig bcfg;
    bcfg.machine_name = "vision";
    bcfg.worker_wall.profile_id = "bench-wall";
    BenchWorker worker(git, jobs, reserve, clock, audit, bcfg);
    CallerIdentity emma{"emma", "EMMA", AiOwner::glenn, "sb", "mas-bandwidth"};
    WorkDealRequest deal{"d-exit", "c-exit", emma, {"TLSv1.3", "X25519MLKEM768", "TLS_AES_256_GCM_SHA384", true},
                         RepoRef{"mas-bandwidth", "nexus"}, repo_dir, "", "main", "deal/exit", base + "/worktrees",
                         {"/usr/bin/seq", "1", "40000"}, {"app/edges/"}, 1, false, 60};
    WorkDealResult res;
    s = worker.run_deal(deal, res);
    CHECK(res.verdict == Verdict::pass);
    CHECK(res.exit_code == 0 && contains(res.log_tail, "40000"));
    CHECK(audit_gate::is_done_unrecorded(s));
    CHECK(sink.has("edge:bench:d-exit", "PASS"));
    CHECK(!fs::exists(base + "/worktrees/deal-d-exit"));
    CHECK(reserve.active_leases().empty());

    // Cleanup in a log outage: git cannot be run to remove the worktree (its job's intent is refused), so the
    // directory is removed without git and the caller told; a retry of the same deal then works.
    sink.fail_when = [](const AuditRecord& r) {
        return r.kind == AuditKind::job_spawn && r.outcome == "intent" &&
               r.detail.find("name=git-worktree-rm") != std::string::npos;
    };
    s = worker.run_deal(deal, res);
    CHECK(res.verdict == Verdict::pass);
    CHECK(!fs::exists(base + "/worktrees/deal-d-exit"));
    CHECK(contains(s.what, "bench d-exit cleanup: done"));
    sink.fail_when = [](const AuditRecord&) { return false; };
    CHECK_OK(worker.run_deal(deal, res));
    CHECK(res.verdict == Verdict::pass);
    CHECK(!fs::exists(base + "/worktrees/deal-d-exit"));

    CHECK_OK(held.shutdown());
}

#endif

}  // namespace

int main() {
    refusals_say_their_record_was_not_written();
    forge_writes_fail_closed();
#if !defined(_WIN32)
    std::string git_bin;
    for (const char* p : {"/usr/bin/git", "/opt/homebrew/bin/git", "/usr/local/bin/git"}) {
        if (::access(p, X_OK) == 0) {
            git_bin = p;
            break;
        }
    }
    CHECK(!git_bin.empty());
    if (!git_bin.empty()) {
        git_clone_fetch_push_fail_closed(git_bin);
        bench_deal_fails_closed(git_bin);
        exit_record_refused_keeps_the_outcome(git_bin);
    }
#endif
    return check::finish("app_edges_audit_fail_test");
}
