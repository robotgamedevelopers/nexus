// Row 1.12 (t-sp-ssh-github): nexus_ssh and nexus_github planned by the broker, run through the walled runner, and
// finished by the broker. A manual AsyncJobCoordinator, a fake seat wall and a fake process backend: no process, no
// real clock, no socket, no sleep. Every name and path here is made up.
#include "app/broker/mcp_server.h"
#include "app/engine/broker_walled_run.h"

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#if !defined(_WIN32)
#include <sys/stat.h>
#endif

namespace fs = std::filesystem;
using namespace nexus::app;
using namespace nexus::app::broker;
using engine::AsyncConnectionTag;
using engine::AsyncJobCoordinator;
using engine::WalledBackendCallbacks;
using engine::WalledBackendOutcome;
using engine::WalledPreparedSpawn;
using engine::WalledProcessRunner;
using engine::WalledRunnerConfig;
using engine::WalledRunResult;
using engine::WalledSeatConfig;
using engine::WalledStreamKind;
using nexus::core::platform::Status;

namespace {

int g_failures = 0;
#define CHECK(cond)                                                                       \
    do {                                                                                  \
        if (!(cond)) {                                                                    \
            std::fprintf(stderr, "CHECK failed at %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            ++g_failures;                                                                 \
        }                                                                                 \
    } while (0)

bool contains(const std::string& hay, const std::string& needle) { return hay.find(needle) != std::string::npos; }

struct ScopedTempDir {
    fs::path path;
    ScopedTempDir() {
        static std::atomic<std::uint64_t> seq{0};
        path = fs::temp_directory_path() /
               ("nx_broker_walled_run_" + std::to_string(nexus::core::platform::current_process_id()) + "_" +
                std::to_string(seq.fetch_add(1) + 1));
        std::error_code ec;
        fs::remove_all(path, ec);
        fs::create_directories(path, ec);
#if !defined(_WIN32)
        (void)::chmod(path.c_str(), 0700);
#endif
    }
    ~ScopedTempDir() {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
};

class FakeSeatWall final : public engine::SeatWallBuilder {
public:
    mutable int calls = 0;
    mutable int broker_calls = 0;
    mutable engine::BrokerWallRequest last_broker;
    Status wrap_broker_argv(const engine::BrokerWallRequest& req, std::vector<std::string>& argv,
                            std::vector<std::string>&, std::vector<int>&) const override {
        ++broker_calls;
        last_broker = req;
        argv.insert(argv.begin(), "/fake/broker-wall");
        return Status{};
    }
    Status wrap_seat_argv(const engine::SeatWallRequest& req, std::vector<std::string>& argv,
                          std::vector<std::string>&, std::vector<int>&) const override {
        ++calls;
        std::vector<std::string> wrapped = {"/fake/wall", "--seat", req.seat_name, "--"};
        wrapped.insert(wrapped.end(), argv.begin(), argv.end());
        argv = std::move(wrapped);
        return Status{};
    }
};

class FakeBackend final : public engine::WalledProcessBackend {
public:
    struct Script {
        int exit_code = 0;
        bool signaled = false;
        bool timed_out = false;
        std::vector<std::pair<WalledStreamKind, std::string>> chunks;
    };
    Script next;
    int calls = 0;
    WalledPreparedSpawn last;
    std::map<std::string, std::string> last_secrets;
    std::uint64_t last_deadline_ms = 0;
    std::string staged_seen;           // what a copy_to's scratch payload held while the program ran
    std::string write_payload;         // what a copy_from's "scp" leaves in the scratch payload

    Status execute(const WalledPreparedSpawn& prepared,
                   const std::vector<std::pair<std::string, vault::SecretBytes>>& secrets, std::uint64_t deadline_ms,
                   const std::atomic<bool>&, const WalledBackendCallbacks& cb, WalledBackendOutcome& out) override {
        ++calls;
        last = prepared;
        last_deadline_ms = deadline_ms;
        last_secrets.clear();
        for (const auto& [k, v] : secrets) last_secrets[k] = std::string(v.view_utf8());
        staged_seen.clear();
        if (!prepared.scratch_dir.empty()) {
            std::ifstream in(fs::path(prepared.scratch_dir) / "payload");
            std::getline(in, staged_seen);
            if (!write_payload.empty()) std::ofstream(fs::path(prepared.scratch_dir) / "payload") << write_payload;
        }
        if (cb.on_spawned) cb.on_spawned();
        out.launched = true;
        for (const auto& [kind, text] : next.chunks) {
            if (cb.on_raw_chunk) cb.on_raw_chunk(kind, text);
        }
        out.timed_out = next.timed_out;
        out.signaled = next.signaled;
        out.exit_code = next.exit_code;
        return Status{};
    }
};

// A token no structural pattern catches: only the runner's per-run redactor can hide it.
const char* const kFakeToken = "fixture-gh-credential-7f3a9c21e5";

struct Rig {
    ScopedTempDir tmp;
    std::string gh_dir;
    std::string work_root;
    std::uint64_t now_ms = 5000;
    AsyncJobCoordinator coord{/*manual_executor=*/true};
    AsyncConnectionTag conn;
    AsyncConnectionTag seen_conn;
    FakeSeatWall wall;
    std::shared_ptr<FakeBackend> backend = std::make_shared<FakeBackend>();
    std::unique_ptr<WalledProcessRunner> runner;
    std::unique_ptr<McpServer> srv;
    bool token_in_vault = true;
    int lookups = 0;

    Rig() {
        const fs::path state = tmp.path / "state";
        const fs::path broker_dir = tmp.path / "broker";
        const fs::path gh = broker_dir / "gh";
        const fs::path ssh = broker_dir / "ssh";
        std::error_code ec;
        for (const fs::path& p : {state / "work" / "ada", state / "work" / "bo", gh, ssh}) fs::create_directories(p, ec);
#if !defined(_WIN32)
        (void)::chmod(broker_dir.c_str(), 0700);
        (void)::chmod(gh.c_str(), 0700);
        (void)::chmod(ssh.c_str(), 0700);
#endif
        work_root = (state / "work").string();
        gh_dir = gh.string();
        conn = coord.open_connection(7);

        WalledRunnerConfig wcfg;
        wcfg.state_dir = state.string();
        wcfg.wall_builder = &wall;
        wcfg.backend = backend;
        wcfg.clock_ms = [this]() { return now_ms; };
        wcfg.broker_root = broker_dir.string();
        const std::string work = (state / "work").string();
        wcfg.seat_lookup = [this, work](std::string_view ai, AsyncConnectionTag tag) -> std::optional<WalledSeatConfig> {
            seen_conn = tag;
            WalledSeatConfig sc;
            sc.seat_name = std::string(ai);
            sc.session_id = "s-" + std::string(ai);
            if (ai == "ada") {
                sc.is_admin = true;
            } else if (ai != "bo") {
                return std::nullopt;
            }
            sc.rw_roots = {work + "/" + std::string(ai)};
            return sc;
        };
        runner = std::make_unique<WalledProcessRunner>(coord, std::move(wcfg));

        BrokerConfig cfg;
        cfg.directory.owner = "pat";
        cfg.directory.github_config_dir = gh_dir;
        cfg.directory.github_secret_name = "GH_TOKEN";
        cfg.directory.github_program = "/fake/bin/gh";
        cfg.directory.known_hosts_path = (ssh / "known_hosts").string();
        cfg.directory.ai_work_root_base = (state / "work").string();
        cfg.directory.broker_agent_socket = (broker_dir / "agent.sock").string();
        cfg.directory.ssh_hosts["bench1"] = {"bench1", "100.64.0.9", "bench1", "", AccessDomain::robotgamedevelopers};
        cfg.directory.supported_ssh_key_algorithms = {"ssh-ed25519", "ssh-ed25519-cert-v01@openssh.com"};
        cfg.inherited_env = {"PATH=/usr/bin", "GH_TOKEN=host-token-must-not-pass", "SSH_AUTH_SOCK=/x/agent"};
        cfg.clock_ms = [this]() { return now_ms; };
        cfg.broker_run = [this](const CallerContext& caller, const BrokerRunPlan& plan, BrokerRunDone done,
                                std::string& why) {
            const engine::BrokerSecretLookup lookup = [this](std::string_view name, vault::SecretBytes& out,
                                                             std::string& lwhy) {
                ++lookups;
                if (!token_in_vault || name != "GH_TOKEN") {
                    lwhy = "not found";
                    return false;
                }
                out.assign_utf8(kFakeToken);
                return true;
            };
            return engine::submit_broker_run(*runner, conn, caller, plan, lookup, std::move(done), why);
        };
        srv = std::make_unique<McpServer>(std::move(cfg));
    }

    // One tools/call; the deferred reply, after the manual executor runs the job and the loop drains it.
    std::string call(const CallerContext& caller, int id, const std::string& tool, const std::string& args,
                     bool& deferred) {
        std::optional<std::string> late;
        const std::string rpc = "{\"jsonrpc\":\"2.0\",\"id\":" + std::to_string(id) +
                                ",\"method\":\"tools/call\",\"params\":{\"name\":\"" + tool +
                                "\",\"arguments\":" + args + "}}";
        const std::string now = srv->handle_json(caller, rpc, [&late](std::string s) { late = std::move(s); });
        deferred = now.empty();
        if (!deferred) return now;
        int steps = 0;
        while (!late.has_value() && steps++ < 8) {
            (void)coord.run_next_manual_work();
            (void)coord.drain_completions();
        }
        return late.value_or(std::string());
    }
};

std::string reply_text(const std::string& rpc_reply, bool& is_error) {
    JsonValue doc;
    std::string why;
    is_error = false;
    if (!parse_json(rpc_reply, doc, why)) return {};
    const JsonValue* res = doc.find("result");
    if (res == nullptr) return {};
    res->get_bool("isError", is_error);
    const JsonValue* content = res->find("content");
    if (content == nullptr || !content->is_array() || content->array_val.empty()) return {};
    std::string txt;
    content->array_val[0].get_string("text", txt);
    return txt;
}

CallerContext caller_named(const std::string& ai) {
    CallerContext c;
    c.ai_name = ai;
    c.owner = "pat";
    c.workspace_org = "robotgamedevelopers";
    c.session_id = "s-" + ai;
    return c;
}

bool any_holds(const std::vector<std::string>& items, const std::string& needle) {
    for (const std::string& s : items) {
        if (contains(s, needle)) return true;
    }
    return false;
}

// nexus_github for the admin: deferred, run unwalled as gh with the token in its environment only, the token
// redacted from what gh printed, and a deadline of the AI's own timeoutSeconds past the old 3600 s cap.
void test_github_admin_token_injected_redacted_no_cap() {
    Rig rig;
    rig.backend->next.chunks = {{WalledStreamKind::Stdout, std::string("pr 42 open, token ") + kFakeToken + "\n"},
                                {WalledStreamKind::Stderr, std::string("warn ") + kFakeToken + "\n"}};
    bool deferred = false, is_err = false;
    const std::string reply = rig.call(caller_named("ada"), 1, "nexus_github",
                                       R"({"args":["pr","view","42","--repo","robotgamedevelopers/nexus"],"timeoutSeconds":7200})",
                                       deferred);
    const std::string text = reply_text(reply, is_err);
    CHECK(deferred);
    CHECK(!is_err);
    CHECK(rig.backend->calls == 1);
    CHECK(rig.lookups == 1);
    // The broker's own run, walled for the admin too: its own wall, no seat wall, gh's config granted read-only.
    CHECK(rig.wall.calls == 0 && rig.wall.broker_calls == 1);
    CHECK(!rig.backend->last.unwalled);
    CHECK(rig.backend->last.argv.size() == 7 && rig.backend->last.argv[0] == "/fake/broker-wall" &&
          rig.backend->last.argv[1] == "/fake/bin/gh" && rig.backend->last.argv[2] == "pr");
    CHECK(rig.wall.last_broker.read_dirs.size() == 1 && contains(rig.wall.last_broker.read_dirs[0], "/broker/gh"));
    CHECK(rig.wall.last_broker.net_tcp == std::vector<std::string>{"443"});
    CHECK(contains(rig.backend->last.working_directory, "/broker/runs/ada-"));
    // The token reaches gh only as an injected secret: never in argv, never in the planned environment.
    CHECK(rig.backend->last_secrets.size() == 1 && rig.backend->last_secrets["GH_TOKEN"] == kFakeToken);
    CHECK(!any_holds(rig.backend->last.argv, kFakeToken));
    CHECK(!any_holds(rig.backend->last.base_environment, kFakeToken));
    CHECK(!any_holds(rig.backend->last.base_environment, "host-token-must-not-pass"));
    CHECK(!any_holds(rig.backend->last.base_environment, "NEXUS_GITHUB_TOKEN_KEY"));
    CHECK(any_holds(rig.backend->last.base_environment, "GH_CONFIG_DIR="));
    // Redacted on both streams by the runner's own redactor.
    CHECK(!contains(text, kFakeToken));
    CHECK(contains(text, "pr 42 open, token <GH_TOKEN>"));
    CHECK(contains(text, "warn <GH_TOKEN>"));
    CHECK(!contains(reply, kFakeToken));
    // 7200 s is the AI's own: no 3600 s cap.
    CHECK(rig.backend->last_deadline_ms == 5000ULL + 7200ULL * 1000ULL);
    // The run was for the caller the transport bound, on its connection.
    CHECK(rig.seen_conn.connection_id == rig.conn.connection_id && rig.seen_conn.generation == rig.conn.generation);
}

// A timeoutSeconds past FOREVER (about 68 years) is the same as none and is never an error (v1 served.deadline);
// 0 is refused with v1's words; the default is 600 s.
void test_github_timeout_bounds_as_v1() {
    Rig rig;
    bool deferred = false, is_err = false;
    (void)rig.call(caller_named("ada"), 1, "nexus_github",
                   R"({"args":["pr","list","--repo","robotgamedevelopers/nexus"],"timeoutSeconds":900000000000})", deferred);
    CHECK(deferred);
    CHECK(rig.backend->last_deadline_ms == 5000ULL + 2147483647ULL * 1000ULL);

    (void)rig.call(caller_named("ada"), 2, "nexus_github", R"({"args":["pr","list","--repo","robotgamedevelopers/nexus"]})",
                   deferred);
    CHECK(deferred);
    CHECK(rig.backend->last_deadline_ms == 5000ULL + 600ULL * 1000ULL);

    const int before = rig.backend->calls;
    const std::string zero = reply_text(
        rig.call(caller_named("ada"), 3, "nexus_github", R"({"args":["pr","list"],"timeoutSeconds":0})", deferred), is_err);
    CHECK(!deferred && is_err);
    CHECK(contains(zero, "timeoutSeconds is a whole number of seconds, 1 or more (any length you want; there is no upper limit)."));
    const std::string text = reply_text(
        rig.call(caller_named("ada"), 4, "nexus_github", R"({"args":["pr","list"],"timeoutSeconds":"10"})", deferred), is_err);
    CHECK(!deferred && is_err && contains(text, "timeoutSeconds is a whole number"));
    CHECK(rig.backend->calls == before);
}

// A gh the deadline stopped answers with v1's timed-out words, naming the limit it had.
void test_github_timed_out_words() {
    Rig rig;
    rig.backend->next.timed_out = true;
    rig.backend->next.exit_code = -1;
    bool deferred = false, is_err = false;
    const std::string text = reply_text(
        rig.call(caller_named("ada"), 1, "nexus_github",
                 R"({"args":["run","watch","123","--repo","robotgamedevelopers/nexus"],"timeoutSeconds":4000})", deferred),
        is_err);
    CHECK(deferred && is_err);
    CHECK(contains(text, "Timed out after 4000 s (the limit), killed: nexus_github run watch was stopped when its "
                         "timeoutSeconds ran out."));
}

// No token in the server's vault: refused at once, nothing runs, and the answer says which secret is missing.
void test_github_without_token_runs_nothing() {
    Rig rig;
    rig.token_in_vault = false;
    bool deferred = false, is_err = false;
    const std::string text = reply_text(
        rig.call(caller_named("ada"), 1, "nexus_github", R"({"args":["pr","list","--repo","robotgamedevelopers/nexus"]})",
                 deferred),
        is_err);
    CHECK(!deferred && is_err);
    CHECK(contains(text, "GH_TOKEN") && contains(text, "vault"));
    CHECK(rig.backend->calls == 0);
}

// A non-admin's nexus_github works as in v1: the broker's own run, never the seat's wall or roots, the token
// injected and redacted, and the scratch directory gone afterwards.
void test_github_non_admin_runs_as_broker() {
    Rig rig;
    rig.backend->next.chunks = {{WalledStreamKind::Stdout, std::string("rows ") + kFakeToken + "\n"}};
    bool deferred = false, is_err = false;
    const std::string text = reply_text(
        rig.call(caller_named("bo"), 1, "nexus_github", R"({"args":["pr","list","--repo","robotgamedevelopers/nexus"]})",
                 deferred),
        is_err);
    CHECK(deferred && !is_err);
    CHECK(rig.backend->calls == 1 && rig.wall.calls == 0 && rig.wall.broker_calls == 1);
    CHECK(rig.wall.last_broker.run_name == "bo");
    for (const std::string& rd : rig.wall.last_broker.read_dirs) CHECK(!contains(rd, "/work/"));
    CHECK(rig.backend->last_secrets["GH_TOKEN"] == kFakeToken);
    CHECK(contains(text, "rows <GH_TOKEN>") && !contains(text, kFakeToken));
    std::error_code ec;
    CHECK(!fs::exists(rig.backend->last.scratch_dir, ec));
}

// nexus_ssh copies stage in the run's scratch directory, by the runner's worker: copy_to's file is there while scp
// runs (named relative to the scratch directory, its working directory), and copy_from's lands in the caller's work
// directory after scp exits 0. Nothing of the copy runs at plan time.
void test_ssh_copies_stage_in_scratch() {
    Rig rig;
    std::ofstream(fs::path(rig.work_root) / "bo" / "a.txt") << "local-bytes";
    bool deferred = false, is_err = false;
    (void)reply_text(rig.call(caller_named("bo"), 1, "nexus_ssh",
                              R"({"action":"copy_to","host":"bench1","path":"a.txt","remote":"r/a.txt"})", deferred),
                     is_err);
    CHECK(deferred && !is_err);
    CHECK(rig.backend->staged_seen == "local-bytes");
    CHECK(rig.wall.last_broker.net_tcp == std::vector<std::string>{"22"});
    CHECK(rig.backend->last.argv.size() >= 3);
    const auto& av = rig.backend->last.argv;
    CHECK(av[av.size() - 2] == "payload" && av.back() == "100.64.0.9:r/a.txt");

    rig.backend->write_payload = "remote-bytes";
    (void)reply_text(rig.call(caller_named("bo"), 2, "nexus_ssh",
                              R"({"action":"copy_from","host":"bench1","path":"b.txt","remote":"r/b.txt"})", deferred),
                     is_err);
    CHECK(deferred && !is_err);
    std::string landed;
    std::getline(std::ifstream(fs::path(rig.work_root) / "bo" / "b.txt"), landed);
    CHECK(landed == "remote-bytes");

    // scp failing leaves nothing landed.
    rig.backend->write_payload = "never-lands";
    rig.backend->next.exit_code = 1;
    (void)reply_text(rig.call(caller_named("bo"), 3, "nexus_ssh",
                              R"({"action":"copy_from","host":"bench1","path":"c.txt","remote":"r/c.txt"})", deferred),
                     is_err);
    CHECK(deferred && is_err);
    std::error_code ec;
    CHECK(!fs::exists(fs::path(rig.work_root) / "bo" / "c.txt", ec));
}

// An identity field in the arguments is refused before any plan; an unknown caller seat is refused by the runner.
void test_identity_from_connection_only() {
    Rig rig;
    bool deferred = false, is_err = false;
    (void)reply_text(rig.call(caller_named("ada"), 1, "nexus_github",
                              R"({"args":["pr","list","--repo","robotgamedevelopers/nexus"],"ai":"bo"})", deferred),
                     is_err);
    CHECK(!deferred && is_err);
    (void)reply_text(rig.call(caller_named("ada"), 2, "nexus_ssh",
                              R"({"action":"run","host":"bench1","command":"uname","as":"bo"})", deferred),
                     is_err);
    CHECK(!deferred && is_err);
    const std::string text = reply_text(
        rig.call(caller_named("cy"), 3, "nexus_github", R"({"args":["pr","list","--repo","robotgamedevelopers/nexus"]})",
                 deferred),
        is_err);
    CHECK(!deferred && is_err && contains(text, "REFUSED:"));
    CHECK(rig.backend->calls == 0);
}

// nexus_ssh for the admin: the PQ argv, no secret injected, the job slack on run and wait (0 only looks, still
// bounded), copies stopped at their own seconds, and no ceiling.
void test_ssh_admin_plan_and_deadlines() {
    Rig rig;
    rig.backend->next.chunks = {{WalledStreamKind::Stdout, "JOB_ID:job-9 started\n"}};
    bool deferred = false, is_err = false;
    const std::string text = reply_text(
        rig.call(caller_named("ada"), 1, "nexus_ssh", R"({"action":"run","host":"bench1","command":"make -j8","timeoutSeconds":7200})",
                 deferred),
        is_err);
    CHECK(deferred && !is_err);
    CHECK(rig.backend->calls == 1 && !rig.backend->last.unwalled && rig.wall.broker_calls == 1);
    CHECK(rig.backend->last.argv.size() > 1 && rig.backend->last.argv[1] == "/usr/bin/ssh");
    CHECK(rig.wall.last_broker.read_dirs.size() == 1 && contains(rig.wall.last_broker.read_dirs[0], "/broker/ssh"));
    std::string why;
    CHECK(verify_pq_ssh_argv(rig.backend->last.argv, why));
    CHECK(rig.backend->last.argv.back() == "make -j8");
    CHECK(rig.backend->last_secrets.empty());
    CHECK(!any_holds(rig.backend->last.base_environment, "/x/agent"));
    CHECK(rig.backend->last_deadline_ms == 5000ULL + (7200ULL + 60ULL) * 1000ULL);
    CHECK(contains(text, "nexus_own declared: own-1 for ssh job job-9"));
    CHECK(rig.srv->ledger().list("ada").size() == 1);

    (void)rig.call(caller_named("ada"), 2, "nexus_ssh", R"({"action":"wait","host":"bench1","job":"job-9","timeoutSeconds":0})",
                   deferred);
    CHECK(deferred);
    CHECK(rig.backend->last_deadline_ms == 5000ULL + 60ULL * 1000ULL);
    CHECK(rig.srv->ledger().list("ada").empty());

    (void)rig.call(caller_named("ada"), 3, "nexus_ssh", R"({"action":"run","host":"bench1","command":"true"})", deferred);
    CHECK(deferred);
    CHECK(rig.backend->last_deadline_ms == 5000ULL + (150ULL + 60ULL) * 1000ULL);

    const std::string zero_copy = reply_text(
        rig.call(caller_named("ada"), 4, "nexus_ssh",
                 R"({"action":"copy_to","host":"bench1","path":"a.txt","remote":"b.txt","timeoutSeconds":0})", deferred),
        is_err);
    CHECK(!deferred && is_err && contains(zero_copy, "1 or more"));
}

// A run the deadline cut says so, with the limit it had.
void test_ssh_timed_out_says_limit() {
    Rig rig;
    rig.backend->next.timed_out = true;
    rig.backend->next.exit_code = -1;
    bool deferred = false, is_err = false;
    const std::string text = reply_text(
        rig.call(caller_named("ada"), 1, "nexus_ssh", R"({"action":"wait","host":"bench1","job":"job-1","timeoutSeconds":5000})",
                 deferred),
        is_err);
    CHECK(deferred && is_err);
    CHECK(contains(text, "timed out after 5060 s, the limit"));
    CHECK(contains(text, "there is no upper limit"));
}

// What the broker's finish step reads from each way a run can end.
void test_output_mapping() {
    WalledRunResult r;
    r.launched = false;
    r.error = "wall refused: x";
    auto o = engine::broker_output_from(r);
    CHECK(o.spawn_error == "wall refused: x" && !o.timed_out);

    r = WalledRunResult{};
    r.launched = true;
    r.cancelled = true;
    r.error = "Cancelled";
    o = engine::broker_output_from(r);
    CHECK(o.spawn_error == "Cancelled");

    r = WalledRunResult{};
    r.launched = true;
    r.stopped = true;
    o = engine::broker_output_from(r);
    CHECK(!o.spawn_error.empty());

    r = WalledRunResult{};
    r.launched = true;
    r.timed_out = true;
    r.stdout_text = "partial";
    o = engine::broker_output_from(r);
    CHECK(o.timed_out && o.exit_code == -1 && o.stdout_text == "partial" && o.spawn_error.empty());

    r = WalledRunResult{};
    r.launched = true;
    r.signaled = true;
    r.exit_code = 9;
    o = engine::broker_output_from(r);
    CHECK(o.exit_code == 137 && o.spawn_error.empty());

    r = WalledRunResult{};
    r.launched = true;
    r.exit_code = 3;
    r.stdout_text = "o";
    r.stderr_text = "e";
    o = engine::broker_output_from(r);
    CHECK(o.exit_code == 3 && o.stdout_text == "o" && o.stderr_text == "e");
}

// The synchronous path (the standalone broker) keeps working and drops the cap too; its plan names the token.
class RecordingRunner final : public ProcessRunner {
public:
    std::vector<CommandSpec> specs;
    std::vector<int> seconds;
    CommandOutput next;
    CommandOutput run(const CommandSpec& spec, int timeout_seconds, std::string_view) override {
        specs.push_back(spec);
        seconds.push_back(timeout_seconds);
        return next;
    }
};

void test_sync_path_and_plan() {
    ScopedTempDir tmp;
    const fs::path gh = tmp.path / "gh";
    std::error_code ec;
    fs::create_directories(gh, ec);
#if !defined(_WIN32)
    (void)::chmod(gh.c_str(), 0700);
#endif
    BrokerDirectory dir;
    dir.owner = "pat";
    dir.github_config_dir = gh.string();
    dir.github_secret_name = "GH_VAULT_NAME";
    dir.github_program = "/fake/bin/gh";
    DefaultPolicyEvaluator policy(dir);
    const CallerContext ada = caller_named("ada");

    JsonValue args;
    std::string why;
    CHECK(parse_json(R"({"args":["issue","list","--repo","robotgamedevelopers/nexus"],"timeoutSeconds":86400})", args, why));
    const BrokerRunPlan plan = plan_github(ada, args, policy, dir, {"PATH=/usr/bin"});
    CHECK(plan.ready);
    CHECK(plan.timeout_ms == 86400ULL * 1000ULL);
    CHECK(plan.secret_env.size() == 1 && plan.secret_env[0].first == "GH_TOKEN" &&
          plan.secret_env[0].second == "GH_VAULT_NAME");
    CHECK(!plan.spec.argv.empty() && plan.spec.argv[0] == "/fake/bin/gh");
    CHECK(!any_holds(plan.spec.env, "NEXUS_GITHUB_TOKEN_KEY"));
    CHECK(any_holds(plan.spec.env, "GH_NO_UPDATE_NOTIFIER=1"));

    RecordingRunner runner;
    runner.next.exit_code = 0;
    runner.next.stdout_text = "ok";
    const BrokerInfraResult r = handle_github(ada, args, policy, dir, runner, {"PATH=/usr/bin"});
    CHECK(r.ok && r.text == "ok");
    CHECK(runner.seconds.size() == 1 && runner.seconds[0] == 86400);

    CHECK(parse_json(R"({"args":["issue","list"],"timeoutSeconds":-1})", args, why));
    const BrokerRunPlan bad = plan_github(ada, args, policy, dir, {});
    CHECK(!bad.ready && bad.refusal.refused);
}

}  // namespace

int main() {
    test_github_admin_token_injected_redacted_no_cap();
    test_github_timeout_bounds_as_v1();
    test_github_timed_out_words();
    test_github_without_token_runs_nothing();
    test_github_non_admin_runs_as_broker();
    test_ssh_copies_stage_in_scratch();
    test_identity_from_connection_only();
    test_ssh_admin_plan_and_deadlines();
    test_ssh_timed_out_says_limit();
    test_output_mapping();
    test_sync_path_and_plan();
    if (g_failures != 0) {
        std::fprintf(stderr, "broker_walled_run_test: %d check(s) failed\n", g_failures);
        return 1;
    }
    std::printf("broker walled run ok\n");
    return 0;
}
