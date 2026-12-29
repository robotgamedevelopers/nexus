// Swap row 3.10 (t-sp-upgrade-keeps): an application upgrade does not wait for ever. It waits only for work, then
// stops every idle driver, which starts again on its next prompt.
//
// What v1.0.80 does (the drain, its fallback when the in-place swap cannot be used; that swap, which keeps drivers
// running, is the later held-processes row):
//   - A drain only sets a deadline (src/server/server.cpp:1591-1598, Drain::request). The server keeps serving and
//     every driver keeps running; work runs to its end (drain.h:3-10, drain.cpp:9-17).
//   - It hands over at the first quiet point, when no session holds work (Drivers::busy, drivers.cpp:1813-1816: an
//     open turn, a driver starting, or a background agent, supervisor.h:629-631). Only then is every driver ended
//     (Supervisor::shutdown; with no turn open, endQuietly, supervisor.cpp:2023-2040): nothing in the transcript, no
//     cut owed.
//   - kDrainMs = 10 minutes (drain.h:33). Work still running at the deadline is not cut: the drain is withdrawn, the
//     server serves on, and the handover says "... not handed over to <build>, nothing was cut ..."
//     (server.cpp:3354-3359, handover.cpp:1210-1222). A later drain starts a new deadline.
//   - New mail is not held because a drain is on: a recipient that can take it takes it (hub.cpp:1811-1818 holds only
//     for one that cannot), and the drain waits for that turn too. Only mail already held waits
//     (server.cpp:3170, deliverHeld), and the next server delivers it.
//   - The next server starts a driver only for a session with work (drivers.cpp:1105-1130); any other starts on its
//     next prompt, resuming its vendor session (supervisor.cpp:2234, --resume).
//
// v2 before row 3.10: the drain (UnifiedServerEngine::drain_for_upgrade, which the L6 drain handler calls) refuses
// while any driver process exists ("live driver still owned by server"), and an idle driver never exits; core's daemon
// asks again every second (core/supervisor/daemon.cpp take_queued_swap). So an upgrade with any AI that has ever
// answered waits without end.
//
// Each case is one CTest test (app/CMakeLists.txt). The row's own checks go through expect_v1: until the product
// change they were each case's single expected point, where main prints the case's fixed line "upgrade-keeps <case>:
// EXPECTED-FAIL row 3.10" (a mark's PASS_REGULAR_EXPRESSION); with the change and no mark, that line fails the case. Any other failure (setup, the rig, a
// different check, a usage error, an unknown exception) prints no such line. The rig case passes and proves the
// harness: a drain with no driver ever started hands over, and the next build answers.
//
// Unit test: in-memory window link, a fake process host (no OS processes), a manual clock (time is an argument), and
// a state directory under the test's own working directory.
#include "desktop_test_harness.h"

#include <cstdint>
#include <filesystem>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {

using namespace nexus::app;
using namespace nexus::app::test;
namespace fs = std::filesystem;
namespace cp = nexus::core::platform;

// v1.0.80 src/server/drain.h:33 (kDrainMs).
constexpr std::uint64_t kV1DrainMs = 10ull * 60ull * 1000ull;

// Thrown only by expect_v1, at a case's single expected point (see the top of the file).
struct V1NotMet {};

void expect_v1(bool met) {
    if (!met) throw V1NotMet{};
}

// ---------------------------------------------------------------------------------------------------------------
// Rig

// A state directory inside the test's own working directory, fresh for each case.
struct LocalState {
    explicit LocalState(const std::string& name) : path(fs::current_path() / ("upgrade-keeps-" + name)) {
        std::error_code ec;
        fs::remove_all(path, ec);
        fs::create_directories(path);
    }
    ~LocalState() {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
    LocalState(const LocalState&) = delete;
    LocalState& operator=(const LocalState&) = delete;
    fs::path path;
};

// A scripted vendor: a line written to a seat's driver that contains `needle` is answered with `lines`.
struct Script {
    struct Rule {
        std::string seat;
        std::string needle;
        std::vector<std::string> lines;
        unsigned sends = 0;
    };
    std::vector<Rule> rules;
    std::vector<std::pair<std::string, std::string>> written;

    void on(std::string seat, std::string needle, std::vector<std::string> lines) {
        rules.push_back(Rule{std::move(seat), std::move(needle), std::move(lines), 0});
    }
    unsigned sends(std::string_view needle) const {
        unsigned n = 0;
        for (const auto& r : rules) {
            if (r.needle == needle) n += r.sends;
        }
        return n;
    }
    bool wrote_containing(const std::string& seat, std::string_view text) const {
        for (const auto& w : written) {
            if (w.first == seat && w.second.find(text) != std::string::npos) return true;
        }
        return false;
    }
    PerSessionMockHost::ReplyFn fn() {
        return [this](const std::string& seat, std::string_view line) -> std::vector<std::string> {
            written.emplace_back(seat, std::string(line));
            for (auto& r : rules) {
                if (r.seat == seat && line.find(r.needle) != std::string_view::npos) {
                    ++r.sends;
                    return r.lines;
                }
            }
            return {};
        };
    }
};

std::string init_line(std::string_view vendor_session) {
    // The made-up Claude says its version, as a real one does: an admin Claude that says none is stopped by the shell
    // guards' version gate (app/drivers/hook_calls.h claude_holds_guard_hooks) before it runs a tool.
    return std::string(R"({"type":"system","subtype":"init","session_id":")") + std::string(vendor_session) +
           R"(","claude_code_version":"2.1.322"})";
}

std::string start_line(std::string_view message_id) {
    return std::string(R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":")") +
           std::string(message_id) + R"("}}})";
}

std::vector<std::string> opening(std::string_view vendor_session, std::string_view message_id,
                                 std::string_view first_text) {
    return {init_line(vendor_session), start_line(message_id), make_text_delta(first_text)};
}

unsigned spawns_for(const PerSessionMockHost& host, std::string_view seat) {
    unsigned n = 0;
    for (const auto& spec : host.spawned_specs()) {
        if (fs::path(spec.cwd).filename().string() == seat) ++n;
    }
    return n;
}

bool argv_has_pair(const drivers::HarnessLaunchSpec& spec, std::string_view flag, std::string_view value) {
    for (std::size_t i = 0; i + 1 < spec.argv.size(); ++i) {
        if (spec.argv[i] == flag && spec.argv[i + 1] == value) return true;
    }
    return false;
}

engine::EngineConfig make_config(const LocalState& state, bus::ManualClock& clock, const char* repo_root,
                                 const char* guid) {
    engine::EngineConfig config;
    config.state_dir = state.path.string();
    config.game_dir = repo_root;
    config.day1_bridge_nova_clis = false;
    config.server_guid = guid;
    config.clock_override = &clock;
    config.local_roster_window = true;
    return config;
}

// The drain as core asks it of the running build: the engine's one drain entry, which the L6 drain handler
// (app/engine/engine.cpp, "nexus.runtime.drain") calls too. A refusal leaves the build serving; an answer is the
// payload the next build is opened with.
cp::Status drain_once(engine::UnifiedServerEngine& server, std::vector<std::uint8_t>& payload) {
    return server.drain_for_upgrade(payload);
}

// The next build: opened as core's handover opens it (L6ServerHandler::on_handover: open for recovery, then the
// payload), on the same state directory, with its own process host.
std::unique_ptr<engine::UnifiedServerEngine> open_next_build(const engine::EngineConfig& config,
                                                             const std::vector<std::uint8_t>& payload) {
    auto next = std::make_unique<engine::UnifiedServerEngine>(config);
    const auto opened = next->open(true);
    if (!opened.ok()) throw std::runtime_error("next build open: " + opened.what);
    const auto restored = next->restore_handover(payload);
    if (!restored.ok()) throw std::runtime_error("next build restore_handover: " + restored.what);
    return next;
}

void step(const char* name, const char* what) {
    std::cout << "upgrade-keeps " << name << ": " << what << "\n";
}

std::string sid_of(const window::TabState& tab) {
    return std::to_string(tab.session_id);
}

const drivers::SessionSnapshot& snap(engine::UnifiedServerEngine& server, const std::string& sid) {
    const auto* s = server.drivers().session(sid);
    require(s != nullptr, "driver session exists");
    return *s;
}

// Pumps the window and the bus together, bounded.
template <class Pred>
bool settle(Desktop& desktop, engine::UnifiedServerEngine& server, Pred&& pred, unsigned rounds = 64) {
    return desktop.pump_until([&] {
        (void)server.tick_bus();
        return pred();
    }, rounds);
}

void pump_quiet(Desktop& desktop, engine::UnifiedServerEngine& server, unsigned rounds = 6) {
    for (unsigned i = 0; i < rounds; ++i) {
        (void)server.tick_bus();
        desktop.pump(2);
    }
}

// The drain at its quiet point, as v1 reaches it (endQuietly): the first ask closes every idle driver's input and
// answers wait, naming no AI; the fake drivers never exit by themselves, so v1's endGrace passes and the engine's poll
// ends them quietly; the next ask hands over. Returns that last answer.
cp::Status drain_at_quiet_point(Desktop& desktop, engine::UnifiedServerEngine& server, bus::ManualClock& clock,
                                std::vector<std::uint8_t>& payload) {
    const auto first = drain_once(server, payload);
    if (first.ok()) return first;
    require(first.code == cp::Code::busy && first.what == "draining: the drivers are ending",
            "at the quiet point the first ask ends the idle drivers and waits for them");
    for (const auto& id : server.drivers().session_ids()) {
        const auto work = server.drivers().upgrade_work(id);
        require(work.empty() || work == drivers::DriverSessionManager::kUpgradeWorkEnding,
                "at the quiet point no session holds work");
    }
    clock.advance(drivers::DriverSessionManager::kUpgradeEndGraceMs);
    pump_quiet(desktop, server);
    return drain_once(server, payload);
}

bool turn_settled(Desktop& desktop, engine::UnifiedServerEngine& server, const window::TabState& tab,
                  std::size_t entries) {
    const auto* drv = server.drivers().session(sid_of(tab));
    const auto* view = desktop.transcript(tab.session_id);
    return drv && drv->open_turn == 0 && view && view->streaming_text().empty() &&
           view->committed_entries().size() == entries;
}

bool transcript_has(Desktop& desktop, const window::TabState& tab, std::string_view text) {
    const auto* view = desktop.transcript(tab.session_id);
    if (!view) return false;
    for (const auto& e : view->committed_entries()) {
        if (e.text == text) return true;
    }
    return false;
}

bool transcript_mentions(Desktop& desktop, const window::TabState& tab, std::string_view needle) {
    const auto* view = desktop.transcript(tab.session_id);
    if (!view) return false;
    for (const auto& e : view->committed_entries()) {
        if (e.text.find(needle) != std::string::npos) return true;
    }
    return view->streaming_text().find(needle) != std::string::npos;
}

constexpr char kOneAi[] = R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true}]})";
constexpr char kTwoAis[] =
    R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true},)"
    R"({"name":"beta","accounts":["fixture"],"admin":true}]})";

// ---------------------------------------------------------------------------------------------------------------
// rig: passes today. No driver has ever started, so the drain answers at once, and the next build starts alpha's
// driver on its first prompt. Proves drain_once, open_next_build and the scripted host.

void case_rig(const char* repo_root) {
    const char* name = "rig";
    LocalState state(name);
    write_roster_fixtures(state.path, kOneAi);
    bus::ManualClock clock;
    const auto base = make_config(state, clock, repo_root, "0193a6f2-4c1e-7d3b-9a52-61f0c8e2c301");

    Script before;
    PerSessionMockHost host1(before.fn());
    auto cfg1 = base;
    cfg1.driver_process_host_override = &host1;
    std::vector<std::uint8_t> payload;
    std::uint64_t alpha_id = 0;
    {
        engine::UnifiedServerEngine server(cfg1);
        const auto opened = server.open();
        if (!opened.ok()) throw std::runtime_error("open: " + opened.what);
        {
            Desktop desktop(server, cfg1);
            alpha_id = desktop.tab("alpha").session_id;
            require(alpha_id != 0, "alpha has a session");
        }
        const auto drained = drain_once(server, payload);
        require(drained.ok() && !payload.empty(), "a build with no driver ever started hands over at once");
        server.close();
    }
    step(name, "drained with no driver");

    Script after;
    after.on("alpha", "Rig prompt.", opening("vendor-rig", "rig-1", "Rig "));
    PerSessionMockHost host2(after.fn());
    auto cfg2 = base;
    cfg2.driver_process_host_override = &host2;
    auto next = open_next_build(cfg2, payload);
    Desktop desktop(*next, cfg2);
    const auto alpha = desktop.tab("alpha");
    require(alpha.session_id == alpha_id, "the next build keeps alpha's session");
    pump_quiet(desktop, *next);
    require(host2.spawned_specs().empty(), "the next build starts no driver before a prompt");
    desktop.type_and_submit(alpha, "Rig prompt.");
    require(after.sends("Rig prompt.") == 1u && spawns_for(host2, "alpha") == 1u,
            "the first prompt on the next build starts alpha's driver once");
    enqueue_completion(host2, "alpha", "answer.", "Rig answer.");
    require(settle(desktop, *next, [&] { return turn_settled(desktop, *next, alpha, 2); }),
            "the next build answers the prompt");
    step(name, "next build answered");
}

// ---------------------------------------------------------------------------------------------------------------
// idle: with no work the drain hands over at once; the idle driver is stopped then, quietly, and the next prompt
// starts it again with nothing lost.

void case_idle(const char* repo_root) {
    const char* name = "idle";
    LocalState state(name);
    write_roster_fixtures(state.path, kOneAi);
    bus::ManualClock clock;
    const auto base = make_config(state, clock, repo_root, "0193a6f2-4c1e-7d3b-9a52-61f0c8e2c302");

    Script before;
    before.on("alpha", "Idle turn one.", opening("vendor-alpha-1", "idle-1", "First "));
    PerSessionMockHost host1(before.fn());
    auto cfg1 = base;
    cfg1.driver_process_host_override = &host1;
    std::vector<std::uint8_t> payload;
    std::string alpha_sid;
    {
        engine::UnifiedServerEngine server(cfg1);
        const auto opened = server.open();
        if (!opened.ok()) throw std::runtime_error("open: " + opened.what);
        {
            Desktop desktop(server, cfg1);
            const auto alpha = desktop.tab("alpha");
            alpha_sid = sid_of(alpha);
            desktop.type_and_submit(alpha, "Idle turn one.");
            enqueue_completion(host1, "alpha", "answer.", "First answer.");
            require(settle(desktop, server, [&] { return turn_settled(desktop, server, alpha, 2); }),
                    "turn one settled");
            require(host1.seat_alive("alpha") && snap(server, alpha_sid).driver_alive &&
                        snap(server, alpha_sid).vendor_session_id == "vendor-alpha-1",
                    "after its turn alpha's driver is alive and idle");
            step(name, "alpha idle with a live driver");

            // The row: the drain does not wait on an idle driver. With no work it ends it gently, and hands over once
            // it is gone.
            const auto drained = drain_at_quiet_point(desktop, server, clock, payload);
            expect_v1(drained.ok() && !payload.empty());
            step(name, "drain answered at once");
            require(!host1.seat_alive("alpha") && server.drivers().driver_pid(alpha_sid) <= 0,
                    "the idle driver was stopped");
            const auto& s = snap(server, alpha_sid);
            require(!s.driver_alive && !s.durable_live && !s.driver_down && s.return_owed == 0 && s.open_turn == 0,
                    "stopped quietly: not down, nothing owed, no live mark left for the next build to call a crash");
            require(turn_settled(desktop, server, alpha, 2) && !transcript_mentions(desktop, alpha, "RETURNED"),
                    "nothing was added to alpha's transcript (v1 endQuietly)");
        }
        server.close();
    }

    Script after;
    after.on("alpha", "Idle turn two.", opening("vendor-alpha-1", "idle-2", "Second "));
    PerSessionMockHost host2(after.fn());
    auto cfg2 = base;
    cfg2.driver_process_host_override = &host2;
    auto next = open_next_build(cfg2, payload);
    Desktop desktop(*next, cfg2);
    const auto alpha = desktop.tab("alpha");
    require(sid_of(alpha) == alpha_sid, "the next build keeps alpha's session");
    pump_quiet(desktop, *next);
    require(spawns_for(host2, "alpha") == 0u, "the next build does not start alpha's driver before a prompt");
    {
        const auto& s = snap(*next, alpha_sid);
        require(!s.driver_down && s.return_owed == 0 && s.open_turn == 0,
                "the next build sees a quiet stop, not a crash: not down, nothing owed");
    }
    require(transcript_has(desktop, alpha, "Idle turn one.") && transcript_has(desktop, alpha, "First answer."),
            "turn one is in the next build's transcript");
    step(name, "next build open, alpha not started");

    desktop.type_and_submit(alpha, "Idle turn two.");
    require(after.sends("Idle turn two.") == 1u && spawns_for(host2, "alpha") == 1u,
            "the next prompt starts alpha's driver again, once");
    require(argv_has_pair(host2.spawned_specs().front(), "--resume", "vendor-alpha-1"),
            "the new driver resumes alpha's vendor session (v1 supervisor.cpp:2234)");
    require(!after.wrote_containing("alpha", "RETURNED"), "no cut notice rides on the next prompt");
    enqueue_completion(host2, "alpha", "answer.", "Second answer.");
    require(settle(desktop, *next, [&] { return turn_settled(desktop, *next, alpha, 4); }),
            "turn two settled: all four entries, nothing lost or doubled");
    step(name, "next prompt restarted alpha");
}

// ---------------------------------------------------------------------------------------------------------------
// open-turn: an open turn is waited for, to its end and no longer; an idle AI beside it runs on meanwhile, and both
// idle drivers are stopped at the quiet point.

void case_open_turn(const char* repo_root) {
    const char* name = "open-turn";
    LocalState state(name);
    write_roster_fixtures(state.path, kTwoAis);
    bus::ManualClock clock;
    const auto base = make_config(state, clock, repo_root, "0193a6f2-4c1e-7d3b-9a52-61f0c8e2c303");

    Script before;
    before.on("beta", "Beta turn.", opening("vendor-beta-1", "ot-b1", "Beta "));
    before.on("alpha", "Alpha long turn.", opening("vendor-alpha-1", "ot-a1", "Working "));
    PerSessionMockHost host1(before.fn());
    auto cfg1 = base;
    cfg1.driver_process_host_override = &host1;
    std::vector<std::uint8_t> payload;
    std::string alpha_sid;
    std::string beta_sid;
    {
        engine::UnifiedServerEngine server(cfg1);
        const auto opened = server.open();
        if (!opened.ok()) throw std::runtime_error("open: " + opened.what);
        {
            Desktop desktop(server, cfg1);
            const auto alpha = desktop.tab("alpha");
            const auto beta = desktop.tab("beta");
            alpha_sid = sid_of(alpha);
            beta_sid = sid_of(beta);
            desktop.type_and_submit(beta, "Beta turn.");
            enqueue_completion(host1, "beta", "done.", "Beta done.");
            require(settle(desktop, server, [&] { return turn_settled(desktop, server, beta, 2); }),
                    "beta's turn settled; beta idle");
            desktop.type_and_submit(alpha, "Alpha long turn.");
            require(settle(desktop, server, [&] { return snap(server, alpha_sid).open_turn == 1; }),
                    "alpha's turn is open");
            step(name, "alpha working, beta idle");

            const auto first = drain_once(server, payload);
            require(!first.ok() && first.code == cp::Code::busy, "the drain waits while alpha's turn is open");
            require(host1.seat_alive("beta") && snap(server, beta_sid).driver_alive,
                    "beta's idle driver runs on: a drain stops nothing before its quiet point (v1 server.cpp:1591-1598)");
            require(host1.seat_alive("alpha") && snap(server, alpha_sid).open_turn == 1 &&
                        snap(server, alpha_sid).return_owed == 0,
                    "alpha's open turn is not cut");
            step(name, "first drain refused, both drivers kept");

            clock.advance(kV1DrainMs - 60'000);
            const auto later = drain_once(server, payload);
            require(!later.ok() && later.code == cp::Code::busy && host1.seat_alive("alpha") &&
                        snap(server, alpha_sid).open_turn == 1,
                    "inside the deadline the drain still waits and still cuts nothing");

            enqueue_completion(host1, "alpha", "to the end.", "Working to the end.");
            require(settle(desktop, server, [&] { return turn_settled(desktop, server, alpha, 2); }),
                    "alpha's turn ended by itself");
            const auto done = drain_at_quiet_point(desktop, server, clock, payload);
            expect_v1(done.ok() && !payload.empty());
            require(!host1.seat_alive("alpha") && !snap(server, alpha_sid).driver_down &&
                        snap(server, alpha_sid).return_owed == 0 && !host1.seat_alive("beta") &&
                        !snap(server, beta_sid).driver_down && snap(server, beta_sid).return_owed == 0,
                    "at the quiet point both idle drivers were stopped quietly");
            step(name, "turn ended, drain answered");
        }
        server.close();
    }

    Script after;
    PerSessionMockHost host2(after.fn());
    auto cfg2 = base;
    cfg2.driver_process_host_override = &host2;
    auto next = open_next_build(cfg2, payload);
    Desktop desktop(*next, cfg2);
    const auto alpha = desktop.tab("alpha");
    const auto beta = desktop.tab("beta");
    pump_quiet(desktop, *next);
    require(host2.spawned_specs().empty(), "the next build starts neither driver before a prompt");
    require(transcript_has(desktop, alpha, "Working to the end.") && !transcript_mentions(desktop, alpha, "cut"),
            "alpha's whole reply is in the next build, with no cut notice");
    require(transcript_has(desktop, beta, "Beta done."), "beta's reply is in the next build");
    require(snap(*next, alpha_sid).return_owed == 0 && snap(*next, beta_sid).return_owed == 0 &&
                !snap(*next, alpha_sid).driver_down && !snap(*next, beta_sid).driver_down,
            "neither AI is down or owed a notice in the next build");
    step(name, "next build clean");
}

// ---------------------------------------------------------------------------------------------------------------
// endless: a turn that never ends does not block the upgrade for ever. As v1 (drain.h:8-10, server.cpp:3354-3359):
// at kDrainMs the drain is withdrawn, nothing is cut, the build serves on, and the refusal says so; a later drain
// starts a new deadline and hands over at the next quiet point.

void case_endless(const char* repo_root) {
    const char* name = "endless";
    LocalState state(name);
    write_roster_fixtures(state.path, kOneAi);
    bus::ManualClock clock;
    const auto base = make_config(state, clock, repo_root, "0193a6f2-4c1e-7d3b-9a52-61f0c8e2c304");

    Script before;
    before.on("alpha", "Never ending turn.", opening("vendor-alpha-1", "en-1", "Still going "));
    PerSessionMockHost host1(before.fn());
    auto cfg1 = base;
    cfg1.driver_process_host_override = &host1;
    std::vector<std::uint8_t> payload;
    engine::UnifiedServerEngine server(cfg1);
    const auto opened = server.open();
    if (!opened.ok()) throw std::runtime_error("open: " + opened.what);
    Desktop desktop(server, cfg1);
    const auto alpha = desktop.tab("alpha");
    const std::string alpha_sid = sid_of(alpha);
    desktop.type_and_submit(alpha, "Never ending turn.");
    require(settle(desktop, server, [&] { return snap(server, alpha_sid).open_turn == 1; }), "alpha's turn is open");

    const auto first = drain_once(server, payload);
    require(!first.ok() && first.code == cp::Code::busy, "the drain waits for the open turn");
    require(first.what == "draining: work is still running (an open turn or a background agent)",
            "the refusal is v1's fixed wording and names no AI");
    step(name, "drain asked");

    clock.advance(kV1DrainMs - 1);
    const auto before_deadline = drain_once(server, payload);
    require(!before_deadline.ok() && before_deadline.what.find("withdrawn") == std::string::npos,
            "a millisecond before the deadline the drain still waits");

    clock.advance(1);
    const auto at_deadline = drain_once(server, payload);
    require(!at_deadline.ok() && payload.empty(), "at the deadline the build does not hand over");
    // At the deadline the drain is withdrawn and says nothing was cut (v1 handover.cpp:1213-1222).
    expect_v1(at_deadline.what.find("withdrawn") != std::string::npos &&
              at_deadline.what.find("nothing was cut") != std::string::npos);
    require(at_deadline.what.find("alpha") == std::string::npos, "the withdrawal names no AI, as v1's does");
    require(host1.seat_alive("alpha") && snap(server, alpha_sid).open_turn == 1 &&
                snap(server, alpha_sid).return_owed == 0 && !snap(server, alpha_sid).driver_down,
            "alpha's turn runs on: not cut, nothing owed");
    step(name, "withdrawn at the deadline, turn kept");

    // The withdrawn build serves on: the turn still ends normally on it.
    enqueue_completion(host1, "alpha", "at last.", "Still going at last.");
    require(settle(desktop, server, [&] { return turn_settled(desktop, server, alpha, 2); }),
            "the turn ends normally on the build that serves on");

    // A later drain is a new one, with its own deadline; at this quiet point it hands over at once.
    clock.advance(kV1DrainMs * 3);
    const auto again = drain_at_quiet_point(desktop, server, clock, payload);
    require(again.ok() && !payload.empty(), "a later drain at a quiet point hands over");
    require(!host1.seat_alive("alpha") && !snap(server, alpha_sid).driver_down,
            "and alpha's idle driver was stopped quietly");
    step(name, "later drain handed over");
}

// ---------------------------------------------------------------------------------------------------------------
// queued-mail: a queued prompt and mail are neither lost nor doubled. The queue goes on during the drain (v1 serves its
// windows while draining); new mail is taken by the recipient's live driver, as v1 holds only mail for a recipient
// that cannot take it (hub.cpp:1811-1818), and the drain waits for that turn too. The next build replays nothing, and
// mail there for an AI whose driver the upgrade stopped starts that driver again.

void case_queued_mail(const char* repo_root) {
    const char* name = "queued-mail";
    LocalState state(name);
    write_roster_fixtures(state.path, kTwoAis);
    bus::ManualClock clock;
    const auto base = make_config(state, clock, repo_root, "0193a6f2-4c1e-7d3b-9a52-61f0c8e2c305");
    constexpr char kSubject[] = "upgrade-keeps mail";
    constexpr char kBody[] = "Mail for beta held across the upgrade.";

    Script before;
    before.on("beta", "Beta first.", opening("vendor-beta-1", "qm-b1", "Beta "));
    before.on("alpha", "Alpha one.", opening("vendor-alpha-1", "qm-a1", "One "));
    before.on("alpha", "Alpha two queued.", opening("vendor-alpha-1", "qm-a2", "Two "));
    before.on("beta", kBody, opening("vendor-beta-1", "qm-b2", "Mail "));
    PerSessionMockHost host1(before.fn());
    auto cfg1 = base;
    cfg1.driver_process_host_override = &host1;
    std::vector<std::uint8_t> payload;
    std::string alpha_sid;
    std::string beta_sid;
    {
        engine::UnifiedServerEngine server(cfg1);
        const auto opened = server.open();
        if (!opened.ok()) throw std::runtime_error("open: " + opened.what);
        {
            Desktop desktop(server, cfg1);
            const auto alpha = desktop.tab("alpha");
            const auto beta = desktop.tab("beta");
            alpha_sid = sid_of(alpha);
            beta_sid = sid_of(beta);
            desktop.type_and_submit(beta, "Beta first.");
            enqueue_completion(host1, "beta", "done.", "Beta first done.");
            require(settle(desktop, server, [&] { return turn_settled(desktop, server, beta, 2); }), "beta idle");
            desktop.type_and_submit(alpha, "Alpha one.");
            require(settle(desktop, server, [&] { return snap(server, alpha_sid).open_turn == 1; }),
                    "alpha's turn one is open");
            desktop.type_and_submit(alpha, "Alpha two queued.");
            require(settle(desktop, server, [&] { return snap(server, alpha_sid).queue.size() == 1u; }),
                    "alpha's turn two is queued behind turn one");
            step(name, "alpha working with a queued prompt, beta idle");

            const auto first = drain_once(server, payload);
            require(!first.ok() && first.code == cp::Code::busy, "the drain waits for alpha's open turn");
            require(host1.seat_alive("beta"), "beta's idle driver runs on while the drain waits");

            bus::SendRequest mail;
            mail.from_session = alpha.session_id;
            mail.to = "beta";
            mail.subject = kSubject;
            mail.body = kBody;
            const auto receipt = server.bus().send(mail);
            require(receipt.status.ok, "alpha's mail to beta was accepted");
            require(settle(desktop, server, [&] { return before.sends(kBody) == 1u; }),
                    "beta's live driver takes the mail on this build: a drain holds no new mail (v1 hub.cpp:1811-1818)");
            require(spawns_for(host1, "beta") == 1u, "beta's own driver took it; none was started again");
            const auto beta_busy = drain_once(server, payload);
            require(!beta_busy.ok() && beta_busy.code == cp::Code::busy, "the drain waits for beta's mail turn too");
            enqueue_completion(host1, "beta", "read.", "Mail read.");
            require(settle(desktop, server, [&] { return snap(server, beta_sid).open_turn == 0; }),
                    "beta's mail turn ended");
            step(name, "mail taken while draining");

            enqueue_completion(host1, "alpha", "end.", "One end.");
            require(settle(desktop, server, [&] { return before.sends("Alpha two queued.") == 1u; }),
                    "the queue goes on: turn two opens when turn one ends");
            const auto mid = drain_once(server, payload);
            require(!mid.ok() && mid.code == cp::Code::busy, "the drain waits for turn two as well");
            enqueue_completion(host1, "alpha", "end.", "Two end.");
            require(settle(desktop, server, [&] { return turn_settled(desktop, server, alpha, 4); }),
                    "turn two ended");
            const auto done = drain_at_quiet_point(desktop, server, clock, payload);
            expect_v1(done.ok() && !payload.empty());
            step(name, "handed over at the quiet point");
        }
        server.close();
    }

    constexpr char kSubject2[] = "upgrade-keeps mail after";
    constexpr char kBody2[] = "Mail for beta on the next build.";
    Script after;
    after.on("beta", kBody2, opening("vendor-beta-1", "qm-b3", "Later "));
    PerSessionMockHost host2(after.fn());
    auto cfg2 = base;
    cfg2.driver_process_host_override = &host2;
    auto next = open_next_build(cfg2, payload);
    Desktop desktop(*next, cfg2);
    const auto alpha = desktop.tab("alpha");
    const auto beta = desktop.tab("beta");
    pump_quiet(desktop, *next, 8);
    require(transcript_has(desktop, alpha, "Alpha one.") && transcript_has(desktop, alpha, "One end.") &&
                transcript_has(desktop, alpha, "Alpha two queued.") && transcript_has(desktop, alpha, "Two end."),
            "both of alpha's prompts and replies are in the next build");
    require(transcript_has(desktop, beta, "Mail read."), "beta's reply to the mail is in the next build");
    require(before.sends("Alpha one.") == 1u && before.sends("Alpha two queued.") == 1u && before.sends(kBody) == 1u &&
                after.sends(kBody) == 0u && host2.spawned_specs().empty(),
            "each prompt and the mail were sent exactly once; the next build replays nothing and starts no driver");
    bool delivered = false;
    for (const auto& m : next->bus().snapshot().messages) {
        if (m.subject == kSubject) delivered = m.stage == bus::MessageStage::Delivered;
    }
    require(delivered, "the mail is Delivered in the next build");
    step(name, "next build clean");

    // Mail for an AI whose driver the upgrade stopped starts it again, as a prompt does.
    bus::SendRequest mail;
    mail.from_session = alpha.session_id;
    mail.to = "beta";
    mail.subject = kSubject2;
    mail.body = kBody2;
    const auto receipt = next->bus().send(mail);
    require(receipt.status.ok, "alpha's mail on the next build was accepted");
    require(settle(desktop, *next, [&] { return after.sends(kBody2) == 1u; }),
            "the next build delivers the mail, starting beta's driver for it");
    require(spawns_for(host2, "beta") == 1u && spawns_for(host2, "alpha") == 0u,
            "only beta was started: by its mail; alpha waits for a prompt");
    require(argv_has_pair(host2.spawned_specs().front(), "--resume", "vendor-beta-1"),
            "beta's new driver resumes its vendor session");
    enqueue_completion(host2, "beta", "read.", "Later read.");
    require(settle(desktop, *next, [&] { return snap(*next, beta_sid).open_turn == 0; }), "beta's mail turn ended");
    step(name, "next build delivered new mail");
}

// ---------------------------------------------------------------------------------------------------------------
// background: a background agent is work (v1 Supervisor::holdsWork, supervisor.h:629-631). An AI whose turn ended
// with an agent still running is not idle: its driver is kept, and the drain waits for the agent's end.

void case_background(const char* repo_root) {
    const char* name = "background";
    LocalState state(name);
    write_roster_fixtures(state.path, kOneAi);
    bus::ManualClock clock;
    const auto base = make_config(state, clock, repo_root, "0193a6f2-4c1e-7d3b-9a52-61f0c8e2c306");

    Script before;
    before.on("alpha", "Start an agent.", opening("vendor-alpha-1", "bg-1", "Agent "));
    PerSessionMockHost host1(before.fn());
    auto cfg1 = base;
    cfg1.driver_process_host_override = &host1;
    std::vector<std::uint8_t> payload;
    engine::UnifiedServerEngine server(cfg1);
    const auto opened = server.open();
    if (!opened.ok()) throw std::runtime_error("open: " + opened.what);
    Desktop desktop(server, cfg1);
    const auto alpha = desktop.tab("alpha");
    const std::string alpha_sid = sid_of(alpha);
    desktop.type_and_submit(alpha, "Start an agent.");
    host1.enqueue_stdout(
        "alpha",
        R"({"type":"system","subtype":"task_started","task_id":"task_bg_1","run_id":"r1","tool_use_id":"tu_bg","task_type":"local_agent","is_backgrounded":true,"description":"upgrade-keeps agent"})");
    enqueue_completion(host1, "alpha", "started.", "Agent started.");
    require(settle(desktop, server, [&] {
                const auto& s = snap(server, alpha_sid);
                return s.open_turn == 0 && s.child_count == 1;
            }),
            "alpha's turn ended with a background agent running");
    step(name, "turn ended, agent running");

    const auto first = drain_once(server, payload);
    require(!first.ok() && first.code == cp::Code::busy, "the drain waits for the background agent");
    require(host1.seat_alive("alpha") && snap(server, alpha_sid).child_count == 1,
            "an AI with an agent running is not idle: its driver is kept");

    host1.enqueue_stdout(
        "alpha",
        R"({"type":"system","subtype":"task_notification","task_id":"task_bg_1","run_id":"r1","status":"completed","summary":"done"})");
    require(settle(desktop, server, [&] { return snap(server, alpha_sid).child_count == 0; }), "the agent ended");
    // Claude has the result queued and begins a turn of its own to hand it over: that is work too (v1 driver.ts syncBusy).
    const auto handing = drain_once(server, payload);
    require(!handing.ok() && handing.code == cp::Code::busy && host1.seat_alive("alpha"),
            "the drain waits for the hand-over");
    enqueue_completion(host1, "alpha", "done.", "The agent is done.");
    require(settle(desktop, server, [&] {
                const auto& s = snap(server, alpha_sid);
                return s.open_turn == 0 && server.drivers().upgrade_work(alpha_sid).empty();
            }),
            "the hand-over's turn ended");
    const auto done = drain_at_quiet_point(desktop, server, clock, payload);
    expect_v1(done.ok() && !payload.empty());
    require(!host1.seat_alive("alpha") && !snap(server, alpha_sid).driver_down, "alpha was stopped quietly");
    step(name, "agent ended, drain answered");
}

// The drain arrives just after Enter, then tries again when the account runs out.
// Use the same Desktop inputs as credits_queued_prompt, and actually replace both
// engines before the reset. The second prompt belongs to exactly one queue.
void case_limit(const char* repo_root) {
    LocalState state("limit");
    write_roster_fixtures(state.path, kOneAi);
    bus::ManualClock clock;
    clock.set(1'700'000'000'000ULL);
    constexpr std::uint64_t reset = 1'700'000'300ULL;
    auto cfg = make_config(state, clock, repo_root, "0193a6f2-4c1e-7d3b-9a52-61f0c8e2c309");
    const std::string first = "Check the agenda.", second = "Bring the minutes.";
    Script wire;
    wire.on("alpha", first, opening("vendor-day", "agenda", "Looking at "));
    wire.on("alpha", "Credits have reset", opening("vendor-day", "resumed", "Resumed "));
    wire.on("alpha", second, opening("vendor-day", "minutes", "Here "));
    std::vector<std::uint8_t> server_blob, window_blob;
    std::string sid;
    {
        PerSessionMockHost host(wire.fn());
        cfg.driver_process_host_override = &host;
        engine::UnifiedServerEngine server(cfg);
        require(server.open().ok(), "open before limit");
        Desktop desk(server, cfg);
        const auto a = desk.tab("alpha");
        sid = sid_of(a);
        desk.type_and_submit(a, first);
        desk.type_and_submit(a, second);
        require(settle(desk, server, [&] {
            return snap(server, sid).open_turn && snap(server, sid).queue.size() == 1;
        }), "turn in progress, one more prompt queued");
        require(drain_once(server, server_blob).code == cp::Code::busy && server_blob.empty() &&
                wire.sends(first) == 1 && !wire.sends(second), "update waits for open turn");
        host.enqueue_stdout("alpha", R"({"type":"rate_limit_event","rate_limit_info":{"status":"rejected","rateLimitType":"five_hour","message":"5h usage limit reached","resetsAt":1700000300}})");
        host.enqueue_stdout("alpha", R"({"type":"result","subtype":"error_during_execution","is_error":true})");
        require(settle(desk, server, [&] {
            const auto& s = snap(server, sid);
            return !s.open_turn && s.credits.out() && s.credits.reset_at() == reset && s.queue.size() == 1;
        }), "second prompt still waits at the limit");
        const auto drained = drain_at_quiet_point(desk, server, clock, server_blob);
        const auto& held = snap(server, sid);
        std::cerr << "after quiet stop: " << drained.what << " credits=" << held.credits.out()
                  << " queued=" << held.queue.size() << " down=" << held.driver_down << " open=" << held.open_turn
                  << " starts=" << spawns_for(host, "alpha") << " second writes=" << wire.sends(second) << "\n";
        require(!wire.sends(second), "upgrade released the waiting prompt before reset");
        require(drained.ok(), "upgrade while held");
        require(desk.window().save_handover(window_blob).ok(), "window gives its state");
    }
    PerSessionMockHost next_host(wire.fn());
    cfg.driver_process_host_override = &next_host;
    auto next = open_next_build(cfg, server_blob);
    Desktop desk(*next, cfg, &window_blob);
    const auto a = desk.tab("alpha");
    require(sid_of(a) == sid, "same tab after upgrade");
    clock.set(reset * 1000 - 1);
    pump_quiet(desk, *next);
    const auto& s = snap(*next, sid);
    const auto* status = desk.shell().session_status_for(a.session_id);
    std::cout << "before reset: credits=" << s.credits.out() << " queued=" << s.queue.size()
              << " driver starts=" << next_host.spawned_specs().size() << " second writes=" << wire.sends(second) << "\n";
    require(status && status->credits_out && s.credits.out() && s.queue.size() == 1 &&
            !wire.sends(second) && next_host.spawned_specs().empty(), "no dispatch through the last held millisecond");
    clock.advance(1);
    require(settle(desk, *next, [&] { return wire.sends("Credits have reset") == 1 || wire.sends(second); }),
            "reset resumes work");
    if (!wire.sends(second)) enqueue_completion(next_host, "alpha", "work.", "Resumed work.");
    require(settle(desk, *next, [&] { return wire.sends(second) == 1; }), "queued prompt reached the new build");
    enqueue_completion(next_host, "alpha", "they are.", "Here they are.");
    require(settle(desk, *next, [&] {
        return !snap(*next, sid).open_turn && snap(*next, sid).queue.empty() && transcript_has(desk, a, "Here they are.");
    }), "the answer returned to the same tab");
    pump_quiet(desk, *next);
    require(wire.sends(first) == 1 && wire.sends(second) == 1 && wire.sends("Credits have reset") <= 1,
            "no repeat after settlement");
}

}  // namespace

int main(int argc, char** argv) {
    if (argc != 3) {
        std::cerr << "usage: app_engine_upgrade_keeps_test <nexus source root> "
                     "<rig|idle|open-turn|endless|queued-mail|background|limit>\n";
        return 2;
    }
    const std::string which = argv[2];
    try {
        if (which == "limit") case_limit(argv[1]);
        else if (which == "rig") case_rig(argv[1]);
        else if (which == "idle") case_idle(argv[1]);
        else if (which == "open-turn") case_open_turn(argv[1]);
        else if (which == "endless") case_endless(argv[1]);
        else if (which == "queued-mail") case_queued_mail(argv[1]);
        else if (which == "background") case_background(argv[1]);
        else {
            std::cerr << "unknown case\n";
            return 2;
        }
        std::cout << "upgrade-keeps " << which << ": PASS\n";
        return 0;
    } catch (const V1NotMet&) {
        // The one place the case's fixed line is printed: its single expected point was reached and not met.
        std::cout << "upgrade-keeps " << which << ": EXPECTED-FAIL row 3.10\n";
        return 1;
    } catch (const std::exception& ex) {
        std::cerr << "upgrade-keeps " << which << ": FAIL: " << ex.what() << "\n";
        return 1;
    } catch (...) {
        std::cerr << "upgrade-keeps " << which << ": FAIL: unknown exception\n";
        return 1;
    }
}
