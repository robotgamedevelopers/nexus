// Row 1.12 (t-sp-ssh-github): nexus_ssh and nexus_github planned by the broker, run through the walled runner, and
// finished by the broker. A manual AsyncJobCoordinator, a fake seat wall and a fake process backend: no process, no
// real clock, no socket, no sleep. Every name and path here is made up.
#include "app/broker/confined_io.h"
#include "app/broker/mcp_server.h"
#include "app/engine/broker_walled_run.h"
#include "app/broker/ssh_job.h"
#include "app/broker/ssh_login.h"

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <functional>
#include <iterator>
#include <fstream>
#include <map>
#include <mutex>
#include <set>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#if !defined(_WIN32)
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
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
    std::function<void()> meanwhile;  // while the program runs, after it has printed
    std::function<void()> before;     // when the backend has the run and has not started its program
    bool returning = false;           // `meanwhile` is as the backend returns: its handle on the program is let go of
    bool no_launch = false;
    std::string hosts_seen, config_seen;  // gh's own files as it would read them
    unsigned hosts_mode = 0;
    std::uint64_t last_deadline_ms = 0;
    std::string staged_name;           // the staged copy_to file: its name and mode
    unsigned staged_mode = 0;
    std::string staged_seen;           // what a copy_to's scratch payload held while the program ran
    std::string write_payload;         // what a copy_from's "scp" leaves in the scratch payload
    std::string key_seen;              // the run's key file as the program would read it (part 5)
    unsigned key_mode = 0;
    bool key_sealed = false;

    Status execute(const WalledPreparedSpawn& prepared,
                   const std::vector<std::pair<std::string, vault::SecretBytes>>& secrets, std::uint64_t deadline_ms,
                   const std::atomic<bool>& cancel, const WalledBackendCallbacks& cb, WalledBackendOutcome& out) override {
        ++calls;
        last = prepared;
        last_deadline_ms = deadline_ms;
        last_secrets.clear();
        for (const auto& [k, v] : secrets) last_secrets[k] = std::string(v.view_utf8());
        staged_seen.clear();
        key_seen.clear();
        const auto whole = [&prepared](const char* name) {
            std::ifstream in(prepared.scratch_dir + "/" + name, std::ios::binary);
            return std::string(std::istreambuf_iterator<char>(in), {});
        };
        hosts_seen = whole("hosts.yml");
        config_seen = whole("config.yml");
#if !defined(_WIN32)
        struct stat hosts {};
        hosts_mode = ::stat((prepared.scratch_dir + "/hosts.yml").c_str(), &hosts) == 0 ? hosts.st_mode & 0777 : 0;
#endif
        key_mode = 0;
        key_sealed = false;
#if defined(__linux__)
        if (prepared.key_parent_fd >= 0) {
            char buf[4096];
            const ssize_t n = ::pread(prepared.key_parent_fd, buf, sizeof buf, 0);
            if (n > 0) key_seen.assign(buf, static_cast<std::size_t>(n));
            struct stat st{};
            if (::fstat(prepared.key_parent_fd, &st) == 0) key_mode = st.st_mode & 0777;
            const int seals = ::fcntl(prepared.key_parent_fd, F_GET_SEALS);
            key_sealed = seals >= 0 && (seals & F_SEAL_WRITE) && (seals & F_SEAL_SEAL);
        }
#elif !defined(_WIN32)
        if (!prepared.key_file.empty()) {
            std::ifstream in(prepared.key_file, std::ios::binary);
            key_seen.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
            struct stat st{};
            if (::stat(prepared.key_file.c_str(), &st) == 0) key_mode = st.st_mode & 0777;
        }
#endif
        if (!prepared.scratch_dir.empty()) {
            std::ifstream in(fs::path(prepared.scratch_dir) / "payload");
            std::getline(in, staged_seen);
            staged_name.clear();
            std::error_code ec;
            for (const auto& e : fs::directory_iterator(fs::path(prepared.scratch_dir) / "copy", ec)) {
                std::ifstream copy(e.path());
                std::getline(copy, staged_seen);
                staged_name = e.path().filename().string();
                staged_mode = static_cast<unsigned>(e.status().permissions()) & 07777u;
            }
            if (!write_payload.empty()) std::ofstream(fs::path(prepared.scratch_dir) / "payload") << write_payload;
        }
        if (before) before();
        if (no_launch) return Status{nexus::core::platform::Code::os, 0, "the program could not be started"};
        if (cb.on_spawned) cb.on_spawned();
        out.launched = true;
        for (const auto& [kind, text] : next.chunks) {
            if (cb.on_raw_chunk) cb.on_raw_chunk(kind, text);
        }
        if (meanwhile) {
            if (cb.register_live_cancel) (void)cb.register_live_cancel([] {});
            if (returning && cb.clear_live_cancel) cb.clear_live_cancel();
            meanwhile();
        }
        out.cancelled = cancel.load();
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
    bool message = false;  // a message of the person's waits behind the turn
    std::vector<std::string> log;
    engine::LiveCalls live{coord, {{}, [this](const std::string&) { return message; }, {}, [this](const std::string& line) { log.push_back(line); }}};

    explicit Rig(std::function<void(Rig&, BrokerConfig&)> tweak = {}) {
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
            return engine::submit_broker_run(*runner, conn, caller, plan, lookup, std::move(done), why, &live);
        };
        if (tweak) tweak(*this, cfg);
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
    // Planned at the submit, to check it, and again at its start (walled_runner.cpp submit).
    // The broker's own run, walled for the admin too: its own wall, no seat wall, gh's config granted read-only.
    CHECK(rig.wall.calls == 0 && rig.wall.broker_calls == 2);
    CHECK(!rig.backend->last.unwalled);
    CHECK(rig.backend->last.argv.size() == 7 && rig.backend->last.argv[0] == "/fake/broker-wall" &&
          rig.backend->last.argv[1] == "/fake/bin/gh" && rig.backend->last.argv[2] == "pr");
    CHECK(rig.wall.last_broker.read_dirs.size() == 1 && contains(rig.wall.last_broker.read_dirs[0], "/broker/gh"));
    CHECK(rig.wall.last_broker.net_tcp == std::vector<std::string>{"443"});
    CHECK(contains(rig.backend->last.working_directory, "/broker/runs/ada-"));
    // The token reaches gh only in a file of the run's own directory, there while it runs: in no argument and no
    // environment, planned or injected.
    CHECK(rig.backend->last_secrets.empty());
    CHECK(rig.backend->hosts_seen == std::string("github.com:\n    oauth_token: \"") + kFakeToken + "\"\n");
    CHECK(rig.backend->config_seen.find("version: \"1\"") == 0);
#if !defined(_WIN32)
    CHECK(rig.backend->hosts_mode == 0600);
#endif
    CHECK(!fs::exists(rig.backend->last.scratch_dir));
    CHECK(!any_holds(rig.backend->last.argv, kFakeToken));
    CHECK(!any_holds(rig.backend->last.base_environment, kFakeToken));
    CHECK(!any_holds(rig.backend->last.base_environment, "host-token-must-not-pass"));
    CHECK(!any_holds(rig.backend->last.base_environment, "NEXUS_GITHUB_TOKEN_KEY"));
    CHECK(any_holds(rig.backend->last.base_environment, "GH_CONFIG_DIR=."));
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
    CHECK(rig.backend->calls == 1 && rig.wall.calls == 0 && rig.wall.broker_calls == 2);
    CHECK(rig.wall.last_broker.run_name == "bo");
    for (const std::string& rd : rig.wall.last_broker.read_dirs) CHECK(!contains(rd, "/work/"));
    CHECK(contains(rig.backend->hosts_seen, kFakeToken));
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
    // scp names the staged payload, relative to the scratch dir; the remote folder r is made if missing (part 6).
    CHECK(av.size() == 5 && contains(av[3], " -- copy/a.txt 100.64.0.9:r/a.txt"));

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
    Rig rig([](Rig&, BrokerConfig& cfg) { cfg.directory.ssh_job_id = [] { return std::string("0123456789abcdef"); }; });
    // v1 job_reply: a run the machine still runs when the call's seconds are up.
    rig.backend->next.chunks = {{WalledStreamKind::Stdout,
                                 "nexus-job-started 0123456789abcdef\nnexus-job-running 0123456789abcdef 6\nbuilt\n"}};
    bool deferred = false, is_err = false;
    const std::string text = reply_text(
        rig.call(caller_named("ada"), 1, "nexus_ssh", R"({"action":"run","host":"bench1","command":"make -j8","timeoutSeconds":7200})",
                 deferred),
        is_err);
    CHECK(deferred && !is_err);
    CHECK(rig.backend->calls == 1 && !rig.backend->last.unwalled && rig.wall.broker_calls == 2);
    CHECK(rig.backend->last.argv.size() > 1 && rig.backend->last.argv[1] == "/usr/bin/ssh");
    CHECK(rig.wall.last_broker.read_dirs.size() == 1 && contains(rig.wall.last_broker.read_dirs[0], "/broker/ssh"));
    std::string why;
    CHECK(verify_pq_ssh_argv(rig.backend->last.argv, why));
    // The remote command is v1's job script with its words: run, the broker's job id, the seconds and the command.
    CHECK(rig.backend->last.argv.back() == ssh_job::job_command("run", "0123456789abcdef", 7200, "make -j8"));
    CHECK(rig.backend->last_secrets.empty());
    CHECK(!any_holds(rig.backend->last.base_environment, "/x/agent"));
    CHECK(rig.backend->last_deadline_ms == 5000ULL + (7200ULL + 60ULL) * 1000ULL);
    CHECK(text == "Still running on bench1 as job 0123456789abcdef: the call's timeoutSeconds of 7200 s ran out (timed "
                  "out; the command did not). Wait for it with nexus_ssh action wait, host bench1, job 0123456789abcdef "
                  "(timeoutSeconds 0 only looks; any length, no upper limit). Nothing was stopped. Its output so far "
                  "ends:\nbuilt\n");
    // Declared in the caller's ledger as v1 does, until a wait finds it ended.
    const auto held = rig.srv->ledger().list("ada");
    CHECK(held.size() == 1 && held[0].what == "nexus_ssh job 0123456789abcdef on bench1: make -j8" &&
          held[0].how_to_stop == "nexus_ssh action wait, host bench1, job 0123456789abcdef");

    rig.backend->next.chunks = {{WalledStreamKind::Stdout, "nexus-job-exit 0123456789abcdef 0 6\nbuilt\n"}};
    const std::string waited = reply_text(
        rig.call(caller_named("ada"), 2, "nexus_ssh",
                 R"({"action":"wait","host":"bench1","job":"0123456789abcdef","timeoutSeconds":0})", deferred),
        is_err);
    CHECK(deferred && !is_err && waited == "Exit 0\nbuilt\n");
    CHECK(rig.backend->last.argv.back() == ssh_job::job_command("wait", "0123456789abcdef", 0));
    CHECK(rig.backend->last_deadline_ms == 5000ULL + 60ULL * 1000ULL);
    CHECK(rig.srv->ledger().list("ada").empty());
    // A wait names a job id a run gave: 16 hex digits.
    const std::string bad = reply_text(
        rig.call(caller_named("ada"), 9, "nexus_ssh", R"({"action":"wait","host":"bench1","job":"job-9"})", deferred), is_err);
    CHECK(!deferred && is_err && bad == "Give the job id a run returned (16 hex digits).");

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
        rig.call(caller_named("ada"), 1, "nexus_ssh",
                 R"({"action":"wait","host":"bench1","job":"00000000000000a1","timeoutSeconds":5000})", deferred),
        is_err);
    // v1 job_reply: the call's own deadline cut ssh before the machine answered.
    CHECK(deferred && is_err);
    CHECK(text == "Timed out after 5060 s (the limit): ssh to bench1 did not answer in time. The command may or may "
                  "not have started there: look with nexus_ssh action wait, host bench1, job 00000000000000a1, "
                  "timeoutSeconds 0.");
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
    CHECK(plan.secret_env.empty() && plan.secret_files.size() == 2 && plan.secret_files[1].file == "hosts.yml" &&
          plan.secret_files[1].name == "GH_TOKEN" && plan.secret_files[1].vault_name == "GH_VAULT_NAME");
    CHECK(!plan.spec.argv.empty() && plan.spec.argv[0] == "/fake/bin/gh");
    CHECK(!any_holds(plan.spec.env, "NEXUS_GITHUB_TOKEN_KEY"));
    CHECK(any_holds(plan.spec.env, "GH_NO_UPDATE_NOTIFIER=1"));

    RecordingRunner runner;
    runner.next.exit_code = 0;
    runner.next.stdout_text = "ok";
    const BrokerInfraResult r = handle_github(ada, args, policy, dir, runner, {"PATH=/usr/bin"});
    CHECK(r.ok && r.text == "Exit 0\nok");
    CHECK(runner.seconds.size() == 1 && runner.seconds[0] == 86400);
    // v1's first line whatever gh says: gh pr checks ends 8 while checks run and 1 when one failed, in like words.
    runner.next.exit_code = 8;
    runner.next.stdout_text = "build\tpending\n";
    const BrokerInfraResult pending = handle_github(ada, args, policy, dir, runner, {"PATH=/usr/bin"});
    CHECK(!pending.ok && !pending.refused && pending.text == "Exit 8\nbuild\tpending\n");
    runner.next.exit_code = 0;
    runner.next.stdout_text.clear();
    CHECK(handle_github(ada, args, policy, dir, runner, {"PATH=/usr/bin"}).text == "Exit 0\n");

    CHECK(parse_json(R"({"args":["issue","list"],"timeoutSeconds":-1})", args, why));
    const BrokerRunPlan bad = plan_github(ada, args, policy, dir, {});
    CHECK(!bad.ready && bad.refusal.refused);
}

// ---- Part 4: the fleet from the registry (ssh_fleet.h), as v1.0.80's ssh_checked reads it ----

// A registry answer with made-up machines.
const char* const kFleetJson =
    R"({"items":[)"
    R"({"fields":{"name":"bench1","address":"100.64.0.9","os":"linux"}},)"
    R"({"fields":{"name":"bench2","os":"linux"}},)"
    R"({"fields":{"name":"macmini","address":"100.64.0.30","os":"Darwin"}},)"
    R"({"fields":{"name":"crash","address":"100.64.0.40"}},)"
    R"({"fields":{"name":"captain","address":"100.64.0.41"}},)"
    R"({"fields":{"name":"self","address":"100.64.0.50","os":"linux"}},)"
    R"({"fields":{"name":"bench1","address":"100.64.0.99"}})"
    R"(]})";

// Answers nova-config and ssh -Q from a script: no process runs.
class FakeFleetRunner final : public ProcessRunner {
public:
    CommandOutput registry;
    std::string key_types = "ssh-ed25519\nssh-mldsa44-ed25519\n";
    std::vector<CommandSpec> seen;
    std::vector<int> seen_timeouts;
    std::string password_path, password_file, registry_password;  // libpq's file, as the program would read it
    unsigned password_mode = 0, registry_mode = 0;
    CommandOutput run(const CommandSpec& spec, int timeout_seconds, std::string_view) override {
        seen.push_back(spec);
        seen_timeouts.push_back(timeout_seconds);
        password_file.clear();
        password_mode = 0;
        for (const std::string& kv : spec.env) {
            if (kv.rfind("PGPASSFILE=", 0) != 0) continue;
            password_path = kv.substr(11);
            std::ifstream in(password_path, std::ios::binary);
            password_file.assign(std::istreambuf_iterator<char>(in), {});
#if !defined(_WIN32)
            struct stat st {};
            if (::stat(password_path.c_str(), &st) == 0) password_mode = st.st_mode & 0777;
#endif
        }
        if (spec.argv.size() >= 2 && spec.argv[1] == "machine") {
            registry_password = password_file;
            registry_mode = password_mode;
        }
        if (spec.argv.size() >= 2 && spec.argv[1] == "-Q") {
            CommandOutput o;
            o.exit_code = 0;
            o.stdout_text = key_types;
            return o;
        }
        return registry;
    }
    int registry_reads() const {
        int n = 0;
        for (const CommandSpec& c : seen) n += (c.argv.size() >= 2 && c.argv[1] == "machine") ? 1 : 0;
        return n;
    }
};

HereProbe fake_probe() {
    HereProbe p;
    p.own_hostname = "srv.example";
    p.resolve = [](const std::string& name) -> std::vector<std::string> {
        if (name == "loopy") return {"127.0.0.1"};
        if (name == "linky") return {"fe80::1%en0"};
        if (name == "mapped") return {"::ffff:127.0.0.1"};
        if (name == "ll4") return {"169.254.3.4"};
        if (name == "far") return {"100.64.0.9"};
        return {name};
    };
    p.holds = [](const std::string& address) { return address == "100.64.0.50"; };
    return p;
}

void test_fleet_rows_match_and_logins() {
    std::vector<FleetRow> rows;
    std::string why;
    CHECK(parse_fleet_rows(kFleetJson, rows, why));
    CHECK(rows.size() == 7 && rows[1].name == "bench2" && rows[1].address.empty() && rows[2].os == "Darwin");
    // A number is its digits (v1 str()); anything else is refused, as are other shapes.
    CHECK(parse_fleet_rows(R"({"items":[{"fields":{"name":7}}]})", rows, why) && rows.size() == 1 && rows[0].name == "7");
    CHECK(!parse_fleet_rows(R"({"items":[{"fields":{"name":["x"]}}]})", rows, why));
    CHECK(!parse_fleet_rows(R"({"items":[{"fields":{"address":"1.2.3.4"}}]})", rows, why));
    CHECK(!parse_fleet_rows(R"({"rows":[]})", rows, why));
    CHECK(!parse_fleet_rows("machine list", rows, why));

    // v1 fleet_endpoint: name, <name>.<one label>.ts.net, or address; no case; a trailing dot dropped.
    CHECK(fleet_host_matches("bench1", "bench1", "100.64.0.9"));
    CHECK(fleet_host_matches("BENCH1.", "bench1", ""));
    CHECK(fleet_host_matches("bench1.tailfake.ts.net", "bench1", ""));
    CHECK(fleet_host_matches("100.64.0.9", "bench1", "100.64.0.9"));
    CHECK(!fleet_host_matches("bench1.a.b.ts.net", "bench1", ""));
    CHECK(!fleet_host_matches("bench1..ts.net", "bench1", ""));
    CHECK(!fleet_host_matches("bench1.tailfake.ts.net.evil", "bench1", ""));
    CHECK(!fleet_host_matches("bench11", "bench1", ""));
    CHECK(!fleet_host_matches("", "bench1", ""));
    CHECK(!fleet_host_matches("100.64.0.9", "bench1", ""));

    CHECK(ssh_hosts_from_rows({}).empty());
    std::vector<FleetRow> fleet;
    CHECK(parse_fleet_rows(kFleetJson, fleet, why));
    const auto map = ssh_hosts_from_rows(fleet);
    CHECK(map.size() == 6);
    // The first record of a name wins, as v1's first match.
    CHECK(map.at("bench1").address == "100.64.0.9");
    CHECK(find_ssh_host(map, "bench2.tailfake.ts.net") == &map.at("bench2"));
    CHECK(find_ssh_host(map, "100.64.0.30") == &map.at("macmini"));
    CHECK(find_ssh_host(map, "nowhere") == nullptr);

    // The login lists and their words are the server policy's (scripts/policy/ssh_github.star, its own self-test).

    CHECK(parse_ssh_key_types("ssh-ed25519\r\n\nssh-mldsa44-ed25519 \n") ==
          std::set<std::string>({"ssh-ed25519", "ssh-mldsa44-ed25519"}));
}

void test_reaches_here_as_v1() {
    const HereProbe p = fake_probe();
    CHECK(reaches_here("localhost", "", p));
    CHECK(reaches_here("srv", "", p));
    CHECK(reaches_here("SRV.local", "", p));
    CHECK(reaches_here("srv.tailfake.ts.net", "", p));
    CHECK(reaches_here("x", "localhost.localdomain", p));
    CHECK(reaches_here("loopy", "", p));
    CHECK(reaches_here("linky", "", p));
    CHECK(reaches_here("mapped", "", p));
    CHECK(reaches_here("ll4", "", p));
    CHECK(reaches_here("self", "100.64.0.50", p));
    CHECK(!reaches_here("far", "", p));
    CHECK(!reaches_here("bench1", "100.64.0.9", p));
    CHECK(!reaches_here("srvx.tailfake.ts.net", "", p));
    HereProbe names_only;
    names_only.own_hostname = "srv";
    CHECK(!reaches_here("loopy", "", names_only));
}

void test_fleet_known_hosts_copy() {
    ScopedTempDir tmp;
    const fs::path home_ssh = tmp.path / "home" / ".ssh";
    const fs::path broker_ssh = tmp.path / "broker" / "ssh";
    std::error_code ec;
    fs::create_directories(home_ssh, ec);
    fs::create_directories(broker_ssh, ec);
    const std::string src = (home_ssh / "nova-fleet.known_hosts").string();
    const std::string dest = (broker_ssh / "known_hosts").string();
    std::ofstream(src) << "100.64.0.9 ssh-ed25519 AAAAfake\n";
    std::string why;
    CHECK(copy_fleet_known_hosts(src, dest, why));
    std::string line;
    std::getline(std::ifstream(dest), line);
    CHECK(line == "100.64.0.9 ssh-ed25519 AAAAfake");
#if !defined(_WIN32)
    struct stat st{};
    CHECK(::stat(dest.c_str(), &st) == 0 && (st.st_mode & 0777) == 0600);
#endif
    // Nothing left beside it.
    int entries = 0;
    for (const auto& e : fs::directory_iterator(broker_ssh)) entries += e.is_regular_file() ? 1 : 0;
    CHECK(entries == 1);
#if !defined(_WIN32)
    // A link in the source's place is refused, and dest stays as it was.
    const std::string other = (tmp.path / "other").string();
    std::ofstream(other) << "evil\n";
    fs::remove(src, ec);
    fs::create_symlink(other, src, ec);
    CHECK(!ec);
    CHECK(!copy_fleet_known_hosts(src, dest, why));
    std::getline(std::ifstream(dest), line);
    CHECK(line == "100.64.0.9 ssh-ed25519 AAAAfake");
    fs::remove(src, ec);
#endif
    // No source: dest goes, so ssh finds no key (as v1's ssh with no fleet file).
    fs::remove(src, ec);
    CHECK(copy_fleet_known_hosts(src, dest, why));
    CHECK(!fs::exists(dest));
    CHECK(!copy_fleet_known_hosts("relative/known_hosts", dest, why));
}

void test_read_fleet_for() {
    FakeFleetRunner r;
    CommandSpec spec;
    spec.program = "/fake/nova/bin/nova-config";
    spec.argv = {spec.program, "machine", "list", "--json"};
    // The registry failing: v1 fleet_rows' words, with what it said (at most 200 characters).
    r.registry.exit_code = 1;
    r.registry.stderr_text = "pg: connection refused\n";
    FleetSnapshot snap = read_fleet_for("bench1", spec, 120, r, fake_probe(), "", "", true);
    CHECK(!snap.ok && snap.why == "The fleet's registry could not be read: pg: connection refused");
    CHECK(r.seen.size() == 1 && r.seen_timeouts[0] == 120);
    r.registry.stderr_text = std::string(300, 'x');
    snap = read_fleet_for("bench1", spec, 120, r, fake_probe(), "", "", false);
    CHECK(!snap.ok && snap.why.size() == std::string("The fleet's registry could not be read: ").size() + 200);
    r.registry = CommandOutput{};
    r.registry.spawn_error = "no such file";
    snap = read_fleet_for("bench1", spec, 120, r, fake_probe(), "", "", false);
    CHECK(!snap.ok && snap.why == "The fleet's registry could not be read.");
    r.registry = CommandOutput{};
    r.registry.exit_code = 0;
    r.registry.stdout_text = "not json";
    snap = read_fleet_for("bench1", spec, 120, r, fake_probe(), "", "", false);
    CHECK(!snap.ok && contains(snap.why, "could not be read: not json"));

    r.registry.stdout_text = kFleetJson;
    r.seen.clear();
    snap = read_fleet_for("bench1", spec, 120, r, fake_probe(), "", "", true);
    CHECK(snap.ok && !snap.here && snap.rows.size() == 7);
    CHECK(snap.key_types.count("ssh-mldsa44-ed25519") == 1);
    CHECK(r.seen.size() == 2);
    // This machine: no copy and no key types asked for.
    r.seen.clear();
    snap = read_fleet_for("self", spec, 120, r, fake_probe(), "", "", true);
    CHECK(snap.ok && snap.here && r.seen.size() == 1);
    // Not a fleet machine: nothing more is looked up.
    r.seen.clear();
    snap = read_fleet_for("nowhere", spec, 120, r, fake_probe(), "/nonexistent/src", "/nonexistent/dest", true);
    CHECK(snap.ok && !snap.here && r.seen.size() == 1);
}

CallerContext admin_named(const std::string& ai) {
    CallerContext c = caller_named(ai);
    c.is_admin = true;
    return c;
}

// A rig whose nexus_ssh reads its fleet through engine::submit_fleet_read on the manual coordinator, with a fake
// registry runner and probe, and the fleet's known_hosts in a made-up home.
struct FleetRig {
    std::shared_ptr<FakeFleetRunner> fleet = std::make_shared<FakeFleetRunner>();
    std::vector<std::string> login_asked;
    std::string known_src;
    std::string known_dest;
    std::unique_ptr<Rig> rig;
    explicit FleetRig(const std::string& password = {}) {
        fleet->registry.exit_code = 0;
        fleet->registry.stdout_text = kFleetJson;
        rig = std::make_unique<Rig>([this, &password](Rig& r, BrokerConfig& cfg) {
            const fs::path home_ssh = r.tmp.path / "home" / ".ssh";
            std::error_code ec;
            fs::create_directories(home_ssh, ec);
            known_src = (home_ssh / "nova-fleet.known_hosts").string();
            std::ofstream(known_src) << "100.64.0.9 ssh-ed25519 AAAAfleet\n";
            cfg.directory.ssh_hosts.clear();
            cfg.directory.supported_ssh_key_algorithms.clear();
            cfg.directory.fleet_known_hosts_source = known_src;
            cfg.directory.nova_bin_dir = "/fake/nova/bin";
            // Stands in for scripts/policy/ssh_github.star ai_shell_login_refusal: records what it was asked.
            cfg.directory.ssh_login_refusal = [this](const std::string& name, const std::string& os) -> std::string {
                login_asked.push_back(name + "/" + os);
                if (name == "crash") return "crash has no AI shell login.";
                if (name == "captain") return "captain takes only the admin AI's login.";
                if (os == "Darwin") return name + " is not on a post-quantum login yet.";
                return {};
            };
            known_dest = cfg.directory.known_hosts_path;
            engine::BrokerFleetRead with;
            with.registry_runner = fleet;
            with.probe = fake_probe();
            with.key_types = std::make_shared<std::set<std::string>>();
            with.key_types_mu = std::make_shared<std::mutex>();
            with.now_ms = [&r]() { return r.now_ms; };
            if (!password.empty()) {
                with.password = std::make_shared<nexus::app::vault::SecretBytes>();
                with.password->assign_utf8(password);
                with.private_dir = (r.tmp.path / "registry").string();
            }
            cfg.ssh_fleet_read = [&r, with, dir = cfg.directory, env = cfg.inherited_env](
                                     const CallerContext& caller, const std::string& host,
                                     BrokerConfig::FleetReadDone done, std::string& why) {
                return engine::submit_fleet_read(r.coord, r.conn, caller, host, dir, env, with, std::move(done), why, &r.live);
            };
        });
    }
};

std::string argv_after_dashdash(const std::vector<std::string>& argv) {
    for (std::size_t i = 0; i + 1 < argv.size(); ++i) {
        if (argv[i] == "--") return argv[i + 1];
    }
    return {};
}

#if !defined(_WIN32)
// The registry's password reaches nova-config by a file of the server's own for that run alone, and stands in no
// environment, which another program of this login can read on macOS.
void test_registry_password_by_a_file() {
    FleetRig f("made:up\\pass");
    bool deferred = false, is_err = false;
    const char* call = R"({"action":"run","host":"bench2.tailfake.ts.net","command":"uptime"})";
    (void)reply_text(f.rig->call(admin_named("ada"), 1, "nexus_ssh", call, deferred), is_err);
    CHECK(f.fleet->registry_reads() == 1 && f.rig->backend->calls == 1);
    CHECK(f.fleet->registry_password == "*:*:*:*:made\\:up\\\\pass\n");
    CHECK(f.fleet->registry_mode == 0600);
    CHECK(f.fleet->seen.back().argv[1] != "-Q" || f.fleet->password_file.empty());  // gone once nova-config has ended
    for (const CommandSpec& c : f.fleet->seen) CHECK(!any_holds(c.env, "made:up") && !any_holds(c.argv, "made:up"));
    CHECK(!f.fleet->password_path.empty() && !fs::exists(f.fleet->password_path));
    // What the program says with it in is not the AI's to read.
    f.fleet->registry.exit_code = 2;
    f.fleet->registry.stderr_text = "refused made:up\\pass";
    const std::string text = reply_text(f.rig->call(admin_named("ada"), 2, "nexus_ssh", call, deferred), is_err);
    CHECK(is_err && contains(text, "refused <NOVA_PG_PASSWORD>") && !contains(text, "made:up"));
    // Hidden before what it said is cut to 200 characters.
    f.fleet->registry.stderr_text = std::string(195, 'x') + "made:up\\pass";
    CHECK(!contains(reply_text(f.rig->call(admin_named("ada"), 3, "nexus_ssh", call, deferred), is_err), "made"));
    // A password that is part of the words put in its place.
    FleetRig small("PASS");
    small.fleet->registry.exit_code = 2;
    small.fleet->registry.stderr_text = "no PASS, PASS";
    CHECK(contains(reply_text(small.rig->call(admin_named("ada"), 1, "nexus_ssh", call, deferred), is_err),
                   "no <NOVA_PG_PASSWORD>, <NOVA_PG_PASSWORD>"));
    // A login whose new directories others may write (umask 002): the runs after the first fleet read still have theirs.
    const mode_t was = ::umask(0002);
    FleetRig loose("made:up");
    (void)reply_text(loose.rig->call(admin_named("ada"), 1, "nexus_ssh", call, deferred), is_err);
    ::umask(was);
    CHECK(loose.fleet->registry_mode == 0600 && loose.rig->backend->calls == 1);
}
#endif

void test_ssh_hosts_from_registry() {
    FleetRig f;
    Rig& rig = *f.rig;
    bool deferred = false, is_err = false;
    // <name>.<tailnet>.ts.net of a record with no address: ssh reaches the name as the AI gave it.
    std::string text = reply_text(rig.call(admin_named("ada"), 1, "nexus_ssh",
                                           R"({"action":"run","host":"bench2.tailfake.ts.net","command":"uptime"})",
                                           deferred),
                                  is_err);
    CHECK(deferred);
    CHECK(rig.backend->calls == 1);
    CHECK(argv_after_dashdash(rig.backend->last.argv) == "bench2.tailfake.ts.net");
    // The registry read: the server's fixed nova-config machine list --json, the connection's caller its actor.
    CHECK(f.fleet->registry_reads() == 1);
    const CommandSpec& read = f.fleet->seen.front();
    CHECK(read.program == "/fake/nova/bin/nova-config");
    CHECK((read.argv == std::vector<std::string>{"/fake/nova/bin/nova-config", "machine", "list", "--json"}));
    CHECK(any_holds(read.env, "NOVA_ACTOR=ada"));
    // The fleet's known_hosts was copied where the broker's wall grants it, before ssh ran.
    std::string line;
    std::getline(std::ifstream(f.known_dest), line);
    CHECK(line == "100.64.0.9 ssh-ed25519 AAAAfleet");
    CHECK(any_holds(rig.backend->last.argv, "UserKnownHostsFile=" + f.known_dest));
    CHECK(rig.wall.last_broker.read_dirs.size() == 1 &&
          rig.wall.last_broker.read_dirs[0] == fs::path(f.known_dest).parent_path().string());
    // The host's own key types (ssh -Q key) choose the host key algorithms: the PQ one first.
    CHECK(any_holds(rig.backend->last.argv, "HostKeyAlgorithms=ssh-mldsa44-ed25519"));

    // By address, and a record named twice keeps its first: ssh reaches the record's address.
    (void)rig.call(admin_named("ada"), 2, "nexus_ssh", R"({"action":"run","host":"100.64.0.9","command":"true"})",
                   deferred);
    CHECK(rig.backend->calls == 2 && argv_after_dashdash(rig.backend->last.argv) == "100.64.0.9");
    (void)rig.call(admin_named("ada"), 3, "nexus_ssh", R"({"action":"run","host":"BENCH1","command":"true"})",
                   deferred);
    CHECK(rig.backend->calls == 3 && argv_after_dashdash(rig.backend->last.argv) == "100.64.0.9");
    // ssh -Q ran once; later calls keep its answer.
    int probes = 0;
    for (const CommandSpec& c : f.fleet->seen) probes += (c.argv.size() >= 2 && c.argv[1] == "-Q") ? 1 : 0;
    CHECK(probes == 1);
    CHECK(f.fleet->registry_reads() == 3);

    // Not in the registry: v1's words, nothing runs.
    text = reply_text(rig.call(admin_named("ada"), 4, "nexus_ssh", R"({"action":"run","host":"nowhere","command":"true"})",
                               deferred),
                      is_err);
    CHECK(is_err && text == "nowhere is not a fleet machine: name one from the registry (nova-config machine list).");
    // This machine (its address is one this machine holds): v1's words, nothing runs.
    text = reply_text(rig.call(admin_named("ada"), 5, "nexus_ssh", R"({"action":"run","host":"self","command":"true"})",
                               deferred),
                      is_err);
    CHECK(is_err && text == "self is this machine: nexus_ssh reaches only the fleet's other machines.");
    CHECK(rig.backend->calls == 3);
}

void test_ssh_logins_by_machine_and_registry_failure() {
    FleetRig f;
    Rig& rig = *f.rig;
    bool deferred = false, is_err = false;
    // A non-admin AI: no login on the service machines, the admin-only ones, or a Darwin machine (v1 ai_login.py).
    std::string text = reply_text(
        rig.call(caller_named("bo"), 1, "nexus_ssh", R"({"action":"run","host":"crash","command":"true"})", deferred),
        is_err);
    CHECK(is_err && text == "crash has no AI shell login.");
    text = reply_text(
        rig.call(caller_named("bo"), 2, "nexus_ssh", R"({"action":"run","host":"captain","command":"true"})", deferred),
        is_err);
    CHECK(is_err && text == "captain takes only the admin AI's login.");
    text = reply_text(
        rig.call(caller_named("bo"), 3, "nexus_ssh", R"({"action":"run","host":"macmini","command":"true"})", deferred),
        is_err);
    CHECK(is_err && text == "macmini is not on a post-quantum login yet.");
    CHECK(rig.backend->calls == 0);
    // The policy is asked with the record's name (not the host as typed) and its registry os.
    CHECK(f.login_asked.size() == 3 && f.login_asked[2] == "macmini/Darwin");
    // A child of the admin is not the admin.
    CallerContext child = admin_named("ada");
    child.is_child = true;
    text = reply_text(rig.call(child, 4, "nexus_ssh", R"({"action":"run","host":"crash","command":"true"})", deferred),
                      is_err);
    CHECK(is_err && text == "crash has no AI shell login.");
    CHECK(rig.backend->calls == 0);
    // The admin is never asked; a non-admin reaches the others.
    const std::size_t asked = f.login_asked.size();
    (void)rig.call(admin_named("ada"), 5, "nexus_ssh", R"({"action":"run","host":"macmini","command":"true"})", deferred);
    CHECK(rig.backend->calls == 1 && argv_after_dashdash(rig.backend->last.argv) == "100.64.0.30");
    CHECK(f.login_asked.size() == asked);
    (void)rig.call(caller_named("bo"), 6, "nexus_ssh", R"({"action":"run","host":"bench1","command":"true"})", deferred);
    CHECK(rig.backend->calls == 2 && any_holds(rig.backend->last.argv, "User=bo"));

    // The registry failing: v1's words, nothing runs.
    f.fleet->registry.exit_code = 2;
    f.fleet->registry.stdout_text.clear();
    f.fleet->registry.stderr_text = "nova-config: no database\n";
    text = reply_text(
        rig.call(caller_named("bo"), 7, "nexus_ssh", R"({"action":"run","host":"bench1","command":"true"})", deferred),
        is_err);
    CHECK(deferred && is_err && text == "The fleet's registry could not be read: nova-config: no database");
    CHECK(rig.backend->calls == 2);
}

// ---- Part 5: each broker nexus_ssh run gets the caller's v1 login key as a key file only ssh reads ----

const char* const kBoKey = "-----BEGIN OPENSSH PRIVATE KEY-----\nfixture-login-key-of-bo-5c1e0a77\n-----END OPENSSH PRIVATE KEY-----\n";
const char* const kAdaKey = "-----BEGIN OPENSSH PRIVATE KEY-----\nfixture-login-key-of-ada-91d3b2e4\n-----END OPENSSH PRIVATE KEY-----\n";

struct KeyRig {
    std::string key_dir;
    std::unique_ptr<Rig> rig;
    KeyRig() {
        rig = std::make_unique<Rig>([this](Rig& r, BrokerConfig& cfg) {
            key_dir = (r.tmp.path / "home" / ".ssh" / "nexus-ai-login").string();
            std::error_code ec;
            fs::create_directories(key_dir, ec);
            std::ofstream(fs::path(key_dir) / "bo-pq") << kBoKey;
            std::ofstream(fs::path(key_dir) / "ada-pq") << kAdaKey;
            cfg.directory.ai_login_key_dir = key_dir;
        });
    }
};

bool env_has(const std::vector<std::string>& env, const std::string& prefix) {
    for (const std::string& e : env) {
        if (e.rfind(prefix, 0) == 0) return true;
    }
    return false;
}

// v1's admin kept its key beside the login's own, ~/.ssh/<ai>-pq, not among the other AIs': found there when it is not in the
// first place, for the admin alone, and never one others may read, nor a link. A key that is nowhere is named by its path.
void test_the_admins_key_is_where_v1_had_it() {
#if !defined(_WIN32)
    std::string dot_ssh;
    Rig rig([&](Rig& r, BrokerConfig& cfg) {
        dot_ssh = (r.tmp.path / "home" / ".ssh").string();
        std::error_code ec;
        fs::create_directories(dot_ssh + "/nexus-ai-login", ec);
        cfg.directory.ai_login_key_dir = dot_ssh + "/nexus-ai-login";
        cfg.directory.admin_login_key_dir = dot_ssh;
    });
    bool deferred = false, is_err = false;
    int id = 40;
    const auto run = [&](const CallerContext& who) {
        return reply_text(rig.call(who, ++id, "nexus_ssh", R"({"action":"run","host":"bench1","command":"true"})", deferred), is_err);
    };
    const std::string mine = dot_ssh + "/ada-pq";
    std::string said = run(admin_named("ada"));
    CHECK(is_err && contains(said, mine) && rig.backend->calls == 0);
    std::ofstream(mine) << kAdaKey;
    fs::permissions(mine, fs::perms::owner_read | fs::perms::owner_write);
    (void)run(admin_named("ada"));
    CHECK(rig.backend->calls == 1 && rig.backend->key_seen == kAdaKey);
    CHECK(any_holds(rig.backend->last.argv, "ConnectTimeout=15"));
    // Not another AI's to be given, whatever lies there under its name.
    std::ofstream(dot_ssh + "/bo-pq") << kBoKey;
    fs::permissions(dot_ssh + "/bo-pq", fs::perms::owner_read | fs::perms::owner_write);
    said = run(caller_named("bo"));
    CHECK(is_err && contains(said, "nexus-ai-login/bo-pq") && rig.backend->calls == 1);
    fs::permissions(mine, fs::perms::group_read, fs::perm_options::add);
    said = run(admin_named("ada"));
    CHECK(is_err && contains(said, "this login alone") && rig.backend->calls == 1);
    fs::remove(mine);
    fs::create_symlink(dot_ssh + "/bo-pq", mine);
    (void)run(admin_named("ada"));
    CHECK(is_err && rig.backend->calls == 1);
#endif
}

void test_ssh_run_key_is_callers_only() {
    KeyRig k;
    Rig& rig = *k.rig;
    rig.backend->next.chunks = {{WalledStreamKind::Stdout, std::string("echoed ") + kBoKey}};
    bool deferred = false, is_err = false;
    const std::string text = reply_text(
        rig.call(caller_named("bo"), 1, "nexus_ssh", R"({"action":"run","host":"bench1","command":"uptime"})", deferred),
        is_err);
    CHECK(deferred);
    CHECK(rig.backend->calls == 1);
    const auto& argv = rig.backend->last.argv;
    // The broker wall wraps the key shell, which runs ssh with the token in IdentityFile replaced by the key file.
    CHECK(argv.size() > 7 && argv[0] == "/fake/broker-wall" && argv[1] == "/bin/sh" && argv[2] == "-c");
    CHECK(argv[3] == kBrokerKeyScript && argv[4] == "nexus-ssh-key" && argv[5] == kBrokerKeyFileToken);
    // The remote command is the job script (part 6) running `uptime`.
    CHECK(argv[6] == "/usr/bin/ssh" && contains(argv.back(), " nexus-job run ") &&
          argv.back().size() > 7 && argv.back().substr(argv.back().size() - 7) == " uptime");
    CHECK(any_holds(argv, std::string("IdentityFile=") + kBrokerKeyFileToken) && any_holds(argv, "IdentitiesOnly=yes") &&
          any_holds(argv, "IdentityAgent=none"));
    CHECK(!any_holds(argv, "IdentitiesOnly=no") && !any_holds(argv, "ssh-agent"));
    const std::vector<std::string> inner(argv.begin() + 6, argv.end());
    std::string why;
    CHECK(verify_pq_ssh_argv(inner, why));
    // The key went where the run reads it, and nowhere else: the caller's own, 0600 and (Linux) sealed.
    CHECK(rig.backend->key_seen == kBoKey);
#if defined(__linux__)
    CHECK(rig.backend->last.key_fd >= 3 && rig.backend->key_mode == 0600 && rig.backend->key_sealed);
    CHECK(env_has(rig.backend->last.base_environment, "NEXUS_BROKER_KEY_FD=" + std::to_string(rig.backend->last.key_fd)));
#elif !defined(_WIN32)
    CHECK(contains(rig.backend->last.key_file, "/broker/runs/bo-") && rig.backend->key_mode == 0600);
    CHECK(env_has(rig.backend->last.base_environment, "NEXUS_BROKER_KEY_FILE=\""));
#endif
    CHECK(rig.backend->last_secrets.empty());
    CHECK(!any_holds(argv, "fixture-login-key") && !any_holds(rig.backend->last.base_environment, "fixture-login-key"));
    CHECK(!any_holds(rig.backend->last.base_environment, "SSH_AUTH_SOCK=/x/agent"));
    // The broker wall grants no key directory: only scratch and known_hosts.
    CHECK(rig.wall.last_broker.read_dirs.size() == 1 && !contains(rig.wall.last_broker.read_dirs[0], "nexus-ai-login"));
    // Whatever the run printed of it is redacted.
    CHECK(!contains(text, "fixture-login-key-of-bo"));

    // The admin gets its own key, from the connection: never one an argument names.
    (void)rig.call(caller_named("ada"), 2, "nexus_ssh", R"({"action":"run","host":"bench1","command":"true"})", deferred);
    CHECK(rig.backend->calls == 2 && rig.backend->key_seen == kAdaKey);
    const std::string spoof = reply_text(
        rig.call(caller_named("bo"), 3, "nexus_ssh", R"({"action":"run","host":"bench1","command":"true","key":"ada-pq"})",
                 deferred),
        is_err);
    CHECK(!deferred && is_err && !spoof.empty() && rig.backend->calls == 2);
    // A copy reads it too (scp passes the options to its ssh).
    (void)rig.call(caller_named("bo"), 4, "nexus_ssh", R"({"action":"copy_from","host":"bench1","path":"got.txt","remote":"r"})",
                   deferred);
    CHECK(rig.backend->calls == 3 && rig.backend->last.argv.size() > 6 && rig.backend->last.argv[6] == "/usr/bin/scp");
    CHECK(rig.backend->key_seen == kBoKey);
}

void test_ssh_run_key_refusals() {
    KeyRig k;
    Rig& rig = *k.rig;
    bool deferred = false, is_err = false;
    // No key on disk: refused with its words, nothing spawned.
    fs::remove(fs::path(k.key_dir) / "bo-pq");
    std::string text = reply_text(
        rig.call(caller_named("bo"), 1, "nexus_ssh", R"({"action":"run","host":"bench1","command":"true"})", deferred),
        is_err);
    CHECK(deferred && is_err && contains(text, "nexus-ai-login/bo-pq) could not be read"));
    CHECK(rig.backend->calls == 0);
#if !defined(_WIN32)
    // A link in its place (to another AI's key) is never followed.
    std::error_code ec;
    fs::create_symlink(fs::path(k.key_dir) / "ada-pq", fs::path(k.key_dir) / "bo-pq", ec);
    CHECK(!ec);
    text = reply_text(
        rig.call(caller_named("bo"), 2, "nexus_ssh", R"({"action":"run","host":"bench1","command":"true"})", deferred),
        is_err);
    CHECK(deferred && is_err && contains(text, "nexus-ai-login/bo-pq) could not be read"));
    CHECK(rig.backend->calls == 0);
#endif
    CHECK(valid_ai_login_name("bo") && valid_ai_login_name("a-1"));
    CHECK(!valid_ai_login_name("Bo") && !valid_ai_login_name("1a") && !valid_ai_login_name("a/b") &&
          !valid_ai_login_name("a.b") && !valid_ai_login_name("") && !valid_ai_login_name(std::string(64, 'a')));
    // The PQ check: IdentitiesOnly=yes always; the key file only with no agent; no other file.
    const std::vector<std::string> base = {"/usr/bin/ssh", "-F", "/dev/null", "-o", "BatchMode=yes", "-o",
                                           "StrictHostKeyChecking=yes", "-o", "ForwardAgent=no", "-o",
                                           "ClearAllForwardings=yes"};
    auto with = [&](std::vector<std::string> extra) {
        std::vector<std::string> a = base;
        a.insert(a.end(), extra.begin(), extra.end());
        return a;
    };
    std::string why;
    CHECK(!verify_pq_ssh_argv(with({"IdentitiesOnly=no", std::string("IdentityFile=") + kBrokerKeyFileToken,
                                    "IdentityAgent=none"}), why));
    CHECK(!verify_pq_ssh_argv(with({"IdentitiesOnly=yes", std::string("IdentityFile=") + kBrokerKeyFileToken,
                                    "IdentityAgent=/somewhere"}), why));
    CHECK(!verify_pq_ssh_argv(with({"IdentitiesOnly=yes", "IdentityFile=/home/x/.ssh/id", "IdentityAgent=none"}), why));
    CHECK(!verify_pq_ssh_argv(with({"IdentitiesOnly=no", "IdentityFile=none", "IdentityAgent=SSH_AUTH_SOCK"}), why));
}

void test_runner_key_rules() {
    Rig rig;
    // Only a BrokerOwned run takes a key.
    engine::WalledRunRequest req;
    req.caller_ai = "bo";
    req.conn = rig.conn;
    req.tool_name = "nexus_ssh";
    req.mode = engine::WalledRunMode::SeatWorkspace;
    req.argv = {"/bin/true"};
    req.broker_key_secret = [](vault::SecretBytes& out) {
        out.assign_utf8("fixture-key-secret-0123456789");
        return Status{};
    };
    CHECK(!rig.runner->submit(std::move(req), [](WalledRunResult) {}).ok());
    // A failing source fails the run with its words, before anything is spawned.
    engine::WalledRunRequest failing;
    failing.caller_ai = "bo";
    failing.conn = rig.conn;
    failing.tool_name = "nexus_ssh";
    failing.mode = engine::WalledRunMode::BrokerOwned;
    failing.argv = {"/bin/true"};
    failing.broker_key_secret = [](vault::SecretBytes&) {
        return Status{nexus::core::platform::Code::invalid, 0, "fixture key unreadable"};
    };
    std::optional<WalledRunResult> got;
    CHECK(rig.runner->submit(std::move(failing), [&got](WalledRunResult r) { got = std::move(r); }).ok());
    for (int i = 0; i < 4 && !got.has_value(); ++i) {
        (void)rig.coord.run_next_manual_work();
        (void)rig.coord.drain_completions();
    }
    CHECK(got.has_value() && !got->launched && contains(got->error, "fixture key unreadable"));
    CHECK(rig.backend->calls == 0);
}

// ---- Part 6: run and wait as v1's jobs on the machine; copy_to makes a missing remote folder ----

// The script, its command line and its reading are app/tests/ssh_job_test.cpp's; here, that nexus_ssh uses them.
void test_job_words_as_v1() {
    const std::string j = "00000000000000ab";
    CHECK(ssh_job::job_what("h1", j, "make\t -j8\n\x01x") == "nexus_ssh job " + j + " on h1: make -j8 x");
    CHECK(ssh_job::job_what("h1", j, "") == "nexus_ssh job " + j + " on h1");
    const std::string long_what = ssh_job::job_what("h1", j, std::string(400, 'z'));
    CHECK(long_what.size() == 180 && long_what.substr(177) == "...");
    // A blank command and a run's own job id (any "job" given is the broker's, never the AI's).
    Rig rig([](Rig&, BrokerConfig& cfg) { cfg.directory.ssh_job_id = [] { return std::string("00000000000000cd"); }; });
    bool deferred = false, is_err = false;
    const std::string blank = reply_text(
        rig.call(caller_named("ada"), 1, "nexus_ssh", R"({"action":"run","host":"bench1","command":"  "})", deferred), is_err);
    CHECK(!deferred && is_err && blank == "Give the command to run.");
    (void)rig.call(caller_named("ada"), 2, "nexus_ssh", R"({"action":"run","host":"bench1","command":"true","job":"ffffffffffffffff"})",
                   deferred);
    CHECK(rig.backend->calls == 1 && contains(rig.backend->last.argv.back(), " 00000000000000cd ") &&
          !contains(rig.backend->last.argv.back(), "ffffffffffffffff"));
}

// A job with more output than the script brings home (its last 131072 bytes) answers with all of those bytes: the
// runner's own capture holds the script's line as well.
void test_job_reply_keeps_the_last_byte() {
    Rig rig([](Rig&, BrokerConfig& cfg) { cfg.directory.ssh_job_id = [] { return std::string("00000000000000cd"); }; });
    // Lines of words, as a build prints them: one 131072-byte word is what a redactor takes for a key.
    std::string tail;
    while (tail.size() < 131072) tail += "compiled one more file\n";
    tail.resize(131071);
    tail += "E";
    rig.backend->next.chunks = {{WalledStreamKind::Stdout,
                                 "nexus-job-started 00000000000000cd\nnexus-job-exit 00000000000000cd 0 900000\n" + tail}};
    bool deferred = false, is_err = true;
    const std::string text = reply_text(
        rig.call(caller_named("ada"), 1, "nexus_ssh", R"({"action":"run","host":"bench1","command":"make"})", deferred),
        is_err);
    CHECK(deferred && !is_err);
    if (text.size() < 1000) std::fprintf(stderr, "reply: %s\n", text.c_str());
    CHECK(!text.empty() && text.back() == 'E');
    CHECK(text == "Exit 0\n[earlier output cut: 900000 bytes in all, the whole in ~/.nexus-jobs/00000000000000cd/out on "
                  "bench1]\n" + tail);
}

// The script is v1.0.80's byte for byte, but for two named differences: its template read from the v1 tree as data (never compiled). Here, in the
// unified build, because the app's own legs check out no v1 tree.
void test_the_script_is_v1s() {
    std::ifstream in(std::string(NEXUS_REPO_ROOT) + "/drivers/rpc/nexus_rpc/broker_tools.py", std::ios::binary);
    const std::string src((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    const std::string open = "JOB_SCRIPT_TEMPLATE = r\"\"\"";
    const std::size_t at = src.find(open);
    CHECK(at != std::string::npos);
    if (at == std::string::npos) return;
    const std::size_t end = src.find("\"\"\"", at + open.size());
    std::string v1 = src.substr(at + open.size(), end - at - open.size());
    for (const auto& [k, v] : std::vector<std::pair<std::string, std::string>>{{"@OUT_CAP@", "1073741824"},
                                                                              {"@DRAIN_SECONDS@", "5"}}) {
        for (std::size_t p = v1.find(k); p != std::string::npos; p = v1.find(k)) v1.replace(p, k.size(), v);
    }
    // The differences (ssh_job.cpp, at its template): the hangup ignored by the shell, not by nohup, and what the shell
    // says of its own as it starts the job sent nowhere.
    for (const auto& [was, is] : std::vector<std::pair<std::string, std::string>>{
             {"    $s nohup /bin/sh -c ", "    { ( trap '' HUP; exec $s /bin/sh -c "},
             {"\"$cap\" > /dev/null 2>&1 < /dev/null &\n", "\"$cap\" ) > /dev/null 2>&1 < /dev/null & } 2>/dev/null\n"}}) {
        const std::size_t p = v1.find(was);
        CHECK(p != std::string::npos);
        if (p != std::string::npos) v1.replace(p, was.size(), is);
    }
    CHECK(v1 == ssh_job::job_script());
    CHECK(contains(src, "OUT_CAP = 1 << 30") && contains(src, "DRAIN_SECONDS = 5"));
}

void test_copy_to_makes_missing_folder() {
    CHECK(copy_remote_folder("d/f.txt") == "d");
    CHECK(copy_remote_folder("~/d/e/f.txt") == "d/e");
    CHECK(copy_remote_folder("d//f") == "d");
    CHECK(copy_remote_folder("/abs/d/") == "/abs/d");
    CHECK(copy_remote_folder("f.txt").empty() && copy_remote_folder("/f").empty() && copy_remote_folder("~/f").empty() &&
          copy_remote_folder("./f").empty() && copy_remote_folder("~/").empty());

    Rig rig;
    std::ofstream(fs::path(rig.work_root) / "bo" / "a.txt") << "payload\n";
    bool deferred = false, is_err = false;
    (void)rig.call(caller_named("bo"), 1, "nexus_ssh", R"({"action":"copy_to","host":"bench1","path":"a.txt","remote":"~/d/e/b.txt"})",
                   deferred);
    CHECK(deferred && rig.backend->calls == 1);
    const auto& argv = rig.backend->last.argv;
    // One run: a shell that copies, and on a missing folder makes it over the same ssh options and copies again.
    CHECK(argv.size() == 5 && argv[1] == "/bin/sh" && argv[2] == "-c" && argv[4] == "nexus-ssh-copy");
    CHECK(contains(argv[3], "'mkdir -p -- d/e'") && contains(argv[3], "/usr/bin/scp -q -F /dev/null") &&
          contains(argv[3], "/usr/bin/ssh -F /dev/null") && contains(argv[3], "*'No such file or directory'*"));
    CHECK(contains(argv[3], "IdentitiesOnly=yes") && contains(argv[3], "KexAlgorithms="));
    // A folder that cannot be made: v1's words, with what mkdir said.
    rig.backend->next.exit_code = 1;
    rig.backend->next.chunks = {{WalledStreamKind::Stdout,
                                 std::string(kCopyFolderFailed) + "\nmkdir: cannot create directory 'd': Permission denied\n"}};
    const std::string text = reply_text(
        rig.call(caller_named("bo"), 2, "nexus_ssh", R"({"action":"copy_to","host":"bench1","path":"a.txt","remote":"d/b.txt"})",
                 deferred),
        is_err);
    CHECK(deferred && is_err &&
          text == "The folder for d/b.txt does not exist on bench1 and could not be made: mkdir: cannot create "
                  "directory 'd': Permission denied");
    // No folder to make: scp alone.
    rig.backend->next = FakeBackend::Script{};
    (void)rig.call(caller_named("bo"), 3, "nexus_ssh", R"({"action":"copy_to","host":"bench1","path":"a.txt","remote":"b.txt"})",
                   deferred);
    CHECK(rig.backend->last.argv.size() > 1 && rig.backend->last.argv[1] == "/usr/bin/scp");
}

#if !defined(_WIN32)
// ---- Row 1.19: action login (a forced-command deploy login) as the broker's own walled run ----

const char* const kBoDeployKey = "fixture-deploy-key-of-bo-91c4\n";

struct LoginRig {
    ScopedTempDir home;
    int fleet_reads = 0;
    std::vector<std::string> asked_here;
    std::unique_ptr<Rig> rig;
    LoginRig() {
        const fs::path root = fs::canonical(home.path);
        const fs::path keys = root / ".ssh" / "nexus-git-mas";
        fs::create_directories(keys);
        std::ofstream(keys / "bo", std::ios::binary) << kBoDeployKey;
        (void)::chmod((keys / "bo").c_str(), 0600);
        std::ofstream(root / ".ssh" / "known_hosts") << "gate.fixture.test ssh-ed25519 AAAAfixture\n";
        rig = std::make_unique<Rig>([this, root](Rig&, BrokerConfig& cfg) {
            SshLoginEntry site;
            site.name = "site";
            site.host = "gate.fixture.test";
            site.host_key = "gate.fixture.test";
            site.user = "site-deploy";
            site.port = 2222;
            site.enabled = true;
            site.ais = {"bo"};
            SshLoginEntry self = site;
            self.name = "self";
            self.host = "here.fixture.test";
            cfg.directory.ssh_logins = {self, site};
            cfg.directory.ssh_login_home = root.string();
            cfg.directory.ssh_login_host_is_here = [this](const std::string& h) {
                asked_here.push_back(h);
                return h == "here.fixture.test";
            };
            // A deploy login reads no fleet: this fails the call if it is ever asked.
            cfg.ssh_fleet_read = [this](const CallerContext&, const std::string&, BrokerConfig::FleetReadDone,
                                        std::string& why) {
                ++fleet_reads;
                why = "no fleet read is due";
                return false;
            };
        });
    }
};

// A copied file lands under its own name and mode (v1 copy_out_of_home): scp names a remote folder's file by the name
// it is given.
void test_copy_to_keeps_name_and_mode() {
    Rig rig;
    const fs::path src = fs::path(rig.work_root) / "bo" / "deploy it.sh";
    std::ofstream(src) << "#!/bin/sh\n";
    CHECK(::chmod(src.c_str(), 0755) == 0);
    bool deferred = false;
    (void)rig.call(caller_named("bo"), 1, "nexus_ssh",
                   R"({"action":"copy_to","host":"bench1","path":"deploy it.sh","remote":"/tmp/"})", deferred);
    CHECK(deferred && rig.backend->calls == 1 && rig.backend->staged_name == "deploy it.sh");
    CHECK(rig.backend->staged_mode == 0755 && rig.backend->staged_seen == "#!/bin/sh");
    CHECK(any_holds(rig.backend->last.argv, "copy/deploy it.sh"));
}

// A copy looks at the run's cancel: one already cancelled stages nothing, and leaves a copy_from's place as it was.
void test_cancelled_copies() {
    ScopedTempDir t;
    const std::string root = fs::canonical(t.path).string();
    std::ofstream(fs::path(root) / "src") << std::string(200000, 's');
    std::ofstream(fs::path(root) / "dst") << "as it was";
    const std::atomic<bool> cancel{true};
    std::string why;
    CHECK(!confined_stage_copy_to(root, "src", root + "/staged", why, &cancel));
    CHECK(fs::file_size(fs::path(root) / "staged") == 0);
    CHECK(!confined_commit_copy_from(root + "/src", root, "dst", why, &cancel));
    CHECK(fs::file_size(fs::path(root) / "dst") == 9);
}

// An AI's own words that look like a key to a pattern are not refused, as v1 does not; the server's own secret is.
void test_ai_words_are_not_secrets() {
    Rig rig;
    bool deferred = false;
    (void)rig.call(caller_named("ada"), 1, "nexus_ssh",
                   R"({"action":"run","host":"bench1","command":"git switch ada/disk-nova-space-timer-fix"})", deferred);
    CHECK(deferred && rig.backend->calls == 1);
    (void)rig.call(caller_named("ada"), 2, "nexus_github",
                   std::string(R"({"args":["pr","view","42","--repo","robotgamedevelopers/nexus","--search",")") + kFakeToken +
                       "\"]}",
                   deferred);
    CHECK(rig.backend->calls == 1);
}

// A login with no .ssh directory: no fleet file, so ssh is left with no known hosts (it refuses the host), not an error.
void test_no_ssh_directory() {
    ScopedTempDir t;
    const std::string root = fs::canonical(t.path).string();
    std::ofstream(fs::path(root) / "known_hosts") << "stale\n";
    std::string why;
    CHECK(copy_fleet_known_hosts(root + "/none/nova-fleet.known_hosts", root + "/known_hosts", why));
    CHECK(!fs::exists(root + "/known_hosts"));
}

void test_registry_address_file() {
    ScopedTempDir t;
    const std::string path = (fs::canonical(t.path) / "nova-registry.json").string();
    FleetRegistryAddress a;
    std::string why;
    CHECK(read_fleet_registry_address(path, a, why) && a.password_secret == "NOVA_PG_CONFIG_PASSWORD" &&
          contains(a.dsn, "127.0.0.1"));
    std::ofstream(path) << R"({"dsn":"postgres://x@db.fixture.test/f","passwordSecret":"FIXTURE_PW"})";
    CHECK(::chmod(path.c_str(), 0600) == 0);
    CHECK(read_fleet_registry_address(path, a, why) && a.dsn == "postgres://x@db.fixture.test/f" &&
          a.password_secret == "FIXTURE_PW");
    std::ofstream(path, std::ios::trunc) << R"({"DSN":"postgres://y@db.fixture.test/f","passwordsecret":null,"note":7})";
    CHECK(read_fleet_registry_address(path, a, why) && a.dsn == "postgres://y@db.fixture.test/f" &&
          a.password_secret == "NOVA_PG_CONFIG_PASSWORD");
    CHECK(::chmod(path.c_str(), 0666) == 0);
    CHECK(!read_fleet_registry_address(path, a, why) && contains(why, "writable by no one else"));
    for (const char* bad : {"[]", R"({"dsn":""})", R"({"passwordSecret":"A B"})", R"({"dsn":7})", "{"}) {
        std::ofstream(path, std::ios::trunc) << bad;
        CHECK(::chmod(path.c_str(), 0600) == 0);
        CHECK(!read_fleet_registry_address(path, a, why) && contains(why, "CONFIG REFUSED"));
    }
}

void test_deploy_login_is_a_walled_run() {
    LoginRig l;
    Rig& rig = *l.rig;
    std::ofstream(fs::path(rig.work_root) / "bo" / "site.tgz") << "archive bytes\n";
    rig.backend->next.chunks = {{WalledStreamKind::Stdout, std::string("deployed ") + kBoDeployKey}};
    bool deferred = false, is_err = true;
    std::string text = reply_text(
        rig.call(caller_named("bo"), 1, "nexus_ssh",
                 R"({"action":"login","host":"site","login":"site-deploy","command":"deploy --staging v1","path":"site.tgz"})",
                 deferred),
        is_err);
    CHECK(deferred && !is_err && text.rfind("Exit 0\ndeployed ", 0) == 0 && l.fleet_reads == 0);
    CHECK(rig.backend->calls == 1 && l.asked_here == std::vector<std::string>{"gate.fixture.test"});
    // The wall opens the login's one port and grants no directory; the key is the run's own key file, never in argv,
    // in the environment or in the answer; the file for standard input is staged in scratch.
    CHECK(rig.wall.last_broker.net_tcp == std::vector<std::string>{"2222"} && rig.wall.last_broker.read_dirs.empty());
    CHECK(rig.backend->key_seen == kBoDeployKey && rig.backend->staged_seen == "archive bytes");
    const auto& argv = rig.backend->last.argv;
    CHECK(!any_holds(argv, "fixture-deploy-key") && !any_holds(rig.backend->last.base_environment, "fixture-deploy-key"));
    CHECK(!contains(text, "fixture-deploy-key"));
    CHECK(argv.size() > 12 && argv[3] == kBrokerKeyScript && argv[6] == "/bin/sh" && argv[10] == kScratchCopyFile &&
          argv[11] == "/usr/bin/ssh" && argv.back() == "deploy --staging v1" &&
          argv[argv.size() - 2] == "site-deploy@gate.fixture.test");
    CHECK(any_holds(argv, std::string("IdentityFile=") + kBrokerKeyFileToken) &&
          any_holds(argv, "-oUserKnownHostsFile=known_hosts") && any_holds(argv, "-oHostKeyAlias=gate.fixture.test") &&
          any_holds(argv, "-oIdentityAgent=none"));
    for (const std::string& a : argv) CHECK(a != "-i" && !contains(a, ".ssh/"));
    // No deadline of its own: v1's FOREVER.
    CHECK(rig.backend->last_deadline_ms == rig.now_ms + static_cast<std::uint64_t>(kBrokerForeverSeconds) * 1000ULL);

    // With no file for standard input ssh runs directly.
    text = reply_text(rig.call(caller_named("bo"), 2, "nexus_ssh",
                               R"({"action":"login","host":"site","login":"site-deploy","command":"sites","timeoutSeconds":30})",
                               deferred),
                      is_err);
    CHECK(deferred && !is_err && rig.backend->calls == 2 && rig.backend->last.argv[6] == "/usr/bin/ssh");
}

void test_deploy_login_refusals_run_nothing() {
    LoginRig l;
    Rig& rig = *l.rig;
    bool deferred = false, is_err = false;
    int id = 0;
    const auto said = [&](const std::string& who, const std::string& args) {
        return reply_text(rig.call(caller_named(who), ++id, "nexus_ssh", args, deferred), is_err);
    };
    // Found on the worker: this machine, and a file over the limit. v1's words, with nothing in front.
    std::string text = said("bo", R"({"action":"login","host":"self","login":"site-deploy","command":"sites"})");
    CHECK(deferred && is_err &&
          text == "The deploy login site-deploy@self is on this machine: a deploy login is always another machine's.");
    std::error_code ec;
    const fs::path big = fs::path(rig.work_root) / "bo" / "big";
    std::ofstream(big).flush();
    fs::resize_file(big, kSshLoginStdinMost + 1, ec);  // sparse
    text = said("bo", R"({"action":"login","host":"site","login":"site-deploy","command":"sites","path":"big"})");
    CHECK(!ec && deferred && is_err && text == "The file for standard input is over 512 MiB, the most a deploy login takes.");
    // Found at once: another AI's route, and a run that names a login.
    text = said("ada", R"({"action":"login","host":"site","login":"site-deploy","command":"sites"})");
    CHECK(!deferred && is_err && contains(text, "No deploy login"));
    CHECK(rig.backend->calls == 0 && l.fleet_reads == 0);
}
#endif

}  // namespace

const std::string kLive =
    "[nexus: interrupted \xE2\x80\x94 the person just sent a live message; end this turn immediately with one short line "
    "or no tool calls so their message runs now]";

// The person's message is to run now while the AI is in a call: v1's sentence at once. nexus_ssh's job is started once, runs
// on, is named with how to look at it, and is not on the ledger, as in v1.
void test_a_live_message_ends_a_call() {
    const std::string job = "00000000000000ab";
    Rig rig([&job](Rig&, BrokerConfig& cfg) { cfg.directory.ssh_job_id = [job] { return job; }; });
    bool deferred = false, is_err = false;
    const std::string left = "\n(remote nexus_ssh job " + job + " on bench1 continues running in the background)\n"
                             "Wait for it with nexus_ssh action wait, host bench1, job " + job +
                             " (timeoutSeconds 0 only looks; any length, no upper limit). Nothing was stopped.";
    const std::string unsure = "\nThe command may or may not have started there: look with nexus_ssh action wait, host bench1, job " +
                               job + ", timeoutSeconds 0.";
    const char* run = R"({"action":"run","host":"bench1","command":"make all","timeoutSeconds":3600})";
    const char* wait = R"({"action":"wait","host":"bench1","job":"00000000000000ab","timeoutSeconds":3600})";
    const char* watch = R"({"args":["run","watch","42","--repo","robotgamedevelopers/nexus"]})";
    const char* copy = R"({"action":"copy_from","host":"bench1","remote":"out","path":"got"})";
    // Answered at once, before the program it ends has gone.
    rig.backend->meanwhile = [&rig] {
        CHECK(!rig.live.end("s-bo") && rig.live.end("s-ada"));
        (void)rig.coord.drain_completions();
    };
    int id = 0;
    const auto ask = [&](const char* tool, const char* args) {
        const std::string text = reply_text(rig.call(caller_named("ada"), ++id, tool, args, deferred), is_err);
        CHECK(deferred && !is_err && rig.live.size() == 0 && rig.srv->ledger().list("ada").empty());
        return text;
    };
    rig.backend->next.chunks = {{WalledStreamKind::Stdout, "nexus-job-started " + job + "\n"}};
    CHECK(ask("nexus_ssh", run) == kLive + left);
    CHECK(rig.backend->calls == 1);
    rig.backend->next.chunks.clear();
    CHECK(ask("nexus_ssh", run) == kLive + unsure);
    CHECK(ask("nexus_ssh", wait) == kLive + left);
    CHECK(ask("nexus_ssh", copy) == kLive);
    CHECK(ask("nexus_github", watch) == kLive);
    CHECK(rig.backend->calls == 5);

    // The harness gave the call up: no one reads the answer, so the job goes on the ledger.
    rig.backend->next.chunks = {{WalledStreamKind::Stdout, "nexus-job-started " + job + "\n"}};
    rig.backend->meanwhile = [&] { rig.live.give_up(caller_named("ada"), "i:" + std::to_string(id)); };
    CHECK(reply_text(rig.call(caller_named("ada"), ++id, "nexus_ssh", run, deferred), is_err) == kLive + left);
    CHECK(rig.srv->ledger().list("ada").size() == 1);

    // One waits already: nothing is run. Nor is what ended by itself, or an AI with none, told of one.
    rig.backend->meanwhile = {};
    rig.message = true;
    const int before = rig.backend->calls;
    bool err = false;
    std::string at_once;
    (void)rig.srv->handle_json(caller_named("ada"),
                               R"({"jsonrpc":"2.0","id":90,"method":"tools/call","params":{"name":"nexus_ssh","arguments":)" +
                                   std::string(run) + "}}",
                               [&at_once](std::string s) { at_once = std::move(s); });
    CHECK(reply_text(at_once, err) == kLive && !err && rig.backend->calls == before);
    CallerContext child = caller_named("ada");
    child.is_child = true;
    rig.backend->next.chunks = {{WalledStreamKind::Stdout, "nexus-job-exit " + job + " 0 5\ndone\n"}};
    CHECK(reply_text(rig.call(child, 91, "nexus_ssh", run, deferred), is_err) == "Exit 0\ndone\n");
}

// A message that comes while nexus_ssh still reads the fleet: the call ends there, and nothing is run.
void test_a_live_message_ends_the_fleet_read() {
    FleetRig f;
    bool is_err = false;
    std::string late;
    const std::string rpc = R"({"jsonrpc":"2.0","id":1,"method":"tools/call","params":{"name":"nexus_ssh","arguments":)"
                            R"({"action":"run","host":"bench2.tailfake.ts.net","command":"uptime"}}})";
    CHECK(f.rig->srv->handle_json(admin_named("ada"), rpc, [&late](std::string s) { late = std::move(s); }).empty());
    CHECK(f.rig->live.size() == 1 && f.rig->live.end("s-ada"));
    (void)f.rig->coord.drain_completions();
    CHECK(reply_text(late, is_err) == kLive && !is_err);
    while (f.rig->coord.run_next_manual_work()) {}
    (void)f.rig->coord.drain_completions();
    CHECK(f.rig->backend->calls == 0 && f.rig->live.size() == 0);
}

// A call ended when its fleet read is over and its command not yet submitted: nothing is run. A person's stop there ends it
// as well, though the AI is started again before the loop comes round.
void test_a_call_is_ended_between_its_two_jobs() {
    for (const int how : {0, 1, 2}) {
        FleetRig f;
        bool is_err = false;
        std::string late;
        const std::string rpc = R"({"jsonrpc":"2.0","id":1,"method":"tools/call","params":{"name":"nexus_ssh","arguments":)"
                                R"({"action":"run","host":"bench2.tailfake.ts.net","command":"uptime"}}})";
        CHECK(f.rig->srv->handle_json(admin_named("ada"), rpc, [&late](std::string s) { late = std::move(s); }).empty());
        CHECK(f.rig->coord.run_next_manual_work());
        if (how == 0) CHECK(f.rig->live.end("s-ada"));
        if (how == 1) f.rig->live.give_up(admin_named("ada"), "i:1");
        if (how == 2) {
            f.rig->coord.on_ai_stopped("ada");
            f.rig->coord.on_ai_resumed("ada");
        }
        for (int i = 0; i < 4; ++i) {
            (void)f.rig->coord.drain_completions();
            (void)f.rig->coord.run_next_manual_work();
        }
        const std::string said = reply_text(late, is_err);
        CHECK(f.rig->backend->calls == 0 && f.rig->live.size() == 0);
        CHECK(how == 2 ? is_err && contains(said, "STOPPED") : !is_err && said == kLive);
    }
}

// A command that may run on a machine is named to an AI that reads the answer, or is on the ledger, once, whatever ended the
// call, how often and when. `then`: once the call has begun to be ended; ledger: what is on it at last.
void test_a_remote_job_is_never_lost() {
    enum When { kRuns, kReturning, kBefore };
    struct Case {
        const char* name;
        When when;
        bool started;               // the machine has said so
        std::string does;           // m: the message, g: the harness gives up, c: the connection closes, d: the loop's turn,
                                    // s: the person's stop, p: his prompt after it
        const char* says;           // left, unsure, or none: no answer is given
        std::size_t ledger;
    };
    const Case cases[] = {
        {"the message", kRuns, true, "md", "left", 0},
        {"as the backend returns", kReturning, true, "md", "left", 0},
        {"as the backend returns, unsaid", kReturning, false, "md", "unsure", 0},
        {"as its time ran out", kReturning, true, "m", "left", 0},
        {"before the start", kBefore, false, "md", "unsure", 0},
        {"given up as the backend returns", kReturning, true, "gd", "left", 1},
        {"the message, then given up", kRuns, true, "mgd", "left", 1},
        {"given up, then the message", kRuns, true, "gmd", "left", 1},
        {"given up as the answer went out", kRuns, true, "mdg", "left", 1},
        {"given up, then closed", kRuns, true, "gcd", "none", 1},
        {"the message, then closed", kRuns, true, "mcd", "none", 1},
        {"closed", kRuns, true, "cd", "none", 1},
        {"closed before the start", kBefore, false, "cd", "none", 1},
        // A stop clears everything: on no ledger, whatever comes later, and the server's log says that it runs on.
        {"stopped", kRuns, true, "sd", "left", 0},
        {"stopped, then closed", kRuns, true, "scd", "none", 0},
        {"closed and stopped", kReturning, true, "csd", "none", 0},
        {"stopped and prompted", kRuns, true, "spd", "left", 0},
        {"stopped, closed and prompted", kRuns, true, "scpd", "none", 0},
        {"closed, stopped and prompted", kRuns, true, "cspd", "none", 0},
        {"answered, stopped and prompted, then given up", kRuns, true, "mdspg", "left", 0},
        {"given up, stopped and prompted", kRuns, true, "gspd", "left", 0},
    };
    const std::string job = "00000000000000ab";
    for (const Case& c : cases) {
        Rig rig([&job](Rig&, BrokerConfig& cfg) { cfg.directory.ssh_job_id = [job] { return job; }; });
        const auto turn = [&rig] {
            rig.live.look();
            (void)rig.coord.drain_completions();
        };
        const auto act = [&] {
            for (const char what : c.does) {
                if (what == 'm') (void)rig.live.end("s-ada");
                if (what == 'g') rig.live.give_up(caller_named("ada"), "i:1");
                if (what == 'c') rig.coord.on_connection_closed(7);
                if (what == 's') {
                    rig.live.forget("Ada");
                    rig.coord.on_ai_stopped("ada");
                }
                if (what == 'p') rig.coord.on_ai_resumed("ada");
                if (what == 'd') turn();
            }
        };
        (c.when == kBefore ? rig.backend->before : rig.backend->meanwhile) = act;
        rig.backend->returning = rig.backend->next.timed_out = c.when == kReturning;
        if (c.started) rig.backend->next.chunks = {{WalledStreamKind::Stdout, "nexus-job-started " + job + "\n"}};
        std::string late;
        CHECK(rig.srv->handle_json(caller_named("ada"),
                                   R"({"jsonrpc":"2.0","id":1,"method":"tools/call","params":{"name":"nexus_ssh","arguments":)"
                                   R"({"action":"run","host":"bench1","command":"make all","timeoutSeconds":3600}}})",
                                   [&late](std::string s) { late = std::move(s); }).empty());
        CHECK(rig.coord.run_next_manual_work());
        turn();
        turn();
        bool is_err = false;
        const std::string text = reply_text(late, is_err);
        const std::string says = late.empty()                                                       ? "none"
                                 : contains(text, "job " + job + " on bench1 continues running")   ? "left"
                                 : contains(text, "may or may not have started") && contains(text, job) ? "unsure"
                                                                                                    : "nothing of it: " + text;
        const std::size_t kept = rig.srv->ledger().list("ada").size();
        if (says != c.says || kept != c.ledger) {
            std::fprintf(stderr, "%s: said %s, %zu on the ledger\n", c.name, says.c_str(), kept);
        }
        CHECK(says == c.says && kept == c.ledger);
        const bool stopped = std::string(c.does).find('s') != std::string::npos;
        CHECK(rig.log.size() == (stopped ? 1u : 0u));
        if (stopped && !rig.log.empty()) CHECK(contains(rig.log[0], "nexus_ssh job " + job + " on bench1 of ada runs on"));
        CHECK(rig.backend->calls == 1 && rig.live.size() == 0);
    }
    // One that never started is on no ledger.
    Rig rig;
    rig.backend->no_launch = true;
    rig.backend->before = [&rig] { rig.coord.on_connection_closed(7); };
    (void)rig.srv->handle_json(caller_named("ada"),
                               R"({"jsonrpc":"2.0","id":1,"method":"tools/call","params":{"name":"nexus_ssh","arguments":)"
                               R"({"action":"run","host":"bench1","command":"make all"}}})", [](std::string) {});
    CHECK(rig.coord.run_next_manual_work());
    rig.live.look();
    CHECK(rig.backend->calls == 1 && rig.srv->ledger().list("ada").empty());
}

// A harness's cancel finds its own connection's answer, however many others were given since, and none once it has closed.
void test_a_late_cancel_finds_its_own_answer() {
    AsyncJobCoordinator jobs{/*manual_executor=*/true};
    engine::LiveCalls live(jobs, {});
    const auto answered = [&](const std::string& connection, int& kept) {
        CallerContext c = caller_named("ada");
        c.connection = connection;
        c.request = "i:1";
        const auto listed = live.put(c);
        (void)listed->keeps(std::make_shared<std::atomic<bool>>(true), [&kept] { ++kept; }, "a job");
        listed->answered(/*over=*/false);
        return c;
    };
    int mine = 0, gone = 0, others = 0;
    const CallerContext a = answered("1.1", mine), b = answered("2.1", gone);
    for (int i = 0; i < 100; ++i) (void)answered("3." + std::to_string(i), others);
    live.closed("2.1");
    live.give_up(a, "i:1");
    live.give_up(a, "i:1");
    live.give_up(b, "i:1");
    CHECK(mine == 1 && gone == 0 && others == 0);
}

// Whose calls a message ends: the AI's own, and with them its sub-agents' of the same turn over their own connection.
void test_whose_calls_a_message_ends() {
    AsyncJobCoordinator jobs{/*manual_executor=*/true};
    const AsyncConnectionTag conn = jobs.open_connection(1);
    std::uint64_t turn = 3;
    engine::LiveCalls::Config cfg;
    cfg.open_turn = [&turn](const std::string&) { return turn; };
    cfg.own = [](const engine::LiveCalls::Call& call) { return call.request == "own"; };
    engine::LiveCalls live(jobs, cfg);
    std::map<std::string, std::string> said;
    std::vector<std::shared_ptr<engine::LiveCalls::Listed>> listed;
    const auto put = [&](const std::string& name, const std::string& request, bool child) {
        CallerContext c = caller_named("ada");
        c.request = request;
        c.is_child = child;
        listed.push_back(live.put(c));
        engine::AsyncJobSpec spec;
        spec.ai_name = "ada";
        spec.conn = conn;
        spec.tool_name = "nexus_ssh";
        spec.on_reply = [&said, name](std::string kind) { said[name] = std::move(kind); };
        spec.make_cancel_reply = [] { return std::string("ended"); };
        std::uint64_t job = 0;
        CHECK(jobs.submit(std::move(spec), &job).ok());
        listed.back()->set_job(job);
    };
    put("a child's of the turn before", "", true);
    turn = 4;
    put("a sub-agent's", "sub", false);
    put("a child's", "", true);
    CHECK(!live.end("s-ada"));  // the AI's own turn is in none
    put("its own", "own", false);
    CHECK(live.end("s-ada") && !live.end("s-ada"));
    (void)jobs.drain_completions();
    CHECK(said.size() == 2 && said["its own"] == "ended" && said["a child's"] == "ended");
    CHECK(listed[3]->by_message() && listed[2]->by_message() && !listed[1]->by_message() && !listed[0]->by_message());
}

int main() {
#if !defined(_WIN32)
    test_registry_password_by_a_file();
#endif
    test_github_admin_token_injected_redacted_no_cap();
    test_github_timeout_bounds_as_v1();
    test_github_timed_out_words();
    test_a_live_message_ends_a_call();
    test_a_live_message_ends_the_fleet_read();
    test_a_call_is_ended_between_its_two_jobs();
    test_a_remote_job_is_never_lost();
    test_a_late_cancel_finds_its_own_answer();
    test_whose_calls_a_message_ends();
    test_github_without_token_runs_nothing();
    test_github_non_admin_runs_as_broker();
    test_ssh_copies_stage_in_scratch();
    test_identity_from_connection_only();
    test_ssh_admin_plan_and_deadlines();
    test_ssh_timed_out_says_limit();
    test_output_mapping();
    test_sync_path_and_plan();
    test_fleet_rows_match_and_logins();
    test_reaches_here_as_v1();
    test_fleet_known_hosts_copy();
    test_read_fleet_for();
    test_ssh_hosts_from_registry();
    test_ssh_logins_by_machine_and_registry_failure();
    test_the_admins_key_is_where_v1_had_it();
    test_ssh_run_key_is_callers_only();
    test_ssh_run_key_refusals();
    test_runner_key_rules();
    test_the_script_is_v1s();
    test_job_words_as_v1();
    test_job_reply_keeps_the_last_byte();
    test_copy_to_makes_missing_folder();
#if !defined(_WIN32)
    test_copy_to_keeps_name_and_mode();
    test_cancelled_copies();
    test_ai_words_are_not_secrets();
    test_no_ssh_directory();
    test_registry_address_file();
    test_deploy_login_is_a_walled_run();
    test_deploy_login_refusals_run_nothing();
#endif
    if (g_failures != 0) {
        std::fprintf(stderr, "broker_walled_run_test: %d check(s) failed\n", g_failures);
        return 1;
    }
    std::printf("broker walled run ok\n");
    return 0;
}
