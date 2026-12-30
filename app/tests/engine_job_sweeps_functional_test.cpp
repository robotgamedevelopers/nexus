// Functional (the engine, its store and its desktop; the harness, the registry's program, ssh and the machine behind it
// are fakes): the sweeps of nexus_ssh jobs (row 1.19, app/engine/job_sweeps.h). Jobs that outlived their calls are on their
// AIs' ledgers when the server comes back; each AI's are asked about by its own login, off the loop; one that ended comes
// off, one that runs stays; and an AI whose job ended is told how in its next summary, though the server that heard it is
// gone. An upgrade does not wait for a sweep. Names, keys and paths are made up.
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
        said += ended[job] ? "nexus-job-exit " + job + " 3 0\n" : "nexus-job-running " + job + " 0\n";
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

    std::string told;  // what bo's harness was given
    PerSessionMockHost host([&](const std::string&, std::string_view line) -> std::vector<std::string> {
        told += line;
        if (line.find(kPrompt) == std::string_view::npos && line.find("Subject: ") == std::string_view::npos) return {};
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
        const auto start = [&](const char* ai) {
            require(call(server, ai, "nexus_ssh", run, conn, replies).empty(), "the run is deferred");
            require(server.async_jobs().run_next_manual_work(), "the fleet read runs");
            (void)server.drain_async_completions();
            require(server.async_jobs().run_next_manual_work(), "ssh runs");
            (void)server.drain_async_completions();
        };
        start("bo");
        require(replies.size() == 1 && replies[0].find("Still running on bench1 as job ") != std::string::npos,
                "the run's reply names the job");
        start("bo");
        start("ada");
        require(machine->ran.size() == 3, "three jobs were started");
    }
    require(machine->ran.size() == 3 && machine->looked.empty(), "nothing asked a machine about a job yet");
    machine->ended[machine->ran[0]] = true;

    {
    engine::UnifiedServerEngine server(config);
    const auto opened = server.open();
    if (!opened.ok()) throw std::runtime_error("reopen: " + opened.what);
    const std::string kept = own_list(server, "bo");
    require(kept.find(machine->ran[0]) != std::string::npos &&
                kept.find(machine->ran[1]) != std::string::npos,
            "the restarted server has bo's two jobs");
    require(kept.find(machine->ran[2]) == std::string::npos, "and not ada's");

    Desktop desktop(server, config);
    const auto bo = desktop.tab("bo");
    desktop.type_and_submit(bo, kPrompt);
    const bool asked = desktop.pump_until([&] {
        (void)server.async_jobs().run_next_manual_work();
        (void)server.drain_async_completions();
        return machine->looked.size() >= 3;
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

    // A turn's end asks again; an upgrade waits for the idle driver to end without cutting the sweep, and once ready to
    // hand over cuts the sweep under way rather than waiting for it.
    enqueue_completion(host, "bo", "", "Looking");
    require(desktop.pump_until([&] { return !server.async_drain_refusal().empty(); }), "the turn's end asks again");
    std::vector<std::uint8_t> payload;
    const cp::Status ending = server.drain_for_upgrade(payload);
    require(!ending.ok() && ending.what.find("draining: the drivers are ending") != std::string::npos,
            "the drain ends the idle driver before touching the sweep");
    host.inject_exit("bo", 0);
    require(desktop.pump_until([&] { return server.drivers().driver_pid(std::to_string(bo.session_id)) <= 0; }),
            "the idle driver ends");
    // Now nothing else says busy: the ask under way is cut (its ssh is stopping), and the next try hands over.
    const cp::Status cut = server.drain_for_upgrade(payload);
    require(cut.ok() || cut.what.find("(stopping)") != std::string::npos, "an upgrade cuts a sweep's ask at handover");
    const std::size_t looked = machine->looked.size();
    (void)server.async_jobs().run_next_manual_work();
    (void)server.drain_async_completions();
    const cp::Status drained = server.drain_for_upgrade(payload);
    if (!drained.ok()) std::cerr << "drain: " << drained.what << '\n';
    require(drained.ok() && !payload.empty() && machine->looked.size() == looked,
            "an upgrade does not wait for a sweep");
    require(own_list(server, "bo").find(machine->ran[1]) != std::string::npos, "and the job stays on the ledger");
    require(told.find("exited with status") == std::string::npos, "nobody was told yet");
    }  // the server that heard of the end is gone before any summary

    engine::UnifiedServerEngine server(config);
    require(server.open().ok(), "open once more");
    Desktop desktop(server, config);
    const auto ada = desktop.tab("ada");
    const auto message = [&](const std::string& subject) {
        told.clear();
        require(server.bus().send(bus::SendRequest{ada.session_id, {}, "bo", subject, "x", {}, {}}).status.ok, "ada sends bo a message");
        return desktop.pump_until([&] {
            (void)server.async_jobs().run_next_manual_work();
            (void)server.drain_async_completions();
            return told.find("Subject: " + subject) != std::string::npos;
        });
    };
    require(message("news"), "bo is given ada's message");
    const bool said = told.find("What you left running:") != std::string::npos &&
                      told.find("on bench1: ninja -C build") != std::string::npos &&
                      told.find("exited with status 3; nexus released own-1. nexus_ssh action wait, host bench1, job " +
                                machine->ran[0] + " gives its output; do not start it again") != std::string::npos;
    if (!said) std::cerr << told << '\n';
    require(said, "and with it how bo's job ended");
}


void refused_drain_keeps_sweep_answers(const char* repo_root) {
    Scratch state("nexus-job-sweep-refused-drain");
    write_roster_fixtures(state.path,
                          R"({"version":2,"ais":[{"name":"ada","accounts":["fixture"],"admin":false},)"
                          R"({"name":"bo","accounts":["fixture"],"admin":true}]})");
    for (const char* ai : {"ada", "bo"}) {
        private_file(state.path / "home" / ".ssh" / "nexus-ai-login" / (std::string(ai) + "-pq"), "fixture-login-key\n");
    }
    private_file(state.path / "home" / ".ssh" / "nova-fleet.known_hosts", "bench1 ssh-ed25519 AAAAfixture\n");

    std::string bo_told;
    PerSessionMockHost host([&](const std::string& seat, std::string_view line) -> std::vector<std::string> {
        if (seat.find("bo") != std::string::npos) bo_told += line;
        if (line.find(kPrompt) == std::string_view::npos && line.find("Subject: ") == std::string_view::npos) return {};
        return {R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"m1"}}})",
                make_text_delta("Working")};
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
    config.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b822";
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
        require(server.open().ok(), "open initial server");
        const auto conn = server.open_async_connection(601);
        std::vector<std::string> replies;
        for (int i = 0; i < 4; ++i) {
            require(call(server, "bo", "nexus_ssh", run, conn, replies).empty(), "bo run deferred");
            require(server.async_jobs().run_next_manual_work(), "fleet read runs");
            (void)server.drain_async_completions();
            require(server.async_jobs().run_next_manual_work(), "ssh runs");
            (void)server.drain_async_completions();
        }
        require(machine->ran.size() == 4, "bo started four jobs");
    }
    const std::string bo_job1 = machine->ran[0];
    const std::string bo_job2 = machine->ran[1];
    const std::string bo_job3 = machine->ran[2];
    const std::string bo_job4 = machine->ran[3];
    machine->ended[bo_job1] = true;

    engine::UnifiedServerEngine server(config);
    require(server.open().ok(), "reopen server");
    Desktop desktop(server, config);

    // 1. Startup sweep ask is in flight while ada also has a non-sweep async tool call in flight:
    //    drain_for_upgrade is refused by ada's async job and must NOT cancel or lose bo's sweep answer.
    require(desktop.pump_until([&] { return !server.async_drain_refusal().empty(); }), "startup sweep ask in flight");
    const auto ada_conn = server.open_async_connection(602);
    std::vector<std::string> ada_replies;
    require(call(server, "ada", "nexus_ssh",
                 R"({"action":"wait","host":"bench1","job":"0000000000000000","timeoutSeconds":1})",
                 ada_conn, ada_replies).empty(),
            "ada non-sweep wait deferred");
    std::vector<std::uint8_t> payload;
    const cp::Status refused_async = server.drain_for_upgrade(payload);
    require(!refused_async.ok() && refused_async.what.find("ada nexus_ssh") != std::string::npos,
            "drain refused by non-sweep async job");

    require(desktop.pump_until([&] {
        (void)server.async_jobs().run_next_manual_work();
        (void)server.drain_async_completions();
        return machine->looked.size() >= 5 && ada_replies.size() == 1;
    }), "bo's sweep ask survived drain refusal from non-sweep async job");
    (void)server.drain_async_completions();
    require(own_list(server, "bo").find(bo_job1) == std::string::npos,
            "bo_job1 came off ledger after refused drain (async busy)");
    require(own_list(server, "bo").find(bo_job2) != std::string::npos,
            "bo_job2 still running on ledger");

    // 2. Now bo opens a turn (zero non-sweep async jobs) while bo's sweep ask for bo_job2 is in flight:
    //    drain_for_upgrade is refused by bo's open turn and must NOT cancel or lose bo's sweep answer.
    machine->ended[bo_job2] = true;
    clock.advance(5000);
    const auto bo = desktop.tab("bo");
    desktop.type_and_submit(bo, kPrompt);
    require(desktop.pump_until([&] {
        const auto* d = server.drivers().session(std::to_string(bo.session_id));
        return d != nullptr && d->open_turn != 0 && !server.async_drain_refusal().empty();
    }), "bo's turn is open and second sweep ask is in flight");

    const cp::Status refused_turn = server.drain_for_upgrade(payload);
    require(!refused_turn.ok() && refused_turn.what.find("draining: work is still running") != std::string::npos,
            "drain refused by bo's open turn");
    require(desktop.pump_until([&] {
        (void)server.async_jobs().run_next_manual_work();
        (void)server.drain_async_completions();
        return machine->looked.size() >= 8;
    }), "bo's sweep ask survived drain refusal from open turn");
    (void)server.drain_async_completions();
    require(own_list(server, "bo").find(bo_job2) == std::string::npos,
            "bo_job2 came off ledger after refused drain (open turn)");
    require(own_list(server, "bo").find(bo_job3) != std::string::npos &&
                own_list(server, "bo").find(bo_job4) != std::string::npos,
            "bo_job3 and bo_job4 still running on ledger");

    // 3. Quiet server whose driver is only idle, and a second try while that driver is ending:
    //    both drains answer busy ("draining: the drivers are ending") and neither may pause sweeps or drop an answer.
    machine->ended[bo_job3] = true;
    machine->ended[bo_job4] = true;
    clock.advance(5000);
    enqueue_completion(host, "bo", "", "Working");
    const std::string bo_sid = std::to_string(bo.session_id);
    require(desktop.pump_until([&] {
        const auto* d = server.drivers().session(bo_sid);
        return d != nullptr && d->open_turn == 0 && d->child_count == 0 &&
               server.drivers().driver_pid(bo_sid) > 0 && !server.async_drain_refusal().empty();
    }), "bo's turn ended leaving an idle live driver and a turn-end sweep ask in flight");

    const std::size_t looked_before_idle = machine->looked.size();
    const cp::Status refused_idle = server.drain_for_upgrade(payload);
    require(!refused_idle.ok() && refused_idle.what.find("draining: the drivers are ending") != std::string::npos,
            "first quiet drain asks idle driver to end and refuses busy");
    // A sweep ask runs fleet read first, then ssh wait: advance both steps so bo_job3's ssh answer sits in completions_.
    require(server.async_jobs().run_next_manual_work(), "bo_job3 sweep fleet read survived quiet drain refusal");
    (void)server.drain_async_completions();
    require(server.async_jobs().run_next_manual_work(), "bo_job3 sweep ssh wait runs while driver ends");
    require(machine->looked.size() == looked_before_idle + 1 && server.has_pending_async_completions(),
            "bo_job3 sweep answer queued in completions while idle driver is still ending");

    // Second try while bo's idle driver is still ending and bo_job3's answer sits undrained in completions_.
    require(server.drivers().upgrade_work(bo_sid) == drivers::DriverSessionManager::kUpgradeWorkEnding,
            "bo idle driver is still ending");
    const cp::Status refused_ending = server.drain_for_upgrade(payload);
    require(!refused_ending.ok() && refused_ending.what.find("draining: the drivers are ending") != std::string::npos,
            "second drain while idle driver ends refuses busy");
    (void)server.drain_async_completions();
    require(own_list(server, "bo").find(bo_job3) == std::string::npos,
            "bo_job3 answer in completions survived second refused drain while driver ended");

    // And the sweep continues undisturbed to bo_job4 while bo's driver is still ending.
    require(desktop.pump_until([&] {
        (void)server.async_jobs().run_next_manual_work();
        (void)server.drain_async_completions();
        return machine->looked.size() >= looked_before_idle + 2;
    }), "bo_job4 sweep ask runs undisturbed while driver ends");
    (void)server.drain_async_completions();
    require(own_list(server, "bo").find(bo_job4) == std::string::npos,
            "bo_job4 came off ledger while idle driver ended");

    const auto lines = server.job_sweeps()->lines("bo");
    bool saw_job1 = false, saw_job2 = false, saw_job3 = false, saw_job4 = false;
    for (const std::string& l : lines) {
        if (l.find("exited with status 3; nexus released ") == std::string::npos) continue;
        if (l.find(bo_job1) != std::string::npos) saw_job1 = true;
        if (l.find(bo_job2) != std::string::npos) saw_job2 = true;
        if (l.find(bo_job3) != std::string::npos) saw_job3 = true;
        if (l.find(bo_job4) != std::string::npos) saw_job4 = true;
    }
    require(saw_job1 && saw_job2 && saw_job3 && saw_job4,
            "all four ended job answers were preserved across refused drains");

    host.inject_exit("bo", 0);
    require(desktop.pump_until([&] { return server.drivers().driver_pid(bo_sid) <= 0; }),
            "ending idle driver reaped");
    const cp::Status handed = server.drain_for_upgrade(payload);
    require(handed.ok() && !payload.empty(), "handover succeeds once idle driver has exited");
}

}  // namespace

int main(int argc, char** argv) {
    try {
        require(argc == 2, "expected the Nexus source root");
        run_suite(argv[1]);
        refused_drain_keeps_sweep_answers(argv[1]);
        std::cout << "the sweeps of nexus_ssh jobs over restarts: passed\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
