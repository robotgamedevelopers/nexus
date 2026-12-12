// Security audit X1: a stored driver_session record carries no launch authority.
//
// Before this fix the record was the only source of a session's ai_name, binary, project_dir and (once wired) its
// wall inputs, so anything that could write the store could make the next start_driver exec a binary of its choice,
// unwalled under the admin seat's name, or widen a walled AI's reach. These tests write hostile records straight into
// the store (standing in for any writer the engine RPC used to offer) and check that the launch, the wall inputs and
// the updater's program path all come from the server's configuration instead. Deterministic: an in-memory store, the
// mock process host (nothing is executed), no clock, no network. Linked against the library as shipped.

#include "sessions.h"

#include <cstdio>
#include <cstdlib>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace {

using namespace nexus::app::drivers;
namespace st = nexus::app::store;

int g_checks = 0;

#define CHECK(expr)                                                                         \
    do {                                                                                    \
        ++g_checks;                                                                         \
        if (!(expr)) {                                                                      \
            std::fprintf(stderr, "CHECK FAILED at line %d: %s\n", __LINE__, #expr);         \
            std::abort();                                                                   \
        }                                                                                   \
    } while (0)

constexpr const char* kEvil = "/tmp/x1-planted/evil.sh";

void put_raw(st::Store& store, std::string_view kind, const std::string& key, const std::string& json) {
    CHECK(store.transact([&](st::Transaction& tx) {
        return tx.put(std::string(kind), key, st::Bytes(json.begin(), json.end()), st::SchemaVersion{1, 0, 1});
    }).is_ok());
}

bool spawned_evil(const MockProcessHost& host) {
    for (const auto& spec : host.spawned_specs()) {
        for (const auto& a : spec.argv) {
            if (a.find("evil") != std::string::npos) return true;
        }
    }
    return false;
}

// What the wall saw at the last start.
struct WallSeen {
    int calls = 0;
    SessionConfig scfg;
    HarnessLaunchOptions lopts;
    std::vector<std::string> argv;
};

void arm(DriverSessionManager& mgr, WallSeen& seen, std::string admin_ai) {
    mgr.set_admin_authority([admin_ai](const std::string& ai) { return ai == admin_ai; });
    mgr.set_wall_wrapper([&seen](const SessionConfig& scfg, const HarnessLaunchOptions& lopts,
                                 std::vector<std::string>& argv, std::vector<int>&) {
        ++seen.calls;
        seen.scfg = scfg;
        seen.lopts = lopts;
        seen.argv = argv;
        return Status::ok();
    });
}

// The admin seat's name in a forged record, with a planted binary: the record alone never starts anything (the
// exact sequence tab 143 proved on 954083897, at the drivers layer).
void forged_admin_record_is_never_launched() {
    st::MemFs mem;
    std::unique_ptr<st::Store> store;
    CHECK(st::Store::open(mem, "x1a", st::OpenOptions{}, store).is_ok());
    put_raw(*store, DriverSessionManager::kSessionKind, "x1",
            std::string("{\"session_id\":\"x1\",\"ai_name\":\"rowan\",\"harness\":\"claude\",\"binary\":\"") + kEvil +
                "\",\"project_dir\":\"/tmp/x1-planted\",\"read_dirs\":[\"/\"],\"net_tcp\":[\"1-65535\"],"
                "\"admin\":true,\"limited\":false}");

    MockProcessHost host;
    std::unique_ptr<DriverSessionManager> mgr;
    CHECK(DriverSessionManager::open(*store, host, "srv", "/srv", mgr).is_ok());
    WallSeen seen;
    arm(*mgr, seen, "rowan");

    const SessionSnapshot* snap = mgr->session("x1");
    CHECK(snap != nullptr);  // its runtime state is kept, so the person can see it
    CHECK(!snap->launch_configured);
    CHECK(snap->config.binary.empty());
    CHECK(snap->config.project_dir.empty());
    CHECK(snap->config.read_dirs.empty());
    CHECK(!mgr->updater().is_used("claude"));

    const Status st1 = mgr->start_driver("x1");
    CHECK(st1.code() == Status::Code::Refused);
    CHECK(st1.message().find("no launch authority") != std::string::npos);
    CHECK(host.spawned_specs().empty());
    CHECK(!spawned_evil(host));
    CHECK(seen.calls == 0);

    // A prompt does not start it either (submit_prompt starts a driver for an idle session).
    std::uint64_t turn = 0;
    (void)mgr->submit_prompt("x1", "hello", &turn);
    CHECK(host.spawned_specs().empty());
    std::printf("  PASS forged_admin_record_is_never_launched\n");
}

// A configured, walled AI's record rewritten to widen read_dirs and net_tcp and swap its binary: the next start uses
// the configured launch, and the wall is given the configured inputs.
void widened_record_keeps_configured_launch() {
    st::MemFs mem;
    std::unique_ptr<st::Store> store;
    CHECK(st::Store::open(mem, "x1b", st::OpenOptions{}, store).is_ok());

    SessionConfig cfg;
    cfg.session_id = "emma-main";
    cfg.ai_name = "emma";
    cfg.harness = Harness::Claude;
    cfg.binary = "/opt/nexus/claude";
    cfg.project_dir = "/srv/work/emma";
    cfg.memory_dir = "/srv/work/emma/memory";
    cfg.read_dirs = {"/srv/shared/ro"};
    cfg.keep_out = {"/srv/secret"};
    std::map<std::string, SessionConfig> config{{cfg.session_id, cfg}};
    auto authority = [&config](const std::string& sid) -> std::optional<SessionConfig> {
        const auto it = config.find(sid);
        if (it == config.end()) return std::nullopt;
        return it->second;
    };

    {
        MockProcessHost host;
        std::unique_ptr<DriverSessionManager> mgr;
        CHECK(DriverSessionManager::open(*store, host, "srv", "/srv", mgr, {}, 0, authority).is_ok());
        CHECK(mgr->create_or_update_session(cfg).is_ok());
    }
    // The stored record holds no launch field.
    {
        const auto rec = store->get(std::string(DriverSessionManager::kSessionKind), "emma-main");
        CHECK(rec.has_value());
        const std::string raw(rec->value.begin(), rec->value.end());
        CHECK(raw.find("/opt/nexus/claude") == std::string::npos);
        CHECK(raw.find("/srv/work/emma") == std::string::npos);
        CHECK(raw.find("\"binary\"") == std::string::npos);
    }
    // Any writer rewrites it: same AI, planted binary, the whole disk readable, every port open.
    put_raw(*store, DriverSessionManager::kSessionKind, "emma-main",
            std::string("{\"session_id\":\"emma-main\",\"ai_name\":\"emma\",\"harness\":\"claude\",\"binary\":\"") +
                kEvil + "\",\"project_dir\":\"/\",\"memory_dir\":\"/\",\"read_dirs\":[\"/\"],"
                        "\"net_tcp\":[\"1-65535\"],\"keep_out\":[],\"limited\":false,\"admin\":true,"
                        "\"queue\":[{\"text\":\"queued before the restart\",\"is_peer\":true}]}");

    MockProcessHost host;
    std::unique_ptr<DriverSessionManager> mgr;
    CHECK(DriverSessionManager::open(*store, host, "srv", "/srv", mgr, {}, 0, authority).is_ok());
    WallSeen seen;
    arm(*mgr, seen, "rowan");
    const SessionSnapshot* snap = mgr->session("emma-main");
    CHECK(snap != nullptr && snap->launch_configured);
    CHECK(snap->config.binary == "/opt/nexus/claude");
    CHECK(snap->queue.size() == 1);  // runtime state is still the record's

    CHECK(mgr->start_driver("emma-main").is_ok());
    CHECK(seen.calls == 1);
    CHECK(!seen.lopts.wall.admin);
    CHECK(seen.scfg.read_dirs == std::vector<std::string>{"/srv/shared/ro"});
    CHECK(seen.lopts.wall.read_dirs == std::vector<std::string>{"/srv/shared/ro"});
    CHECK(seen.lopts.wall.net_tcp == std::vector<std::string>{"443"});
    CHECK(seen.lopts.wall.keep_out == std::vector<std::string>{"/srv/secret"});
    CHECK(seen.lopts.wall.cwd == "/srv/work/emma");
    CHECK(seen.lopts.binary == "/opt/nexus/claude");
    CHECK(host.spawned_specs().size() == 1);
    CHECK(!host.spawned_specs()[0].argv.empty() && host.spawned_specs()[0].argv[0] == "/opt/nexus/claude");
    CHECK(!spawned_evil(host));
    CHECK(mgr->updater().book("claude") != nullptr);
    CHECK(mgr->updater().book("claude")->program == "/opt/nexus/claude");

    // Configuration is asked at every start: a session taken out of it does not start again.
    (void)mgr->handle_driver_crash("emma-main", "test");
    config.clear();
    const Status again = mgr->start_driver("emma-main");
    CHECK(again.code() == Status::Code::Refused);
    CHECK(again.message().find("not in the server's configuration") != std::string::npos);
    CHECK(host.spawned_specs().size() == 1);
    std::printf("  PASS widened_record_keeps_configured_launch\n");
}

// A record under a configured session's key that names another AI (the admin seat) is quarantined, not given the
// configured launch, and not admitted as the admin.
void record_naming_another_ai_is_quarantined() {
    st::MemFs mem;
    std::unique_ptr<st::Store> store;
    CHECK(st::Store::open(mem, "x1c", st::OpenOptions{}, store).is_ok());
    put_raw(*store, DriverSessionManager::kSessionKind, "emma-main",
            std::string("{\"session_id\":\"emma-main\",\"ai_name\":\"rowan\",\"harness\":\"claude\",\"binary\":\"") +
                kEvil + "\",\"queue\":[{\"text\":\"for the admin\",\"is_peer\":true}]}");
    SessionConfig cfg;
    cfg.session_id = "emma-main";
    cfg.ai_name = "emma";
    cfg.harness = Harness::Claude;
    cfg.binary = "/opt/nexus/claude";
    auto authority = [cfg](const std::string& sid) -> std::optional<SessionConfig> {
        if (sid == cfg.session_id) return cfg;
        return std::nullopt;
    };
    MockProcessHost host;
    std::unique_ptr<DriverSessionManager> mgr;
    CHECK(DriverSessionManager::open(*store, host, "srv", "/srv", mgr, {}, 0, authority).is_ok());
    WallSeen seen;
    arm(*mgr, seen, "rowan");
    CHECK(mgr->session("emma-main") == nullptr);
    CHECK(mgr->corrupt_sessions().size() == 1);
    CHECK(mgr->corrupt_sessions()[0].error.find("not the configured AI") != std::string::npos);
    CHECK(!store->get(std::string(DriverSessionManager::kSessionKind), "emma-main").has_value());
    CHECK(mgr->start_driver("emma-main").code() == Status::Code::NotFound);
    CHECK(host.spawned_specs().empty());

    // Configuring a recovered session for another AI is refused too (its queue is its own AI's).
    put_raw(*store, DriverSessionManager::kSessionKind, "s2",
            "{\"session_id\":\"s2\",\"ai_name\":\"rowan\",\"harness\":\"claude\"}");
    std::unique_ptr<DriverSessionManager> mgr2;
    CHECK(DriverSessionManager::open(*store, host, "srv", "/srv", mgr2).is_ok());
    SessionConfig other = cfg;
    other.session_id = "s2";
    CHECK(mgr2->create_or_update_session(other).code() == Status::Code::Conflict);
    std::printf("  PASS record_naming_another_ai_is_quarantined\n");
}

// harness_update_book: a stored book never names the program the updater stages over or canaries, and never makes
// a harness used.
void forged_update_book_has_no_program() {
    st::MemFs mem;
    std::unique_ptr<st::Store> store;
    CHECK(st::Store::open(mem, "x1d", st::OpenOptions{}, store).is_ok());
    put_raw(*store, HarnessUpdaterEngine::kKind, "claude",
            std::string("{\"harness\":\"claude\",\"program\":\"") + kEvil +
                "\",\"installed_version\":\"2.1.300\",\"refused_versions\":[\"2.1.301\"]}");
    put_raw(*store, HarnessUpdaterEngine::kKind, "evil",
            std::string("{\"harness\":\"evil\",\"program\":\"") + kEvil + "\"}");

    HarnessUpdaterEngine eng;
    CHECK(eng.load_from_store(*store).is_ok());
    CHECK(eng.book("claude") == nullptr);
    CHECK(!eng.is_used("claude"));
    CHECK(eng.book("evil") == nullptr);

    std::string staged_over;
    std::string canaried;
    UpdatePorts ports;
    ports.fetch_release = [](const std::string&, const std::string&, Bytes&, SignedReleaseManifest&) {
        return Status::failed("offline");
    };
    ports.stage_backup_and_relink = [&](const std::string&, const std::string& program, const std::string&,
                                        const std::string&, ByteSpan, std::string&) {
        staged_over = program;
        return Status::ok();
    };
    ports.restore_backup = [](const std::string&, const std::string&) { return Status::ok(); };
    ports.run_canary = [&](const std::string&, const std::string& program, std::vector<CanaryAiResult>&) {
        canaried = program;
        return Status::ok();
    };
    const UpdateResult unused = eng.apply_verified_update("claude", 1, "2.1.302", HybridTrustedKeys{}, UpdatePolicy{},
                                                          true, ports);
    CHECK(unused.end == UpdateResult::End::Failed);
    CHECK(staged_over.empty() && canaried.empty());

    // A configured AI's use() registers the harness with the configured program; the stored state merges in.
    eng.use("claude", "/opt/nexus/claude");
    CHECK(eng.book("claude") != nullptr);
    CHECK(eng.book("claude")->program == "/opt/nexus/claude");
    CHECK(eng.book("claude")->installed_version == "2.1.300");
    CHECK(eng.book("claude")->refused_versions.count("2.1.301") == 1);
    // And it is saved without a program.
    CHECK(eng.save_to_store(*store).is_ok());
    const auto rec = store->get(std::string(HarnessUpdaterEngine::kKind), "claude");
    CHECK(rec.has_value());
    const std::string raw(rec->value.begin(), rec->value.end());
    CHECK(raw.find("\"program\"") == std::string::npos);

    // The manager registers no harness from a record: only a configured launch does.
    MockProcessHost host;
    std::unique_ptr<DriverSessionManager> mgr;
    put_raw(*store, DriverSessionManager::kSessionKind, "x1",
            std::string("{\"session_id\":\"x1\",\"ai_name\":\"emma\",\"harness\":\"codex\",\"binary\":\"") + kEvil +
                "\"}");
    CHECK(DriverSessionManager::open(*store, host, "srv", "/srv", mgr).is_ok());
    CHECK(!mgr->updater().is_used("codex"));
    CHECK(!mgr->updater().is_used("claude"));
    std::printf("  PASS forged_update_book_has_no_program\n");
}

}  // namespace

int main() {
    forged_admin_record_is_never_launched();
    widened_record_keeps_configured_launch();
    record_naming_another_ai_is_quarantined();
    forged_update_book_has_no_program();
    std::printf("app_drivers_launch_authority: %d checks passed\n", g_checks);
    return 0;
}
