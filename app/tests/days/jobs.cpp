// v1.0.80 docs/coming-back.md:175-226,296-320 and drivers/rpc/test_codex_turn_failure.py:171-203.
// The return notice is part of the AI's prompt. It never appears in the person's transcript.
// The fake machine survives a server restart and only answers waits. No command is executed.
#include "day_config.h"
#include "day_protocol.h"
#include "day_window.h"
#include "app/engine/walled_runner.h"

#include <iostream>

namespace {
using namespace nexus::app;
using namespace nexus::app::test;
namespace fs = std::filesystem;
namespace cp = nexus::core::platform;
using S = std::string;
const S job = "0123456789abcdef", other = "fedcba9876543210";

struct Registry final : broker::ProcessRunner {
    broker::CommandOutput run(const broker::CommandSpec &spec, int, std::string_view) override {
        broker::CommandOutput out;
        out.exit_code = 0;
        out.stdout_text = spec.program == "/usr/bin/ssh" ? "ssh-ed25519\n" :
            R"({"items":[{"fields":{"name":"bench1","address":"192.0.2.9","os":"linux"}}]})";
        return out;
    }
};

struct Machine final : engine::WalledProcessBackend {
    bool finished = false, forgotten = false;
    unsigned reads = 0, unexpected = 0;
    cp::Status execute(const engine::WalledPreparedSpawn &spec,
                       const std::vector<std::pair<S, vault::SecretBytes>> &, std::uint64_t,
                       const std::atomic<bool> &, const engine::WalledBackendCallbacks &cb,
                       engine::WalledBackendOutcome &out) override {
        const S line = spec.argv.empty() ? S{} : spec.argv.back();
        out.launched = true;
        if (cb.on_spawned) cb.on_spawned();
        out.exit_code = 0;
        S answer;
        if (line.find("nexus-job wait " + job + " ") != S::npos) {
            ++reads;
            answer = forgotten ? "nexus-job-unknown " + job + "\n" : finished ? "nexus-job-exit " + job + " 7 6\nPROOF\n" : "nexus-job-running " + job + " 0\n";
        } else if (line.find("nexus-job wait " + other + " ") != S::npos) {
            answer = "nexus-job-running " + other + " 0\n";
        } else {
            ++unexpected;
            out.exit_code = 1;
        }
        if (cb.on_raw_chunk) cb.on_raw_chunk(engine::WalledStreamKind::Stdout, answer);
        return {};
    }
};

struct Wall final : engine::SeatWallBuilder {
    cp::Status wrap_seat_argv(const engine::SeatWallRequest &, std::vector<S> &, std::vector<S> &,
                              std::vector<int> &) const override { return {}; }
    cp::Status wrap_broker_argv(const engine::BrokerWallRequest &, std::vector<S> &, std::vector<S> &,
                                std::vector<int> &) const override { return {}; }
};

struct Drivers final : drivers::ProcessHost {
    std::map<S, DayMock> mocks;
    std::map<S, S> wire;
    PerSessionMockHost host{[this](const S &name, std::string_view line) {
        wire[name] += S(line) + "\n";
        return mocks.at(name).write(line);
    }};
    drivers::Status spawn(const drivers::HarnessLaunchSpec &spec, const std::vector<int> &fds,
                          std::unique_ptr<drivers::ProcessHandle> &out) override {
        auto fake = spec;
        fake.cwd = day_seat(spec);
        mocks[fake.cwd] = DayMock{};
        mocks.at(fake.cwd).seat = fake.cwd;
        return host.spawn(fake, fds, out);
    }
};

void fixture(const fs::path &p, const S &text) {
    fs::create_directories(p.parent_path());
    write_fixture(p, text);
    fs::permissions(p, fs::perms::owner_read | fs::perms::owner_write);
}

void exercise(const S &repo, const S &scene) {
    Scratch scratch("day-job");
    day_config(scratch.path, true);
    fixture(scratch.path / "nexus-config/nova-registry.json", R"({"dsn":"postgres://reader@db.fixture.test/fleet"})");
    const auto home = scratch.path / "login-home";
    fixture(home / ".ssh/nova-fleet.known_hosts", "bench1 ssh-ed25519 AAAAfixture\n");
    for (const auto *name : {"ai-codex-pq", "ai-claude-pq"})
        fixture(home / ".ssh/nexus-ai-login" / name, "fake-test-placeholder\n");

    bus::ManualClock clock;
    clock.set(1700000000000ULL);
    Drivers drivers;
    Wall wall;
    auto machine = std::make_shared<Machine>();
    engine::EngineConfig cfg;
    cfg.game_dir = cfg.repo_root = repo;
    cfg.state_dir = scratch.path.string();
    cfg.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7cc";
    cfg.clock_override = &clock;
    cfg.driver_process_host_override = &drivers;
    cfg.ssh_home_override = home.string();
    cfg.nova_bin_dir = "/fake/nova/bin";
    cfg.async_jobs_manual_executor = true;
    cfg.fleet_registry_runner_override = std::make_shared<Registry>();
    cfg.walled_process_backend_override = machine;
    cfg.seat_wall_builder_override = &wall;
    day_options(cfg);
    engine::UnifiedServerEngine server(cfg);
    require(server.open().ok(), "server opens");
    auto win = std::make_unique<Desktop>(server, cfg);
    const auto sid = day_id(*win, "codex");
    auto pump = [&] {
        for (int pass = 0; pass < 32; ++pass) {
            (void)server.async_jobs().run_next_manual_work();
            win->pump(1);
        }
    };
    auto prompt = [&](const S &seat, const S &text) {
        day_submit(*win, seat, text);
        pump();
        const auto *s = server.drivers().session(std::to_string(day_id(*win, seat)));
        require(s && !s->open_turn && drivers.wire[seat].find(text) != S::npos &&
                day_view(*win, day_id(*win, seat)).find("REPLY_") != S::npos, "desktop turn answered");
    };
    prompt("codex", "JOB_FIRST");
    if (scene == "tabs") prompt("claude", "OTHER_FIRST");
    // Start at the durable declaration of a run which outlasted its call.
    // Unlike a driver's own background process this belongs to the remote machine.
    jobs::OwnedEntry own, sibling;
    require(server.owned_ledger().note_ssh_job_started("ai-codex", "bench1", job, "compile", own).ok(), "declare job");
    if (scene == "tabs")
        require(server.owned_ledger().note_ssh_job_started("ai-claude", "bench1", other, "lint", sibling).ok(), "declare sibling");

    auto held = [&](const S &owner, const S &id) {
        for (const auto &record : server.owned_ledger().list(owner))
            if (record.id == id) return true;
        return false;
    };
    // The pip the window draws and what a friend reads of the AI are one (v1.0.80 Drivers::waitingInSession,
    // src/server/drivers.cpp:2202): blue while its declaration is held.
    auto at_work = [&](bool want, const S &when) {
        pump();
        const auto look = win->shell().cursor_for_session(day_id(*win, "codex")).state().look;
        require(look == (want ? sync::CursorLook::Pulse : sync::CursorLook::Grey), ("the pip " + when + ": " + sync::cursor_look_name(look)).c_str());
        const S who = server.who("ai-claude", "ai-codex");
        require((who.find("ai-codex\tworking") != S::npos) == want && (who.find("ai-codex\tidle") != S::npos || who.find("ai-codex\tstopped") != S::npos) != want, ("who " + when + ": " + who).c_str());
    };
    at_work(true, "while the job runs");
    std::uint64_t next_connection = 509;
    auto wait = [&] {
        const auto before = machine->reads;
        auto answer = std::make_shared<S>();
        auto reply = server.handle_rpc_async("ai-codex",
            R"({"jsonrpc":"2.0","id":9,"method":"tools/call","params":{"name":"nexus_ssh","arguments":{"action":"wait","host":"bench1","job":")" +
            job + R"(","timeoutSeconds":0}}})", server.open_async_connection(next_connection++),
            [answer](S text) { *answer = std::move(text); });
        pump();
        if (!reply.empty()) *answer = reply;
        require(machine->reads > before && !answer->empty(), "fixture wait reached the fake machine");
        return *answer;
    };
    if (scene == "wait") {
        require(wait().find("Still running") != S::npos && held("ai-codex", own.id), "a running job stays held");
        machine->finished = true;
        const auto result = wait();
        require(result.find("Exit 7") != S::npos && result.find("PROOF") != S::npos, "wait gives output and status");
        require(!held("ai-codex", own.id), "wait releases the declaration");
        at_work(false, "once its wait saw the end");
    } else if (scene == "stop") {
        // v1.0.80 src/sync/hub.cpp:6030-6057 drops declarations and never cancels the remote job.
        day_submit(*win, "codex", "/stop");
        pump();
        require(server.bus().stopped("ai-codex"), "person stopped Codex");
        machine->finished = true;
        clock.advance(bus::kReturnGapMs + 1);
        pump();
        require(!held("ai-codex", own.id), "stop dropped the job declaration");
        at_work(false, "stopped");
        require(drivers.mocks.at("codex").turns == 1 && server.bus().stopped("ai-codex"), "no restart on job completion");
        prompt("codex", "NEW_WORK");
        require(drivers.wire["codex"].find(job) == S::npos, "stopped job stayed dropped");
    } else if (scene == "ends" || scene == "lost") {
        // The AI does nothing more: nexus looks at the job itself, here as it starts (later looks go by the real clock, and are
        // app/tests/job_sweeps_test.cpp's).
        prompt("codex", "GOES_ON");
        at_work(true, "after a turn");
        const auto turns = drivers.mocks.at("codex").turns;
        const auto again = [&] {
            win.reset();
            server.stop();
            require(server.open().ok(), "reopen server");
            win = std::make_unique<Desktop>(server, cfg);
        };
        again();
        at_work(true, "after a restart");
        (scene == "ends" ? machine->finished : machine->forgotten) = true;
        at_work(true, "until the job is looked at");
        again();
        pump();
        require(!held("ai-codex", own.id), "the declaration is released");
        at_work(false, "once the job is over");
        require(drivers.mocks.at("codex").turns == turns, "and no turn was started for it");
    } else {
        if (scene == "restart" || scene == "reopen") win.reset();
        if (scene == "restart") server.stop();
        machine->finished = true;
        clock.advance(bus::kReturnGapMs + 1);
        if (scene == "restart") require(server.open().ok(), "reopen server with a job outstanding");
        if (!win) win = std::make_unique<Desktop>(server, cfg);
        require(day_id(*win, "codex") == sid, "same conversation on return");
        drivers.wire.clear();
        prompt("codex", "NEXT_TASK");
        if (scene == "tabs") {
            require(held("ai-claude", sibling.id), "the other job is still running");
            prompt("claude", "OTHER_NEXT");
            require(drivers.wire["claude"].find(job) == S::npos && drivers.wire["codex"].find(other) == S::npos,
                    "one owner's job stays out of the other's prompt");
        }
        const S wire = drivers.wire["codex"];
        require(day_view(*win, sid).find(job) == S::npos, "job state stays out of the window transcript");
        const auto exit_at = wire.find("exited with status 7");
        require(machine->reads && exit_at < wire.find("NEXT_TASK") &&
                wire.find("exited with status 7", exit_at + 1) == S::npos &&
                wire.find("nexus released " + own.id) != S::npos &&
                wire.find("nexus_ssh action wait, host bench1, job " + job) != S::npos &&
                wire.find("do not start it again") != S::npos, "return prompt reports the exit and how to retrieve output");
        require(!held("ai-codex", own.id), "return releases the job");
        at_work(false, "after the return");
        drivers.wire.clear();
        prompt("codex", "AFTER_RETURN");
        require(drivers.wire["codex"].find(job) == S::npos, "no repeated exit notice");
        require(wait().find("PROOF") != S::npos, "released job's output is still available");
    }
    require(machine->unexpected == 0, "only waits reached the fake machine");
}
} // namespace

int main(int argc, char **argv) {
    try {
        require(argc == 3, "repository and scene required");
        exercise(argv[1], argv[2]);
        return 0;
    } catch (const std::exception &ex) {
        std::cerr << "Job day failed: " << ex.what() << '\n';
        return 1;
    }
}
