// Unit tests for WalledRunMode::BrokerOwned (row 1.12, t-sp-ssh-github): the broker's own run on a caller's behalf.
// Manual AsyncJobCoordinator, fake wall builder, fake process backend, fake clock: no OS process, no real clock, no
// socket, no sleep. Every name and path is made up.
#include "app/engine/walled_runner.h"

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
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
using namespace nexus::app::engine;
using nexus::core::platform::Code;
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

struct ScopedTempDir {
    fs::path path;
    ScopedTempDir() {
        static std::atomic<std::uint64_t> seq{0};
        path = fs::temp_directory_path() /
               ("nx_wrun_broker_" + std::to_string(nexus::core::platform::current_process_id()) + "_" +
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

class FakeWall final : public SeatWallBuilder {
public:
    mutable int seat_calls = 0;
    mutable int broker_calls = 0;
    mutable BrokerWallRequest last;
    bool refuse_broker = false;

    Status wrap_seat_argv(const SeatWallRequest&, std::vector<std::string>& argv, std::vector<std::string>&,
                          std::vector<int>&) const override {
        ++seat_calls;
        argv.insert(argv.begin(), "/fake/seat-wall");
        return Status{};
    }
    Status wrap_broker_argv(const BrokerWallRequest& req, std::vector<std::string>& argv, std::vector<std::string>&,
                            std::vector<int>&) const override {
        ++broker_calls;
        last = req;
        if (refuse_broker) return Status{Code::invalid, 0, "fake broker wall refused"};
        argv.insert(argv.begin(), "/fake/broker-wall");
        return Status{};
    }
};

// A builder with no broker wall of its own: the base class refuses.
class SeatOnlyWall final : public SeatWallBuilder {
public:
    Status wrap_seat_argv(const SeatWallRequest&, std::vector<std::string>&, std::vector<std::string>&,
                          std::vector<int>&) const override {
        return Status{};
    }
};

class FakeBackend final : public WalledProcessBackend {
public:
    int calls = 0;
    WalledPreparedSpawn last;
    std::map<std::string, std::string> secrets;
    bool scratch_existed_during_run = false;
    bool saw_staged = false;
    bool hold_for_cancel = false;

    Status execute(const WalledPreparedSpawn& prepared,
                   const std::vector<std::pair<std::string, vault::SecretBytes>>& injected, std::uint64_t,
                   const std::atomic<bool>& cancel_requested, const WalledBackendCallbacks& cb,
                   WalledBackendOutcome& out) override {
        ++calls;
        last = prepared;
        secrets.clear();
        for (const auto& [k, v] : injected) secrets[k] = std::string(v.view_utf8());
        std::error_code ec;
        scratch_existed_during_run = !prepared.scratch_dir.empty() && fs::is_directory(prepared.scratch_dir, ec);
        saw_staged = !prepared.scratch_dir.empty() && fs::exists(fs::path(prepared.scratch_dir) / "staged", ec);
        if (!prepared.scratch_dir.empty()) {
            std::ofstream(fs::path(prepared.scratch_dir) / "landed") << "landed-bytes";
        }
        if (cb.on_spawned) cb.on_spawned();
        out.launched = true;
        if (cb.on_raw_chunk) cb.on_raw_chunk(WalledStreamKind::Stdout, "ran\n");
        out.cancelled = hold_for_cancel && cancel_requested.load();
        out.exit_code = 0;
        return Status{};
    }
};

struct Rig {
    ScopedTempDir tmp;
    fs::path state, broker, gh, ssh, work_bo;
    AsyncJobCoordinator coord{/*manual_executor=*/true};
    AsyncConnectionTag conn;
    FakeWall wall;
    std::shared_ptr<FakeBackend> backend = std::make_shared<FakeBackend>();
    std::unique_ptr<WalledProcessRunner> runner;

    explicit Rig(const SeatWallBuilder* builder = nullptr, std::string broker_root_override = "-") {
        state = tmp.path / "state";
        broker = tmp.path / "broker";
        gh = broker / "gh";
        ssh = broker / "ssh";
        work_bo = state / "work" / "bo";
        std::error_code ec;
        for (const fs::path& p : {gh, ssh, work_bo}) fs::create_directories(p, ec);
#if !defined(_WIN32)
        (void)::chmod(broker.c_str(), 0700);
#endif
        conn = coord.open_connection(5);
        WalledRunnerConfig cfg;
        cfg.state_dir = state.string();
        cfg.wall_builder = builder != nullptr ? builder : &wall;
        cfg.backend = backend;
        cfg.clock_ms = []() { return std::uint64_t{1000}; };
        cfg.broker_root = broker_root_override == "-" ? broker.string() : broker_root_override;
        const std::string work = work_bo.string();
        cfg.seat_lookup = [work](std::string_view ai, AsyncConnectionTag) -> std::optional<WalledSeatConfig> {
            if (ai != "bo" && ai != "ada") return std::nullopt;
            WalledSeatConfig sc;
            sc.seat_name = std::string(ai);
            sc.is_admin = ai == "ada";
            sc.rw_roots = {work};
            return sc;
        };
        runner = std::make_unique<WalledProcessRunner>(coord, std::move(cfg));
    }

    WalledRunRequest request(const std::string& ai = "bo") const {
        WalledRunRequest r;
        r.caller_ai = ai;
        r.conn = conn;
        r.tool_name = "nexus_github";
        r.mode = WalledRunMode::BrokerOwned;
        r.argv = {"/fake/bin/gh", "pr", "list"};
        r.server_env = {"GH_CONFIG_DIR=" + gh.string(), "SSH_AUTH_SOCK=/never/passed"};
        r.broker_grant.read_dirs = {gh.string(), ssh.string()};
        r.broker_grant.net_tcp = {"443", "22"};
        r.timeout_ms = 60000;
        return r;
    }

    std::size_t runs_left() const {
        std::error_code ec;
        std::size_t n = 0;
        for (fs::directory_iterator it(broker / "runs", ec), end; !ec && it != end; it.increment(ec)) ++n;
        return n;
    }
};

#if !defined(_WIN32)
bool contains(const std::string& hay, const std::string& needle) { return hay.find(needle) != std::string::npos; }

void give_secret(WalledRunRequest& req, const std::string& name, const std::string& value) {
    req.secret_names = {name};
    req.fetch_secrets = [name, value](std::vector<std::pair<std::string, vault::SecretBytes>>& out) {
        out.emplace_back(name, vault::SecretBytes(std::string_view(value)));
        return Status{};
    };
}

// The secret the server holds for a run, found in the words of its argv: nothing is spawned, the words name the secret
// and not its value, and the scratch directory goes.
void test_secret_in_argv_is_refused_at_the_start() {
    Rig rig;
    WalledRunRequest req = rig.request();
    give_secret(req, "GH_TOKEN", "fixture-broker-token-91");
    req.argv.push_back("--title=fixture-broker-token-91");
    std::optional<WalledRunResult> got;
    CHECK(rig.runner->submit(std::move(req), [&](WalledRunResult r) { got = std::move(r); }).ok());
    CHECK(rig.coord.run_next_manual_work());
    (void)rig.coord.drain_completions();
    CHECK(rig.backend->calls == 0);
    CHECK(got.has_value() && !got->ok && contains(got->error, "the secret GH_TOKEN is in argv"));
    CHECK(got.has_value() && !contains(got->error, "fixture-broker-token-91"));
    CHECK(rig.runs_left() == 0);
}

// A non-admin caller's broker run: the broker wall alone, the grant inside broker_root, a scratch directory that
// is the working directory during the run and is gone afterwards, the secret injected, ssh's agent env not passed.
void test_broker_run_walls_and_scratch() {
    Rig rig;
    WalledRunRequest req = rig.request();
    give_secret(req, "GH_TOKEN", "fixture-broker-token-91");
    std::optional<WalledRunResult> got;
    CHECK(rig.runner->submit(std::move(req), [&](WalledRunResult r) { got = std::move(r); }).ok());
    CHECK(rig.wall.broker_calls == 1 && rig.wall.seat_calls == 0);
    CHECK(rig.wall.last.run_name == "bo");
    CHECK(rig.wall.last.read_dirs.size() == 2);
    for (const std::string& rd : rig.wall.last.read_dirs) {
        CHECK(contains(rd, "/broker/"));
        CHECK(!contains(rd, "/work/"));
    }
    CHECK(rig.wall.last.net_tcp == (std::vector<std::string>{"443", "22"}));
    CHECK(contains(rig.wall.last.scratch_dir, "/broker/runs/bo-"));
    CHECK(rig.runs_left() == 0);  // the plan made to check the request is released; the start makes the run's own

    CHECK(rig.coord.run_next_manual_work());
    CHECK(rig.wall.broker_calls == 2 && rig.wall.seat_calls == 0);
    CHECK(rig.coord.drain_completions() == 1);
    CHECK(got.has_value() && got->ok && got->stdout_text == "ran\n");
    CHECK(rig.backend->scratch_existed_during_run);
    CHECK(!rig.backend->last.unwalled);
    CHECK(!rig.backend->last.argv.empty() && rig.backend->last.argv[0] == "/fake/broker-wall");
    CHECK(rig.backend->last.working_directory == rig.backend->last.scratch_dir);
    CHECK(rig.backend->secrets["GH_TOKEN"] == "fixture-broker-token-91");
    bool agent_env = false;
    for (const std::string& kv : rig.backend->last.base_environment) {
        if (kv.rfind("SSH_AUTH_SOCK=", 0) == 0) agent_env = true;
    }
    CHECK(!agent_env);
    CHECK(rig.runs_left() == 0);
}

// The admin's broker run is walled too: BrokerOwned never runs unwalled.
void test_admin_broker_run_is_walled() {
    Rig rig;
    std::optional<WalledRunResult> got;
    CHECK(rig.runner->submit(rig.request("ada"), [&](WalledRunResult r) { got = std::move(r); }).ok());
    CHECK(rig.coord.run_next_manual_work());
    (void)rig.coord.drain_completions();
    CHECK(rig.wall.broker_calls == 2);  // at submit, to check it, and at the start
    CHECK(!rig.backend->last.unwalled);
    CHECK(rig.runs_left() == 0);
}

// Every way a broker grant or request could reach past the broker's own files is refused before anything is made.
void test_refusals() {
    struct Case {
        const char* what;
        std::function<void(Rig&, WalledRunRequest&)> edit;
    };
    const std::vector<Case> cases = {
        {"grant outside broker_root", [](Rig& r, WalledRunRequest& q) { q.broker_grant.read_dirs = {r.work_bo.string()}; }},
        {"grant is broker_root", [](Rig& r, WalledRunRequest& q) { q.broker_grant.read_dirs = {r.broker.string()}; }},
        {"grant in runs/", [](Rig& r, WalledRunRequest& q) {
             std::error_code ec;
             fs::create_directories(r.broker / "runs" / "x", ec);
             q.broker_grant.read_dirs = {(r.broker / "runs" / "x").string()};
         }},
        {"relative grant", [](Rig&, WalledRunRequest& q) { q.broker_grant.read_dirs = {"broker/gh"}; }},
        {"bad port", [](Rig&, WalledRunRequest& q) { q.broker_grant.net_tcp = {"22x"}; }},
        {"port 0", [](Rig&, WalledRunRequest& q) { q.broker_grant.net_tcp = {"0"}; }},
        {"untrusted env", [](Rig&, WalledRunRequest& q) { q.untrusted_env = {"LANG=C"}; }},
        {"seat rw path", [](Rig& r, WalledRunRequest& q) { q.narrow_rw_paths = {r.work_bo.string()}; }},
        {"seat ro path", [](Rig& r, WalledRunRequest& q) { q.narrow_ro_paths = {r.work_bo.string()}; }},
        {"working directory", [](Rig& r, WalledRunRequest& q) { q.working_directory = r.work_bo.string(); }},
        {"seat network", [](Rig&, WalledRunRequest& q) { q.inherit_session_net_tcp = true; }},
        {"relative program", [](Rig&, WalledRunRequest& q) { q.argv = {"gh", "pr", "list"}; }},
        {"unknown caller", [](Rig&, WalledRunRequest& q) { q.caller_ai = "cy"; }},
    };
    for (const Case& c : cases) {
        Rig rig;
        WalledRunRequest req = rig.request();
        c.edit(rig, req);
        const std::size_t before = rig.runs_left();
        const Status st = rig.runner->submit(std::move(req), [](WalledRunResult) {});
        if (st.ok()) std::fprintf(stderr, "case accepted: %s\n", c.what);
        CHECK(!st.ok());
        CHECK(rig.backend->calls == 0);
        CHECK(rig.wall.seat_calls == 0);
        CHECK(rig.wall.broker_calls == 0);
        CHECK(rig.runs_left() == before);
    }
}

// A grant in any other mode is refused: only BrokerOwned takes one.
void test_grant_only_in_broker_mode() {
    Rig rig;
    WalledRunRequest req = rig.request();
    req.mode = WalledRunMode::SeatWorkspace;
    req.tool_name = "project_shell";
    const Status st = rig.runner->submit(std::move(req), [](WalledRunResult) {});
    CHECK(!st.ok() && contains(st.what, "BrokerOwned runs only"));
    CHECK(rig.wall.seat_calls == 0);
}

// No broker_root, or one that is or contains state_dir: refused.
void test_broker_root_rules() {
    {
        Rig rig(nullptr, "");
        CHECK(!rig.runner->submit(rig.request(), [](WalledRunResult) {}).ok());
    }
    {
        Rig probe;  // broker_root set to the layout's root, which contains its state dir
        WalledRunnerConfig cfg;
        cfg.state_dir = probe.state.string();
        cfg.wall_builder = &probe.wall;
        cfg.backend = probe.backend;
        cfg.broker_root = probe.tmp.path.string();
        cfg.seat_lookup = [](std::string_view, AsyncConnectionTag) -> std::optional<WalledSeatConfig> {
            WalledSeatConfig sc;
            sc.seat_name = "bo";
            sc.rw_roots = {"/nonexistent"};
            return sc;
        };
        WalledProcessRunner wide(probe.coord, std::move(cfg));
        WalledRunRequest req = probe.request();
        req.broker_grant.read_dirs = {probe.gh.string()};
        const Status st = wide.submit(std::move(req), [](WalledRunResult) {});
        CHECK(!st.ok() && contains(st.what, "state_dir"));
    }
}

// A wall builder with no broker wall refuses, and the scratch directory made for the run is removed.
void test_fail_closed_wall_removes_scratch() {
    {
        SeatOnlyWall seat_only;
        Rig rig(&seat_only);
        const Status st = rig.runner->submit(rig.request(), [](WalledRunResult) {});
        CHECK(!st.ok() && contains(st.what, "no broker wall"));
        CHECK(rig.backend->calls == 0);
        CHECK(rig.runs_left() == 0);
    }
    {
        Rig rig;
        rig.wall.refuse_broker = true;
        CHECK(!rig.runner->submit(rig.request(), [](WalledRunResult) {}).ok());
        CHECK(rig.runs_left() == 0);
    }
}

// A run dropped before its worker runs (the connection closed, the coordinator shut down) leaves no scratch.
void test_dropped_run_leaves_no_scratch() {
    Rig rig;
    {
        AsyncJobCoordinator coord(/*manual_executor=*/true);
        const AsyncConnectionTag conn = coord.open_connection(9);
        WalledRunnerConfig cfg;
        cfg.state_dir = rig.state.string();
        cfg.wall_builder = &rig.wall;
        cfg.backend = rig.backend;
        cfg.broker_root = rig.broker.string();
        cfg.seat_lookup = [&rig](std::string_view, AsyncConnectionTag) -> std::optional<WalledSeatConfig> {
            WalledSeatConfig sc;
            sc.seat_name = "bo";
            sc.rw_roots = {rig.work_bo.string()};
            return sc;
        };
        WalledProcessRunner runner(coord, std::move(cfg));
        WalledRunRequest req = rig.request();
        req.conn = conn;
        CHECK(runner.submit(std::move(req), [](WalledRunResult) {}).ok());
        CHECK(rig.runs_left() == 0);
        coord.on_connection_closed(9);
        coord.shutdown();
    }
    CHECK(rig.backend->calls == 0);
    CHECK(rig.runs_left() == 0);
}

// An AI whose tab the connection does not name (seat_lookup refuses to choose one) still gets its broker run, which is
// given nothing of any tab; a seat run is still refused, and so is a caller the server does not know.
void test_caller_with_several_tabs() {
    Rig rig;
    AsyncJobCoordinator coord{/*manual_executor=*/true};
    const AsyncConnectionTag conn = coord.open_connection(11);
    WalledRunnerConfig cfg;
    cfg.state_dir = rig.state.string();
    cfg.wall_builder = &rig.wall;
    cfg.backend = rig.backend;
    cfg.broker_root = rig.broker.string();
    cfg.seat_lookup = [](std::string_view, AsyncConnectionTag) -> std::optional<WalledSeatConfig> { return std::nullopt; };
    cfg.broker_caller_lookup = [](std::string_view ai, AsyncConnectionTag) -> std::optional<WalledSeatConfig> {
        if (ai != "bo") return std::nullopt;
        WalledSeatConfig sc;
        sc.seat_name = "bo";
        return sc;
    };
    WalledProcessRunner runner(coord, std::move(cfg));
    WalledRunRequest req = rig.request();
    req.conn = conn;
    CHECK(runner.submit(std::move(req), [](WalledRunResult) {}).ok());
    CHECK(coord.run_next_manual_work() && rig.backend->calls == 1);
    WalledRunRequest seat = rig.request();
    seat.conn = conn;
    seat.mode = WalledRunMode::SeatWorkspace;
    seat.broker_grant = {};
    seat.server_env.clear();
    CHECK(!runner.submit(std::move(seat), [](WalledRunResult) {}).ok());
    WalledRunRequest stranger = rig.request("cy");
    stranger.conn = conn;
    CHECK(!runner.submit(std::move(stranger), [](WalledRunResult) {}).ok());
}

// broker_before fills the scratch directory before the program runs; broker_after reads what it left, before the
// directory goes. Both run on the worker (the manual executor here), never on the loop.
void test_hooks_fill_and_read_scratch() {
    Rig rig;
    WalledRunRequest req = rig.request();
    std::string before_dir, landed;
    req.broker_before = [&](const std::string& dir, const std::atomic<bool>&) {
        before_dir = dir;
        std::ofstream(fs::path(dir) / "staged") << "staged-bytes";
        return Status{};
    };
    req.broker_after = [&](const std::string& dir, const WalledBackendOutcome& out, const std::atomic<bool>&) {
        std::ifstream in(fs::path(dir) / "landed");
        std::getline(in, landed);
        return out.exit_code == 0 ? Status{} : Status{Code::invalid, 0, "nonzero"};
    };
    std::optional<WalledRunResult> got;
    CHECK(rig.runner->submit(std::move(req), [&](WalledRunResult r) { got = std::move(r); }).ok());
    CHECK(before_dir.empty());  // nothing ran at submit: the hooks are the worker's
    CHECK(rig.coord.run_next_manual_work());
    (void)rig.coord.drain_completions();
    CHECK(got.has_value() && got->ok);
    CHECK(rig.backend->saw_staged);
    CHECK(landed == "landed-bytes");
    CHECK(!before_dir.empty() && !fs::exists(before_dir));
    CHECK(rig.runs_left() == 0);
}

// A before hook that fails spawns nothing; an after hook that fails fails the run. Scratch goes either way.
void test_hook_failures() {
    {
        Rig rig;
        WalledRunRequest req = rig.request();
        req.broker_before = [](const std::string&, const std::atomic<bool>&) { return Status{Code::invalid, 0, "stage refused: fixture"}; };
        std::optional<WalledRunResult> got;
        CHECK(rig.runner->submit(std::move(req), [&](WalledRunResult r) { got = std::move(r); }).ok());
        CHECK(rig.coord.run_next_manual_work());
        (void)rig.coord.drain_completions();
        CHECK(rig.backend->calls == 0);
        CHECK(got.has_value() && !got->ok && !got->launched && contains(got->error, "stage refused: fixture"));
        CHECK(rig.runs_left() == 0);
    }
    {
        Rig rig;
        WalledRunRequest req = rig.request();
        req.broker_after = [](const std::string&, const WalledBackendOutcome&, const std::atomic<bool>&) {
            return Status{Code::invalid, 0, "commit refused: fixture"};
        };
        std::optional<WalledRunResult> got;
        CHECK(rig.runner->submit(std::move(req), [&](WalledRunResult r) { got = std::move(r); }).ok());
        CHECK(rig.coord.run_next_manual_work());
        (void)rig.coord.drain_completions();
        CHECK(rig.backend->calls == 1);
        CHECK(got.has_value() && !got->ok && contains(got->error, "commit refused: fixture"));
        CHECK(rig.runs_left() == 0);
    }
    {
        Rig rig;
        WalledRunRequest req = rig.request();
        req.mode = WalledRunMode::SeatWorkspace;
        req.broker_grant = {};
        req.server_env.clear();
        req.broker_before = [](const std::string&, const std::atomic<bool>&) { return Status{}; };
        CHECK(!rig.runner->submit(std::move(req), [](WalledRunResult) {}).ok());
    }
}

#endif  // !_WIN32

}  // namespace

int main() {
#if defined(_WIN32)
    // No broker wall on Windows: BrokerOwned is refused there (make_broker_scratch), which the refusals above assume
    // only partly; the platform's refusal is checked here instead.
    Rig rig;
    CHECK(!rig.runner->submit(rig.request(), [](WalledRunResult) {}).ok());
#else
    test_broker_run_walls_and_scratch();
    test_admin_broker_run_is_walled();
    test_secret_in_argv_is_refused_at_the_start();
    test_refusals();
    test_grant_only_in_broker_mode();
    test_broker_root_rules();
    test_fail_closed_wall_removes_scratch();
    test_dropped_run_leaves_no_scratch();
    test_caller_with_several_tabs();
    test_hooks_fill_and_read_scratch();
    test_hook_failures();
#endif
    if (g_failures != 0) {
        std::fprintf(stderr, "walled_runner_broker_test: %d check(s) failed\n", g_failures);
        return 1;
    }
    std::printf("walled runner broker ok\n");
    return 0;
}
