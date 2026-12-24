// Functional (the engine, its store and its desktop; the harness, the registry's program, ssh and the machine behind it
// are fakes): one job ledger (rows 1.12, 1.19, app/engine/job_ledger.h). A nexus_ssh run whose server dies in the middle
// is on its AI's ledger when the server comes back, a turn of that AI asks the job's machine as the AI's own nexus_ssh
// wait does, a job that ended comes off, one that runs stays, and nobody else's is asked. An upgrade does not wait for a
// sweep. Names, keys and paths are made up.
#include "desktop_test_harness.h"

#include "app/engine/async_jobs.h"
#include "app/engine/walled_runner.h"

#include <iostream>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include <sys/stat.h>

namespace {

using namespace nexus::app;
using namespace nexus::app::test;
namespace cp = nexus::core::platform;

constexpr char kPrompt[] = "Any news of the build?";

class FakeRegistry final : public broker::ProcessRunner {
public:
    broker::CommandOutput run(const broker::CommandSpec& spec, int, std::string_view) override {
        broker::CommandOutput out;
        out.exit_code = 0;
        out.stdout_text = spec.program == "/usr/bin/ssh"
                              ? "ssh-ed25519\n"
                              : R"({"items":[{"fields":{"name":"bench1","address":"192.0.2.9","os":"linux"}}]})";
        return out;
    }
};

// ssh and the machine: a run is still going when its call's time is out; a wait says what `ended` has.
class Machine final : public engine::WalledProcessBackend {
public:
    std::map<std::string, bool> ended;
    std::vector<std::string> ran, looked;  // job ids
    std::vector<std::string> logins;       // of every ssh

    cp::Status execute(const engine::WalledPreparedSpawn& prepared,
                       const std::vector<std::pair<std::string, vault::SecretBytes>>&, std::uint64_t,
                       const std::atomic<bool>&, const engine::WalledBackendCallbacks& cb,
                       engine::WalledBackendOutcome& out) override {
        const std::string& remote = prepared.argv.back();
        const std::size_t at = remote.rfind("nexus-job run ") != std::string::npos ? remote.rfind("nexus-job run ")
                                                                                   : remote.rfind("nexus-job wait ");
        const bool run = at != std::string::npos && remote.compare(at, 14, "nexus-job run ") == 0;
        const std::string job = at == std::string::npos ? std::string() : remote.substr(at + (run ? 14 : 15), 16);
        out.launched = true;
        out.exit_code = 0;
        (run ? ran : looked).push_back(job);
        for (const std::string& a : prepared.argv) {
            if (a.rfind("User=", 0) == 0) logins.push_back(a.substr(5));
        }
        std::string said = run ? "nexus-job-started " + job + "\n" : std::string();
        said += ended[job] ? "nexus-job-exit " + job + " 0 0\n" : "nexus-job-running " + job + " 0\n";
        if (cb.on_raw_chunk) cb.on_raw_chunk(engine::WalledStreamKind::Stdout, said);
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

void private_file(const std::filesystem::path& p, std::string_view text) {
    std::filesystem::create_directories(p.parent_path());
    write_fixture(p, text);
    require(::chmod(p.c_str(), 0600) == 0, "a private fixture");
}

std::string call(engine::UnifiedServerEngine& server, const std::string& ai, const std::string& tool, const std::string& args,
                 const engine::AsyncConnectionTag& conn, std::vector<std::string>& replies) {
    static int id = 0;  // the server refuses one it has seen
    return server.handle_rpc_async(ai,
                                   R"({"jsonrpc":"2.0","id":)" + std::to_string(++id) + R"(,"method":"tools/call","params":{"name":")" + tool +
                                       R"(","arguments":)" + args + "}}",
                                   conn, [&replies](std::string r) { replies.push_back(std::move(r)); });
}

std::string own_list(engine::UnifiedServerEngine& server, const std::string& ai) {
    std::vector<std::string> none;
    return call(server, ai, "nexus_own", R"({"action":"list"})", server.open_async_connection(900), none);
}

void run_suite(const char* repo_root) {
    Scratch state("nexus-job-ledger");
    write_roster_fixtures(state.path,
                          R"({"version":2,"ais":[{"name":"ada","accounts":["fixture"],"admin":false},)"
                          R"({"name":"bo","accounts":["fixture"],"admin":true}]})");
    for (const char* ai : {"ada", "bo"}) {
        private_file(state.path / "home" / ".ssh" / "nexus-ai-login" / (std::string(ai) + "-pq"), "fixture-login-key\n");
    }
    private_file(state.path / "home" / ".ssh" / "nova-fleet.known_hosts", "bench1 ssh-ed25519 AAAAfixture\n");

    PerSessionMockHost host([&](const std::string&, std::string_view line) -> std::vector<std::string> {
        if (line.find(kPrompt) == std::string_view::npos) return {};
        return {R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"m1"}}})",
                make_text_delta("Looking")};
    });
    const auto registry = std::make_shared<FakeRegistry>();
    const auto machine = std::make_shared<Machine>();
    const FakeWall wall;
    bus::ManualClock clock;
    engine::EngineConfig config;
    config.state_dir = state.path.string();
    config.game_dir = repo_root;
    config.repo_root = repo_root;
    config.day1_bridge_nova_clis = false;
    config.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b811";
    config.clock_override = &clock;
    config.driver_process_host_override = &host;
    config.local_roster_window = true;
    config.nova_bin_dir = "/fake/nova/bin";
    config.ssh_home_override = (state.path / "home").string();
    config.async_jobs_manual_executor = true;
    config.fleet_registry_runner_override = registry;
    config.walled_process_backend_override = machine;
    config.seat_wall_builder_override = &wall;

    const std::string run = R"({"action":"run","host":"bench1","command":"ninja -C build","timeoutSeconds":5})";
    {
        engine::UnifiedServerEngine server(config);
        const auto opened = server.open();
        if (!opened.ok()) throw std::runtime_error("open: " + opened.what);
        const auto conn = server.open_async_connection(501);
        std::vector<std::string> replies;
        const auto start = [&](const char* ai, bool to_its_end) {
            require(call(server, ai, "nexus_ssh", run, conn, replies).empty(), "the run is deferred");
            require(server.async_jobs().run_next_manual_work(), "the fleet read runs");
            (void)server.drain_async_completions();
            // On the ledger before ssh starts.
            const std::string listed = own_list(server, ai);
            if (listed.find("on bench1: ninja -C build") == std::string::npos) {
                std::cerr << listed << '\n' << (replies.empty() ? std::string("no reply") : replies.back()) << '\n';
            }
            require(listed.find("on bench1: ninja -C build") != std::string::npos,
                    "the job is on the ledger before ssh starts");
            if (machine->ran.empty()) {  // the only job: its machine is not asked about it while its call is open
                server.job_sweeps()->turn_edge(ai);
                server.job_sweeps()->tick();
                require(server.job_sweeps()->sweeper(ai)->phase() == broker::ssh_job::SweepPhase::waiting,
                        "a job whose call is open is not asked about");
            }
            if (!to_its_end) return;
            require(server.async_jobs().run_next_manual_work(), "ssh runs");
            (void)server.drain_async_completions();
        };
        start("bo", true);
        require(replies.size() == 1 && replies[0].find("Still running on bench1 as job ") != std::string::npos,
                "the run's reply names the job");
        start("bo", true);
        start("ada", true);
        require(machine->ran.size() == 3, "three jobs were started");
        start("bo", false);  // ssh asked for, no reply: the server dies here
    }
    require(machine->ran.size() == 3 && machine->looked.empty(), "nothing asked a machine about a job yet");
    machine->ended[machine->ran[0]] = true;

    engine::UnifiedServerEngine server(config);
    const auto opened = server.open();
    if (!opened.ok()) throw std::runtime_error("reopen: " + opened.what);
    const std::string kept = own_list(server, "bo");
    if (kept.find("own-4") == std::string::npos) std::cerr << kept << "\n";
    require(kept.find(machine->ran[0]) != std::string::npos &&
                kept.find(machine->ran[1]) != std::string::npos && kept.find("own-4") != std::string::npos,
            "the restarted server has bo's three jobs");
    require(kept.find(machine->ran[2]) == std::string::npos, "and not ada's");

    Desktop desktop(server, config);
    const auto bo = desktop.tab("bo");
    desktop.type_and_submit(bo, kPrompt);
    const bool asked = desktop.pump_until([&] {
        (void)server.async_jobs().run_next_manual_work();
        (void)server.drain_async_completions();
        return machine->looked.size() >= 4;
    });
    if (!asked) {
        const auto* sweeper = server.job_sweeps() ? server.job_sweeps()->sweeper("bo") : nullptr;
        std::cerr << "looked " << machine->looked.size() << ", sweeper "
                  << (sweeper ? broker::ssh_job::sweep_phase_name(sweeper->phase()) : "none") << ", unreached "
                  << (sweeper ? sweeper->unreached().size() : 0) << ", in flight: " << server.async_drain_refusal() << '\n';
        const auto* driver = server.drivers().session(std::to_string(bo.session_id));
        std::cerr << "session " << bo.session_id << ", driver "
                  << (driver == nullptr ? "none" : driver->config.ai_name + (driver->driver_alive ? " alive" : " not alive"))
                  << ", open turn " << (driver ? driver->open_turn : 0) << ", spawned " << host.spawned_specs().size() << '\n';
    }
    require(asked, "bo's turn asks about each of bo's jobs");
    (void)server.drain_async_completions();
    // Each AI's jobs are asked about as the server comes back, each by its own login and key: ada's one as ada.
    require(machine->logins.size() == 3 + machine->looked.size(), "every ssh names its login");
    for (std::size_t i = 0; i < machine->looked.size(); ++i) {
        require(machine->logins[3 + i] == (machine->looked[i] == machine->ran[2] ? "ada" : "bo"), "a sweep asks as its AI");
    }
    const std::string after = own_list(server, "bo");
    require(after.find(machine->ran[0]) == std::string::npos, "the job that ended came off");
    require(after.find(machine->ran[1]) != std::string::npos, "the one that runs stays");
    require(own_list(server, "ada").find(machine->ran[2]) != std::string::npos, "ada's stays");

    // A turn's end asks again; an upgrade in the middle of that does not wait for it.
    enqueue_completion(host, "bo", "", "Looking");
    require(desktop.pump_until([&] { return !server.async_drain_refusal().empty(); }), "the turn's end asks again");
    // The ask under way is cut (its ssh is stopping), and the drain that comes next finds nothing in flight.
    std::vector<std::uint8_t> payload;
    const cp::Status cut = server.drain_for_upgrade(payload);
    require(cut.ok() || cut.what.find("(stopping)") != std::string::npos, "an upgrade cuts a sweep's ask");
    const std::size_t looked = machine->looked.size();
    (void)server.async_jobs().run_next_manual_work();
    (void)server.drain_async_completions();
    const cp::Status drained = server.drain_for_upgrade(payload);
    if (!drained.ok()) std::cerr << "drain: " << drained.what << '\n';
    require(drained.what.find("async jobs in flight") == std::string::npos && machine->looked.size() == looked,
            "an upgrade does not wait for a sweep");
    require(own_list(server, "bo").find(machine->ran[1]) != std::string::npos, "and the job stays on the ledger");
}

// Forty runs one after another that outlive their calls, their server alive throughout: once they end, a turn's start and
// end clear them all, and the AI's own declarations were never in the way.
void run_forty(const char* repo_root) {
    Scratch state("nexus-forty-jobs");
    write_roster_fixtures(state.path, R"({"version":2,"ais":[{"name":"bo","accounts":["fixture"],"admin":true}]})");
    private_file(state.path / "home" / ".ssh" / "nexus-ai-login" / "bo-pq", "fixture-login-key\n");
    private_file(state.path / "home" / ".ssh" / "nova-fleet.known_hosts", "bench1 ssh-ed25519 AAAAfixture\n");
    PerSessionMockHost host([&](const std::string&, std::string_view line) -> std::vector<std::string> {
        if (line.find(kPrompt) == std::string_view::npos) return {};
        return {R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"m1"}}})",
                make_text_delta("Looking")};
    });
    const auto machine = std::make_shared<Machine>();
    const FakeWall wall;
    bus::ManualClock clock;
    engine::EngineConfig config;
    config.state_dir = state.path.string();
    config.game_dir = config.repo_root = repo_root;
    config.day1_bridge_nova_clis = false;
    config.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b812";
    config.clock_override = &clock;
    config.driver_process_host_override = &host;
    config.local_roster_window = true;
    config.nova_bin_dir = "/fake/nova/bin";
    config.ssh_home_override = (state.path / "home").string();
    config.async_jobs_manual_executor = true;
    config.fleet_registry_runner_override = std::make_shared<FakeRegistry>();
    config.walled_process_backend_override = machine;
    config.seat_wall_builder_override = &wall;
    engine::UnifiedServerEngine server(config);
    require(server.open().ok(), "open");
    const auto conn = server.open_async_connection(501);
    std::vector<std::string> replies;
    const auto work = [&server] {
        const bool ran = server.async_jobs().run_next_manual_work();
        (void)server.drain_async_completions();
        return ran;
    };
    for (std::size_t i = 0; i < 40; ++i) {
        require(call(server, "bo", "nexus_ssh", R"({"action":"run","host":"bench1","command":"true","timeoutSeconds":0})", conn, replies)
                    .empty(), "a run is deferred");
        while (work()) {
        }
        require(replies.size() == i + 1 && replies.back().find("Still running") != std::string::npos &&
                    replies.back().find("not on your ledger") == std::string::npos, "each of forty jobs is on the ledger");
    }
    require(call(server, "bo", "nexus_own", R"({"action":"declare","what":"a build of my own"})", conn, replies)
                .find("own-41") != std::string::npos, "the AI may still declare its own");
    for (const std::string& job : machine->ran) machine->ended[job] = true;
    machine->looked.clear();
    Desktop desktop(server, config);
    desktop.type_and_submit(desktop.tab("bo"), kPrompt);
    require(desktop.pump_until([&] { (void)work(); return machine->looked.size() >= 32; }, 400), "a turn's start asks for 32");
    enqueue_completion(host, "bo", "", "Looking");
    require(desktop.pump_until([&] { (void)work(); return own_list(server, "bo").find("nexus_ssh job") == std::string::npos; }, 400),
            "its end clears the rest");
    require(own_list(server, "bo").find("a build of my own") != std::string::npos, "and nothing else");
}

}  // namespace

int main(int argc, char** argv) {
    try {
        require(argc == 2, "expected the Nexus source root");
        run_suite(argv[1]);
        run_forty(argv[1]);
        std::cout << "one job ledger over a restart: passed\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
