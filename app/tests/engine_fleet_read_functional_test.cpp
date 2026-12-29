// Functional (the engine, its own machine probe: a name lookup of a documentation address, no packet sent; the
// registry's program and the ssh run are fakes): nexus_ssh through the engine's own wiring (row 1.12). The fleet read is
// given the registry's address from the server's nova-registry.json and the configured helper directory, and the run
// that follows it is the calling connection's: closing that connection ends it. Names, keys and paths are made up.
#include "app/engine/async_jobs.h"
#include "app/engine/engine.h"
#include "app/engine/walled_runner.h"
#include "core/platform/platform.h"
#include "tests/check.h"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

#include <sys/stat.h>

namespace fs = std::filesystem;
namespace engine = nexus::app::engine;
namespace broker = nexus::app::broker;
namespace cp = nexus::core::platform;

namespace {

void write_file(const fs::path& p, const std::string& text) {
    std::error_code ec;
    fs::create_directories(p.parent_path(), ec);
    std::ofstream(p, std::ios::binary | std::ios::trunc) << text;
    CHECK(::chmod(p.c_str(), 0600) == 0);
}

class FakeRegistry final : public broker::ProcessRunner {
public:
    std::vector<broker::CommandSpec> specs;
    broker::CommandOutput run(const broker::CommandSpec& spec, int, std::string_view) override {
        specs.push_back(spec);
        broker::CommandOutput out;
        out.exit_code = 0;
        if (spec.program == "/usr/bin/ssh") out.stdout_text = "ssh-ed25519\n";
        else out.stdout_text = R"({"items":[{"fields":{"name":"bench1","address":"192.0.2.9","os":"linux"}}]})";
        return out;
    }
};

class CountingBackend final : public engine::WalledProcessBackend {
public:
    int calls = 0;
    cp::Status execute(const engine::WalledPreparedSpawn&,
                       const std::vector<std::pair<std::string, nexus::app::vault::SecretBytes>>&, std::uint64_t,
                       const std::atomic<bool>&, const engine::WalledBackendCallbacks&,
                       engine::WalledBackendOutcome& out) override {
        ++calls;
        out.launched = true;
        out.exit_code = 0;
        return {};
    }
};

class FakeWall final : public engine::SeatWallBuilder {
public:
    cp::Status wrap_seat_argv(const engine::SeatWallRequest&, std::vector<std::string>&, std::vector<std::string>&,
                              std::vector<int>&) const override {
        return {};
    }
    cp::Status wrap_broker_argv(const engine::BrokerWallRequest&, std::vector<std::string>&, std::vector<std::string>&,
                                std::vector<int>&) const override {
        return {};
    }
};

void run_suite() {
    const fs::path base = fs::current_path() / ("flr_" + std::to_string(cp::current_process_id()));
    struct Cleanup {
        fs::path p;
        ~Cleanup() { (void)cp::remove_tree(p.string()); }
    } cleanup{base};
    const fs::path state = base / "state";
    (void)cp::remove_tree(base.string());
    for (const fs::path& dir : {base, state}) {
        CHECK(cp::durable_make_directory(dir.string()).ok());
        CHECK(::chmod(dir.c_str(), 0700) == 0);
    }
    const fs::path conf = state / "nexus-config";
    write_file(conf / "accounts.json",
               R"({"version":3,"owner":"pat","workspace_org":"robotgamedevelopers",)"
               R"("accounts":[{"name":"fixture","provider":"claude","billing":"subscription"}]})");
    write_file(conf / "ais.json",
               R"({"version":2,"ais":[{"name":"bo","accounts":["fixture"],"admin":false},)"
               R"({"name":"ada","accounts":["fixture"],"admin":true}]})");
    write_file(conf / "nova-registry.json", R"({"dsn":"postgres://reader@db.fixture.test/fleet"})");
    write_file(state / "broker" / "runs" / "bo-left00" / "payload", "a dead server's copy");
    CHECK(::chmod((state / "broker").c_str(), 0700) == 0);

    const auto registry = std::make_shared<FakeRegistry>();
    const auto backend = std::make_shared<CountingBackend>();
    const FakeWall wall;
    engine::EngineConfig cfg;
    cfg.state_dir = state.string();
    cfg.repo_root = NEXUS_REPO_ROOT;
    cfg.nova_bin_dir = "/fake/nova/bin";
    cfg.ssh_home_override = (base / "home").string();  // it has no .ssh yet
    cfg.async_jobs_manual_executor = true;
    cfg.fleet_registry_runner_override = registry;
    cfg.walled_process_backend_override = backend;
    cfg.seat_wall_builder_override = &wall;
    engine::UnifiedServerEngine eng(cfg);
    const cp::Status opened = eng.open();
    if (!opened.ok()) std::fprintf(stderr, "engine open failed: %s\n", opened.what.c_str());
    CHECK(opened.ok());
    if (!opened.ok()) return;
    CHECK(!fs::exists(state / "broker" / "runs" / "bo-left00"));  // swept at the start

    std::vector<std::string> replies;
    const auto run = [&](const engine::AsyncConnectionTag& conn, int id) {
        const std::string now = eng.handle_rpc_async(
            "bo",
            R"({"jsonrpc":"2.0","id":)" + std::to_string(id) +
                R"(,"method":"tools/call","params":{"name":"nexus_ssh","arguments":{"action":"run","host":"bench1",)"
                R"("command":"sleep 9","timeoutSeconds":86400}}})",
            conn, [&replies](std::string r) { replies.push_back(std::move(r)); });
        CHECK(now.empty());
        CHECK(eng.async_jobs().run_next_manual_work());  // the fleet read
        CHECK(eng.drain_async_completions() == 1);
        if (!replies.empty()) std::fprintf(stderr, "reply: %s\n", replies.back().c_str());
    };

    // The run waits on its connection's close, not on the server's default connection, which never closes.
    const engine::AsyncConnectionTag conn = eng.open_async_connection(501);
    run(conn, 1);
    CHECK(replies.empty());
    CHECK(!eng.async_drain_refusal().empty());
    eng.on_async_connection_closed(501);
    // The run was cancelled: the worker drops it unrun, and then nothing is in flight.
    CHECK(!eng.async_jobs().run_next_manual_work() && backend->calls == 0);
    CHECK(eng.async_drain_refusal().empty());
    (void)eng.drain_async_completions();
    CHECK(replies.empty());

    CHECK(!registry->specs.empty());
    if (!registry->specs.empty()) {
        const broker::CommandSpec& spec = registry->specs[0];
        CHECK(spec.program == "/fake/nova/bin/nova-config");
        bool dsn = false;
        for (const std::string& kv : spec.env) dsn = dsn || kv == "NOVA_PG_DSN=postgres://reader@db.fixture.test/fleet";
        CHECK(dsn);
    }

    // The next call, on an open connection, is answered there.
    // Without a login key of its own nothing is spawned; with one, the run is.
    const engine::AsyncConnectionTag open = eng.open_async_connection(502);
    run(open, 2);
    CHECK(eng.async_jobs().run_next_manual_work());
    CHECK(eng.drain_async_completions() == 1);
    CHECK(replies.size() == 1 && replies[0].find("nexus-ai-login/bo-pq) could not be read") != std::string::npos);
    CHECK(backend->calls == 0);
    write_file(base / "home" / ".ssh" / "nexus-ai-login" / "bo-pq", "fixture-login-key-of-bo\n");
    write_file(base / "home" / ".ssh" / "nova-fleet.known_hosts", "bench1 ssh-ed25519 AAAAfixture\n");
    run(open, 4);
    CHECK(eng.async_jobs().run_next_manual_work());
    CHECK(eng.drain_async_completions() == 1);
    CHECK(replies.size() == 2 && backend->calls == 1);
    CHECK(fs::exists(state / "broker" / "ssh" / "known_hosts"));
    // A deploy login is the server profile's own list, read at each call: bo's route runs, one switched off is gone, and
    // a list with a mistake gives none.
    const fs::path profile = state / "profile" / "config.json";
    const auto login = [&](int id) {
        replies.clear();
        std::string text = eng.handle_rpc_async(
            "bo",
            R"({"jsonrpc":"2.0","id":)" + std::to_string(id) +
                R"(,"method":"tools/call","params":{"name":"nexus_ssh","arguments":{"action":"login","host":"site",)"
                R"("login":"site-deploy","command":"sites"}}})",
            open, [&replies](std::string r) { replies.push_back(std::move(r)); });
        if (!text.empty()) return text;
        CHECK(eng.async_jobs().run_next_manual_work());
        CHECK(eng.drain_async_completions() == 1 && replies.size() == 1);
        return replies.empty() ? std::string() : replies.back();
    };
    const auto listed = [&](const char* more) {
        write_file(profile, std::string(R"({"ssh_logins":{"site":{"host":"192.0.2.77","host_key":"site.fixture.test",)") +
                                R"("user":"site-deploy","port":2222,"ais":["bo"])" + more + "}}}");
    };
    CHECK(login(10).find("Yours: none.") != std::string::npos);
    listed(R"(,"enabled":true)");
    write_file(base / "home" / ".ssh" / "nexus-git-mas" / "bo", "fixture-deploy-key-of-bo\n");
    write_file(base / "home" / ".ssh" / "known_hosts", "site.fixture.test ssh-ed25519 AAAAfixture\n");
    const std::string ran_login = login(11);
    if (ran_login.find("Exit 0") == std::string::npos) std::fprintf(stderr, "login: %s\n", ran_login.c_str());
    CHECK(ran_login.find("Exit 0") != std::string::npos && backend->calls == 2);
    listed(R"(,"enabled":false)");
    CHECK(login(12).find("Yours: none.") != std::string::npos);
    listed(R"(,"enabled":true,"key":"/x")");
    CHECK(login(13).find("Yours: none.") != std::string::npos);
    listed(R"(,"enabled":true)");
    CHECK(::chmod(profile.c_str(), 0666) == 0);
    CHECK(login(14).find("Yours: none.") != std::string::npos && backend->calls == 2);

    // A file others may write is refused, and nothing is run.
    const std::size_t ran = registry->specs.size();
    CHECK(::chmod((conf / "nova-registry.json").c_str(), 0666) == 0);
    const std::string refused = eng.handle_rpc_async(
        "bo",
        R"({"jsonrpc":"2.0","id":3,"method":"tools/call","params":{"name":"nexus_ssh","arguments":{"action":"run","host":"bench1","command":"true"}}})",
        eng.open_async_connection(503), [](std::string) {});
    CHECK(refused.find("CONFIG REFUSED") != std::string::npos && registry->specs.size() == ran);
    eng.close();
}

}  // namespace

int main() {
    run_suite();
    return check::finish("app_engine_fleet_read_functional_test");
}
