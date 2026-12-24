// v1 parity, card `peer-start` (roadmap row 2.6, t-sp-peer-start): another AI's message to an AI whose driver is not
// running, driven on v2's engine (its own DriverSessionManager and BusEngine together) and checked against what
// v1.0.80 does.
//
// What v1.0.80 does (every line number at the tag v1.0.80, 6f6b54693):
//   * A nexus AI's nexus_bus_send goes through Hub::sendBus and Hub::deliverBus (src/sync/hub.cpp:1653, :1767). If
//     Hub::holdReason (hub.cpp:2077-2107) gives a reason, the message is held, durably, with no attempt at the driver
//     (hub.cpp:1808-1821), and Hub::deliverHeld (hub.cpp:2109-2149, every server pass) gives it once the reason is
//     gone, oldest first. Otherwise Drivers::prepareBus (src/server/drivers.cpp:1229) hands it to the supervisor, whose
//     prompt() (src/server/supervisor.cpp:865) queues it and whose advance() (:2605-2632) calls startDriver (:2173):
//     a driver that is merely not running (never started, exited idle, crashed) is started for it at once. The gate
//     is `phase_ != None || !deliverable() || held_ || down_ || !here || !present`, and nothing else.
//   * Reasons that hold (no start, no attempt): stopped by the person (hub.cpp:2083-2086), off duty (:2088-2090),
//     signed out (:2091-2095), out of credits with a reset time ahead or a provider's stated wait (:2101-2103,
//     Supervisor::creditsHeld, supervisor.cpp:821; src/server/credits.h:110-112). With no reset time nothing is held:
//     the turn is the check (tests/server/supervisor_test.cpp:3550-3558, testCreditsHeld).
//   * A driver that ends before it finishes a turn is a failed start (supervisor.cpp:1893-1896). nexus tries again at
//     once, and after 3 in a row (supervisor.h:88 kMaxFailedStarts) it stops starting it (supervisor.cpp:1916-1929):
//     the message stays given to the driver, its receipt says WAKE FAILED (drivers.cpp:2369-2378, hub.cpp:2252-2262,
//     :2343-2345), and nothing more is tried until the next prompt, which tries again from a count of 0. That next
//     prompt may be another AI's message: prompt() clears the hold and the count for any prompt (supervisor.cpp:927-932,
//     not inside `if (person)`).
//   * No next-attempt time is stored for a native message: a held one costs nothing while held (holdReason is read
//     before any attempt, hub.cpp:2123-2129), and the pass at a reset time comes from the supervisor's deadline
//     (Supervisor::creditDeadline, supervisor.cpp:785-799).
//
// The texts this card checks are v1's own, quoted from the source lines above and from v1's tests that assert them
// (tests/store/durable_test.cpp:1944-2071 test_native_bus_held). They are not recorded answers: v1's hub cannot be
// driven by a generator here, so each is quoted with its file and line. Receipt wording outside this row's (DELIVERED's
// own words, the receipt at send) is row 1.6's (sp-bus-tools) and is checked there; this card checks the stage word
// and the hold reasons this row feeds.
//
// v1 behaviour this card does not drive, and why:
//   * blocked on a prompt with the driver not running: v1's one such state is the person's choice after a model limit
//     (state_.modelLimitPending, supervisor.cpp:1398, :2606-2609; the message is given to the driver and nothing starts
//     until the person chooses). v2 holds the message the same way (app/drivers/model_limit.h; its test
//     is app_drivers_model_limit), with no driver started for it. No v1 test pins peer mail in it either.
//
// No real time, sockets, network or processes: a ManualClock, an in-memory scripted ProcessHost, a working directory of
// the test's own. Every wait is a bounded number of engine passes.

#include "../window_prompt.h"
#include "../common/v1_check.h"
#include "../common/work_dir.h"
#include "app/drivers/process.h"
#include "app/drivers/protocol.h"
#include "app/starlark/json_lite.h"

#include <cstdint>
#include <cstdlib>
#include <cstdio>
#include <deque>
#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace {

namespace fs = std::filesystem;
namespace jl = nexus::starlark::detail;
using namespace nexus::app;

// One check, through the parity helper (common/v1_check.h): its case id, what v1 does and where v1 says so, and what
// v2 gave. Each check is a case of its own, named by its id, so kExpectedFail below lists exactly the ones v2 fails.
void check(bool ok, const std::string& id, const std::string& v1, const std::string& detail = {}) {
    v1p::Case c(id);
    CHECK_V1(ok, v1 + (detail.empty() ? std::string{} : "\n  v2: " + detail));
}

// The rig itself: a setup step that fails is no answer about v1's behaviour. SETUP never counts it; it prints one
// V1-SETUP-FAILED line and ends the run with exit 2.
void require(bool ok, const std::string& what, const std::string& detail = {}) {
    SETUP(ok, what + (detail.empty() ? std::string{} : "; v2: " + detail));
}

// The checks v2 fails today, each with why. v1p::finish() fails one that fails and is not listed, an entry that names
// no check, and a listed check that passes. All of them are row 2.6's (t-sp-peer-start).
const char* const kNotStarted =
    "v2 starts a driver only on the person's prompt (app/drivers/sessions.cpp, open_turn_internal); the bus's wake sink "
    "answers FailedStart for a driver that is not running (app/engine/engine.cpp, EngineBusWakeSink::deliver). Row 2.6.";
const char* const kNoRetryTime =
    "the bus's holds are not fed from driver state and it keeps no next-attempt time, so held mail is attempted every "
    "tick (app/bus/bus.cpp). Row 2.6.";
const char* const kHoldWords =
    "compute_hold_reason (app/bus/presence.cpp) is never fed signed out or out of credits, and its words are not v1's. "
    "Row 2.6.";
const char* const kNoResetDown =
    "a usage limit marks the driver down (app/drivers/sessions.cpp), so the wake sink answers FailedStart and another "
    "AI's message does not start it. Row 2.6.";
const char* const kNoFailedStarts =
    "v2 keeps no failed-start count and no hold after 3 in a row (v1 supervisor.cpp:1893-1929). Row 2.6.";
const std::map<std::string, std::string> kExpectedFail = {
    {"never-started-starts", kNotStarted},
    {"never-started-turn", kNotStarted},
    {"never-started-receipt", kNotStarted},
    {"never-started-no-wake-failed", kNotStarted},
    {"exited-idle-starts", kNotStarted},
    {"exited-idle-turn", kNotStarted},
    {"exited-idle-receipt", kNotStarted},
    {"crashed-starts", kNotStarted},
    {"crashed-given-once", kNotStarted},
    {"crashed-receipt", kNotStarted},
    {"signed-out-no-start", kHoldWords},
    {"credits-reset-no-start", kHoldWords},
    {"signed-out-no-attempts", kNoRetryTime},
    {"credits-reset-no-attempts", kNoRetryTime},
    {"signed-out-receipt", kHoldWords},
    {"credits-reset-receipt", kHoldWords},
    {"credits-no-reset-starts", kNoResetDown},
    {"credits-no-reset-receipt", kNoResetDown},
    {"failed-starts-three", kNoFailedStarts},
    {"failed-starts-held", kNoFailedStarts},
    {"failed-starts-receipt", kNoFailedStarts},
    {"failed-starts-next-prompt", kNoFailedStarts},
    {"failed-starts-both-once", kNoFailedStarts},
    {"off-duty-back", kNotStarted},
};

bool has(const std::string& hay, const std::string& needle) { return hay.find(needle) != std::string::npos; }
// A receipt that answers at all: non-empty and in one of v1's stages (hub.cpp:2264-2349), so no "absent" check passes
// on an empty or unknown answer.
bool receipt(const std::string& r) { return r.rfind("QUEUED", 0) == 0 || r.rfind("DELIVERED", 0) == 0; }
std::size_t count_of(const std::string& hay, const std::string& needle) {
    std::size_t n = 0;
    for (auto at = hay.find(needle); at != std::string::npos; at = hay.find(needle, at + needle.size())) ++n;
    return n;
}

// ---- A scripted driver host: one log per AI (by its launch directory), every spawn counted ------------------------

struct DriverLog {
    std::vector<std::string> written;
    std::deque<std::string> pending;
};

class ScriptedHandle : public drivers::ProcessHandle {
public:
    ScriptedHandle(std::int64_t pid, DriverLog& log, std::optional<int> exits_at_once)
        : pid_(pid), log_(log), status_(exits_at_once), exited_(exits_at_once.has_value()) {}
    drivers::Status write_line(std::string_view line) override {
        if (exited_) return drivers::Status::failed("scripted driver exited");
        log_.written.emplace_back(line);
        return drivers::Status::ok();
    }
    drivers::Status close_stdin() override { return drivers::Status::ok(); }
    drivers::Status read_lines(int, std::vector<std::string>& out, bool& eof) override {
        out.assign(log_.pending.begin(), log_.pending.end());
        log_.pending.clear();
        eof = exited_;
        return drivers::Status::ok();
    }
    drivers::ProcessExit poll_exit() override {
        drivers::ProcessExit e;
        e.exited = exited_;
        if (exited_) {
            if (signal_) e.signal = signal_;
            else e.status = status_.value_or(0);
        }
        return e;
    }
    drivers::Status terminate(bool) override {
        exited_ = true;
        return drivers::Status::ok();
    }
    std::int64_t pid() const override { return pid_; }
    void exit_with(int status) {
        status_ = status;
        exited_ = true;
    }
    void kill_with(int sig) {
        signal_ = sig;
        exited_ = true;
    }

private:
    std::int64_t pid_;
    DriverLog& log_;
    std::optional<int> status_;
    std::optional<int> signal_;
    bool exited_ = false;
};

class ScriptedHost : public drivers::ProcessHost {
public:
    drivers::Status spawn(const drivers::HarnessLaunchSpec& spec, const std::vector<int>&,
                          std::unique_ptr<drivers::ProcessHandle>& out) override {
        logs.emplace_back();
        DriverLog& log = logs.back();
        auto& ai = by_cwd[spec.cwd];
        ++ai.spawns;
        ai.logs.push_back(&log);
        std::optional<int> exits;
        if (ai.fail_starts > 0) exits = ai.fail_status;  // a driver that ends before it says anything: a failed start
        auto h = std::make_unique<ScriptedHandle>(3000 + static_cast<std::int64_t>(logs.size()), log, exits);
        ai.live = h.get();
        out = std::move(h);
        return drivers::Status::ok();
    }
    struct PerAi {
        int spawns = 0;
        int fail_starts = 0;  // while > 0, every driver started for this AI ends at once (status fail_status)
        int fail_status = 2;
        std::vector<DriverLog*> logs;
        ScriptedHandle* live = nullptr;
    };
    std::deque<DriverLog> logs;
    std::map<std::string, PerAi> by_cwd;  // the launch directory (SessionConfig::project_dir) -> what was spawned there
};

// ---- v2's engine, as the stop card drives it -------------------------------------------------------------------------

struct Rig {
    fs::path dir;
    bus::ManualClock clock{1'796'140'800'000ULL};  // 2026-12-01T16:00:00Z, synthetic
    ScriptedHost host;
    std::uint64_t command_seq = 0;
    std::unique_ptr<engine::UnifiedServerEngine> eng;
    std::map<std::string, std::uint64_t> sid;
    std::map<std::string, std::string> cwd;

    explicit Rig(const char* name) : dir(nexus::v1_parity::v1_parity_work_dir(name)) {
        std::error_code ec;
        fs::remove_all(dir, ec);
        fs::create_directories(dir, ec);
        engine::EngineConfig cfg;
        cfg.state_dir = (dir / "state").string();
        cfg.server_guid = "0193a6f2-4c1e-7d3b-9a52-00000000a2e6";  // synthetic
        cfg.game_dir = NEXUS_PARITY_SCRIPTS_ROOT;
        cfg.allow_window_prompt = [](const std::string&, const std::string&) { return true; };
        cfg.clock_override = &clock;
        cfg.driver_process_host_override = &host;
        cfg.day1_bridge_nova_clis = false;  // never a host nova-* binary
        eng = std::make_unique<engine::UnifiedServerEngine>(cfg);
        require(eng->open().ok(), "the engine opens");
    }
    ~Rig() {
        if (eng) eng->close();
        std::error_code ec;
        fs::remove_all(dir, ec);
    }
    std::string ssid(const std::string& ai) { return std::to_string(sid[ai]); }

    // An AI with one session tab whose driver is not running: never started since the server started, as every AI is
    // after a server start (v2 creates the session at provision and starts its driver at its first prompt).
    void add(const std::string& ai) {
        vault::PqIdentity id;
        (void)eng->vault().create_seat_identity(ai, ai, vault::Owner::glenn, id, /*is_admin=*/true, /*is_server=*/false);
        require(eng->bus().add_ai(ai).ok, "add_ai " + ai);
        std::uint64_t s = 0;
        require(eng->bus().open_session(ai, s, "main", "local", true).ok, "open_session " + ai);
        sid[ai] = s;
        drivers::SessionConfig c;
        c.session_id = std::to_string(s);
        c.ai_name = ai;
        c.harness = drivers::Harness::Mock;
        c.binary = "/bin/mock";
        c.account = "acct-" + ai;
        c.project_dir = (dir / ai).string();
        fs::create_directories(c.project_dir);
        cwd[ai] = c.project_dir;
        require(eng->drivers().create_or_update_session(c).is_ok(), "create session " + ai);
    }

    ScriptedHost::PerAi& of(const std::string& ai) { return host.by_cwd[cwd[ai]]; }
    int spawns(const std::string& ai) { return of(ai).spawns; }
    const drivers::SessionSnapshot* snap(const std::string& ai) { return eng->drivers().session(ssid(ai)); }
    std::uint64_t open_turn(const std::string& ai) {
        const auto* s = snap(ai);
        return s ? s->open_turn : 0;
    }
    bool running(const std::string& ai) {
        const auto* s = snap(ai);
        return s && s->driver_alive;
    }
    // Everything nexus wrote to the AI's drivers, every one it had, oldest first.
    std::string to_driver(const std::string& ai) {
        std::string all;
        for (auto* l : of(ai).logs)
            for (const auto& w : l->written) all += w + "\n";
        return all;
    }

    void pump() {
        for (const auto& [ai, s] : sid) (void)eng->drivers().poll_session(std::to_string(s), 0, clock.now_ms());
        eng->pump_sync();
        (void)eng->tick_bus();
        eng->pump_sync();
    }
    void advance_ms(std::uint64_t ms) {
        clock.advance(ms);
        pump();
        pump();
    }
    void says(const std::string& ai, const drivers::proto::DriverMessage& m) {
        if (auto* h = of(ai).live) {
            (void)h;
            of(ai).logs.back()->pending.push_back(drivers::proto::encode_driver_message(m));
        }
        pump();
    }
    void done(const std::string& ai, drivers::proto::Outcome how = drivers::proto::Outcome::Ok) {
        drivers::proto::Done d;
        d.turn = open_turn(ai);
        d.outcome = how;
        says(ai, d);
    }
    void exits(const std::string& ai, int status) {
        if (auto* h = of(ai).live) h->exit_with(status);
        pump();
        pump();
    }
    void killed(const std::string& ai, int sig) {
        if (auto* h = of(ai).live) h->kill_with(sig);
        pump();
        pump();
    }
    void person_prompt(const std::string& ai, const std::string& text) {
        require(parity::submit_window_prompt(*eng, command_seq, ssid(ai), text), "window prompt accepted");
        pump();
    }

    static std::string field(const std::string& json, const char* key) {
        jl::JsonValue v;
        std::string err;
        if (!jl::parse_json(json, v, err) || !v.as_object()) return {};
        const auto& o = *v.as_object();
        const auto it = o.find(key);
        if (it == o.end()) return {};
        if (const auto* s = it->second.as_string()) return *s;
        return {};
    }
    // v1's nexus_bus_send from `from` to `to`, through the engine RPC the nexus.mcp channel serves (the stop card's
    // SURFACE note says why not tools/call yet). Returns the message id.
    std::string send(const std::string& from, const std::string& to, const std::string& body) {
        const std::string out = eng->handle_rpc(from, R"({"op":"bus.send","to":)" + jl::json_escape(to) +
                                                          R"(,"subject":"Results","body":)" + jl::json_escape(body) + "}");
        require(has(out, "\"ok\":true"), "bus.send accepted", out);
        pump();
        return field(out, "message_id");
    }
    // v1's nexus_bus_status action=delivery id=<id>, as the sender reads it.
    std::string delivery(const std::string& from, const std::string& id) {
        return field(eng->handle_rpc(from, R"({"op":"bus.status","message_id":)" + jl::json_escape(id) + "}"), "delivery");
    }
    // How many delivery attempts the bus has made in all (each costs a take and a finish commit).
    std::uint64_t attempts() { return eng->bus().snapshot().next_attempt; }
};

// A turn of the person's on `ai`, so that its driver has run; returns with that turn open.
void person_turn(Rig& g, const std::string& ai) {
    const std::string first = "the person's first prompt to " + ai;
    g.person_prompt(ai, first);
    require(g.open_turn(ai) != 0 && g.running(ai), "the person's prompt starts " + ai + "'s driver and opens a turn");
    // One driver, started in ai's launch directory, and the person's words reached it: the per-AI spawn count the
    // "no start" checks read is this AI's.
    require(g.spawns(ai) == 1 && has(g.to_driver(ai), first),
            "the person's prompt reached the one driver started in " + ai + "'s launch directory",
            "spawns " + std::to_string(g.spawns(ai)));
}

// ---- The cases, one per v1 case ------------------------------------------------------------------------------------

// v1: a driver never started since the server started is started for another AI's message, and the message opens its
// turn. supervisor.cpp:2173 (startDriver), :2605-2632 (advance); hub.cpp:1806-1821 (no hold, so not held);
// tests/server/supervisor_test.cpp:4902-4910 testPeerTalk (a peer prompt on a fresh supervisor: Prompt, then Hello,
// then Working), :4603 testBusBacklog; tests/server/bus_mail_walk.cpp ("open").
void never_started() {
    Rig g("nexus_v1parity_peer_start_a");
    g.add("ada");
    g.add("bo");
    const std::string body = "bo's results for ada (never started)";
    const std::string id = g.send("bo", "ada", body);
    check(g.spawns("ada") == 1, "never-started-starts",
          "another AI's message starts a driver that never started (supervisor.cpp:2173; testPeerTalk)",
          "spawns " + std::to_string(g.spawns("ada")));
    check(g.open_turn("ada") != 0 && count_of(g.to_driver("ada"), body) == 1, "never-started-turn",
          "the message opens ada's turn, given once (supervisor.cpp:2605-2632; testPeerTalk)",
          "turn " + std::to_string(g.open_turn("ada")));
    const std::string d = g.delivery("bo", id);
    check(d.rfind("DELIVERED", 0) == 0, "never-started-receipt",
          "the sender's receipt reads DELIVERED once it is in ada's turn (hub.cpp:2320; durable_test.cpp:2049)", d);
    check(receipt(d) && !has(d, "WAKE FAILED"), "never-started-no-wake-failed",
          "a start that works is no failed wake (hub.cpp:2343-2345 only after busWakeFailed)", d);
}

// v1: a driver that finished its turn and then exited is started again for the next message.
// tests/server/supervisor_test.cpp:457-462 testFailedStarts ("A driver that finished a turn and then exits is not a
// failed start"; the next prompt starts it again); supervisor.cpp:1893-1896 (not counted: finished_).
void exited_idle() {
    Rig g("nexus_v1parity_peer_start_b");
    g.add("ada");
    g.add("bo");
    person_turn(g, "ada");
    g.done("ada");
    g.exits("ada", 0);
    require(!g.running("ada"), "ada's driver has exited idle");
    require(g.spawns("ada") == 1, "one driver started before the message", "spawns " + std::to_string(g.spawns("ada")));
    const std::string body = "bo's results for ada (exited idle)";
    const std::string id = g.send("bo", "ada", body);
    check(g.spawns("ada") == 2, "exited-idle-starts",
          "another AI's message starts a driver that exited idle (supervisor.cpp:2173; testFailedStarts)",
          "spawns " + std::to_string(g.spawns("ada")));
    check(g.open_turn("ada") != 0 && count_of(g.to_driver("ada"), body) == 1, "exited-idle-turn",
          "the message opens ada's turn, given once", "turn " + std::to_string(g.open_turn("ada")));
    check(g.delivery("bo", id).rfind("DELIVERED", 0) == 0, "exited-idle-receipt",
          "the sender's receipt reads DELIVERED (hub.cpp:2320)", g.delivery("bo", id));
}

// v1: a driver that crashed in a turn is started again for another AI's message at once: startDriver's gate has no
// crash or backoff term (supervisor.cpp:2173); the crash is one failed start of three (:1893-1896), not a hold.
void crashed() {
    Rig g("nexus_v1parity_peer_start_c");
    g.add("ada");
    g.add("bo");
    person_turn(g, "ada");
    g.killed("ada", 9);
    require(!g.running("ada"), "ada's driver was killed in its turn");
    require(g.spawns("ada") == 1, "one driver started before the message", "spawns " + std::to_string(g.spawns("ada")));
    const std::string body = "bo's results for ada (crashed)";
    const std::string id = g.send("bo", "ada", body);
    check(g.spawns("ada") == 2, "crashed-starts",
          "another AI's message starts a driver that crashed, with no wait (supervisor.cpp:2173, 1893-1896)",
          "spawns " + std::to_string(g.spawns("ada")));
    // Whatever v1 gives first (its own owed recovery may come first), the message reaches the fresh driver, once.
    for (int i = 0; i < 4 && count_of(g.to_driver("ada"), body) == 0; ++i) {
        if (g.open_turn("ada") != 0) g.done("ada");
        g.pump();
    }
    check(count_of(g.to_driver("ada"), body) == 1, "crashed-given-once",
          "the message reaches the fresh driver, once (supervisor.cpp:2605-2632)");
    check(g.delivery("bo", id).rfind("DELIVERED", 0) == 0, "crashed-receipt",
          "the sender's receipt reads DELIVERED (hub.cpp:2320)", g.delivery("bo", id));
}

// v1: stopped by the person, the driver not running: the message is held and starts nothing; it comes once, after the
// person's own prompt, which goes first. hub.cpp:2083-2086 (holdReason STOPPED), :568, :610 (setStopped false on the
// person's prompt), :2109-2149 (deliverHeld); supervisor.cpp:885-899 (the person first); stop_rule.h:30
// (kStopHoldsPeerMail); tests/server/notes_test.cpp:3079 stopStaysStopped; tests/server/drivers_functional.cpp:1149
// busAdmission.
void stopped_not_running() {
    Rig g("nexus_v1parity_peer_start_d");
    g.add("ada");
    g.add("bo");
    person_turn(g, "ada");
    g.person_prompt("ada", "/stop");
    if (g.open_turn("ada") != 0) g.done("ada", drivers::proto::Outcome::Stopped);
    g.exits("ada", 0);
    require(!g.running("ada"), "ada is stopped and its driver is not running");
    const int before = g.spawns("ada");
    const std::string body = "bo's results for ada (stopped)";
    const std::string id = g.send("bo", "ada", body);
    for (int i = 0; i < 2; ++i) g.advance_ms(50ULL * 60'000);
    check(g.spawns("ada") == before && !has(g.to_driver("ada"), body), "stopped-no-start",
          "a stopped AI stays stopped: another AI's message starts nothing (hub.cpp:2083-2086; stopStaysStopped)",
          "spawns " + std::to_string(g.spawns("ada") - before));
    const std::string held = g.delivery("bo", id);
    check(held.rfind("QUEUED since ", 0) == 0 &&
              has(held, ": nexus holds it. STOPPED: the person stopped ada, so nexus holds every message and wake for "
                        "ada and opens no turn for it; nexus gives it to ada once the person prompts ada. There is no "
                        "need to send it again."),
          "stopped-receipt", "the receipt says it is held and why (hub.cpp:2083-2086, 2329-2330)", held);
    g.person_prompt("ada", "I am back");
    for (int i = 0; i < 4; ++i) {
        if (g.open_turn("ada") != 0) g.done("ada");
        g.advance_ms(60'000);
    }
    const std::string log = g.to_driver("ada");
    const auto person_at = log.find("I am back");
    const auto mail_at = log.find(body);
    check(person_at != std::string::npos && mail_at != std::string::npos && person_at < mail_at,
          "stopped-person-first", "the person's prompt goes first, the held message after it (supervisor.cpp:885-899)");
    check(count_of(log, body) == 1, "stopped-given-once",
          "the held message comes once (hub.cpp:2070, 2139; busAdmission's exact send log)");
}

// v1: the account signed out: held, no start, no attempt while held, and the sender told why.
// hub.cpp:2091-2095 (holdReason); supervisor.cpp:1428-1437 (a NoCredential error: the account reported signed out,
// Hub::reportSignedIn, drivers.cpp:3370); tests/store/durable_test.cpp:1977-1987 (held, its receipt, nothing given) and
// :1999, :2012 (deliverHeld gives nothing while it is signed out).
void signed_out() {
    Rig g("nexus_v1parity_peer_start_e");
    g.add("ada");
    g.add("bo");
    person_turn(g, "ada");
    drivers::proto::Error e;
    e.cause = "no login";
    e.fix = "sign in";
    e.turn = g.open_turn("ada");
    e.code = drivers::proto::ErrorCode::NoCredential;
    g.says("ada", e);
    if (g.open_turn("ada") != 0) g.done("ada", drivers::proto::Outcome::Error);
    g.exits("ada", 1);
    require(!g.running("ada"), "ada's account is signed out and its driver is not running");
    const int before = g.spawns("ada");
    const std::string body = "bo's results for ada (signed out)";
    const std::uint64_t attempts_at_send = g.attempts();
    const std::string id = g.send("bo", "ada", body);
    for (int i = 0; i < 3; ++i) g.advance_ms(5ULL * 60'000);
    // "Nothing started" and "nothing attempted" are v1's only while the message is held for this reason: a v2 that
    // never starts a driver for mail, or never tries to deliver it, must not pass them. Each needs v1's hold text.
    const std::string held = g.delivery("bo", id);
    const bool held_signed_out =
        has(held, ": nexus holds it. ada's account acct-ada is signed out; nexus gives it to ada when it is signed in.");
    check(held_signed_out && g.spawns("ada") == before && !has(g.to_driver("ada"), body), "signed-out-no-start",
          "signed out: another AI's message is held and starts nothing (hub.cpp:2091-2095; durable_test.cpp:1984)",
          "spawns " + std::to_string(g.spawns("ada") - before) + "; receipt: " + held);
    check(held_signed_out && g.attempts() == attempts_at_send, "signed-out-no-attempts",
          "a held message costs no delivery attempt while it is held (hub.cpp:2125-2130; durable_test.cpp:1999, 2012)",
          std::to_string(g.attempts() - attempts_at_send) + " attempts in 15 minutes; receipt: " + held);
    check(held.rfind("QUEUED since ", 0) == 0 && held_signed_out,
          "signed-out-receipt", "the receipt says held, signed out (hub.cpp:2093-2095, 2329-2330; durable_test.cpp:1986-1987)",
          held);
}

// v1: out of credits with a reset time ahead: held, no start and no attempt before the reset; at the reset time it is
// given without anyone sending again. hub.cpp:2101-2103 (holdReason, Drivers::busHeld = Supervisor::creditsHeld,
// drivers.cpp:1224-1227), supervisor.cpp:785-799 (the pass at the reset time); tests/store/durable_test.cpp:2014-2017
// (held, "out of credits until its reset time") and :2025-2030 (given once it can take it, each once);
// tests/server/supervisor_test.cpp:3538-3549 testCreditsHeld (a prompt of the server's not taken while held; at the
// reset time it goes on).
void credits_reset_known() {
    Rig g("nexus_v1parity_peer_start_f");
    g.add("ada");
    g.add("bo");
    person_turn(g, "ada");
    const std::uint64_t reset_s = g.clock.now_ms() / 1000 + 30 * 60;
    drivers::proto::Error e;
    e.cause = "usage limit reached";
    e.fix = "wait";
    e.turn = g.open_turn("ada");
    e.code = drivers::proto::ErrorCode::UsageLimit;
    e.resets_at = reset_s;
    g.says("ada", e);
    if (g.open_turn("ada") != 0) g.done("ada", drivers::proto::Outcome::Error);
    g.exits("ada", 0);
    const int before = g.spawns("ada");
    const std::string body = "bo's results for ada (credits, reset known)";
    const std::uint64_t attempts_at_send = g.attempts();
    const std::string id = g.send("bo", "ada", body);
    for (int i = 0; i < 4; ++i) g.advance_ms(5ULL * 60'000);  // to 20 minutes after the limit; the reset is at 30
    // As for signed out: no start and no attempt count only while the message is held for this reason.
    const std::string held = g.delivery("bo", id);
    const bool held_credits = has(held, ": nexus holds it. ada's account is out of credits until its reset time, or its "
                                        "provider asked it to wait after a rate limit; nexus gives it to ada then.");
    check(held_credits && g.spawns("ada") == before && !has(g.to_driver("ada"), body), "credits-reset-no-start",
          "out of credits until a reset time ahead: held, and nothing starts before it (hub.cpp:2101-2103; "
          "testCreditsHeld)", "spawns " + std::to_string(g.spawns("ada") - before) + "; receipt: " + held);
    check(held_credits && g.attempts() == attempts_at_send, "credits-reset-no-attempts",
          "and nothing is attempted before it (hub.cpp:2125-2130; durable_test.cpp:2016)",
          std::to_string(g.attempts() - attempts_at_send) + " attempts in 20 minutes; receipt: " + held);
    check(held.rfind("QUEUED since ", 0) == 0 && held_credits,
          "credits-reset-receipt", "the receipt says held, out of credits until its reset time (hub.cpp:2101-2103; "
                                   "durable_test.cpp:2017)", held);
    for (int i = 0; i < 6 && count_of(g.to_driver("ada"), body) == 0; ++i) {
        if (g.open_turn("ada") != 0) g.done("ada");
        g.advance_ms(3ULL * 60'000);  // past the reset time by the third
    }
    check(g.spawns("ada") > before && count_of(g.to_driver("ada"), body) == 1, "credits-reset-given",
          "once the reset time passes it is given, once, with no new send (supervisor.cpp:785-799; "
          "durable_test.cpp:2027-2030)", "spawns " + std::to_string(g.spawns("ada") - before));
}

// v1: out of credits with no reset time: nothing is held; the message starts the driver, and the turn is the check.
// supervisor.cpp:821-823 and src/server/credits.h:110-112 (holds only with a time ahead);
// tests/server/supervisor_test.cpp:3550-3558 (testCreditsHeld: no reset time, nothing held, and a prompt of the server's
// sends: `none.prompt("from the bus", ..., false)` opens turn 2).
void credits_no_reset() {
    Rig g("nexus_v1parity_peer_start_g");
    g.add("ada");
    g.add("bo");
    person_turn(g, "ada");
    drivers::proto::Error e;
    e.cause = "usage limit reached";
    e.fix = "wait";
    e.turn = g.open_turn("ada");
    e.code = drivers::proto::ErrorCode::UsageLimit;
    g.says("ada", e);
    if (g.open_turn("ada") != 0) g.done("ada", drivers::proto::Outcome::Error);
    g.exits("ada", 0);
    const int before = g.spawns("ada");
    const std::string body = "bo's results for ada (credits, no reset)";
    const std::string id = g.send("bo", "ada", body);
    check(g.spawns("ada") == before + 1 && count_of(g.to_driver("ada"), body) == 1, "credits-no-reset-starts",
          "out of credits with no reset time holds nothing: the message starts the driver (credits.h:110-112; "
          "supervisor_test.cpp:3550-3558)", "spawns " + std::to_string(g.spawns("ada") - before));
    const std::string d = g.delivery("bo", id);
    check(receipt(d) && !has(d, "nexus holds it") && !has(d, "WAKE FAILED"), "credits-no-reset-receipt",
          "the receipt says neither held nor a failed wake (hub.cpp:2264-2349)", d);
}

// v1: a driver that ends before it finishes a turn is a failed start; nexus tries again at once, three in a row, then
// stops starting it and tries nothing more, however long; the message stays and its receipt says WAKE FAILED. The next
// message from another AI tries again from a count of 0, and both messages then go, oldest first, each once.
// supervisor.cpp:1893-1896, 1916-1929 (held after 3), :927-932 (any prompt lifts it); supervisor.h:88;
// drivers.cpp:2369-2378 and hub.cpp:2252-2262, 2343-2345 (WAKE FAILED); tests/server/supervisor_test.cpp:431-450
// testFailedStarts (three tries, held, still waiting, a tick does nothing, the next prompt tries again from 0) and
// tests/store/durable_test.cpp:2043-2046 (the WAKE FAILED text). No v1 test pins the next prompt being another AI's.
void failed_starts() {
    Rig g("nexus_v1parity_peer_start_h");
    g.add("ada");
    g.add("bo");
    g.of("ada").fail_starts = 1;
    g.of("ada").fail_status = 2;
    const std::string first = "bo's first message (failed starts)";
    const std::string id = g.send("bo", "ada", first);
    for (int i = 0; i < 4; ++i) g.pump();
    check(g.spawns("ada") == 3, "failed-starts-three",
          "three starts in a row, at once (supervisor.cpp:1893-1896, 1916; testFailedStarts)",
          "spawns " + std::to_string(g.spawns("ada")));
    for (int i = 0; i < 3; ++i) g.advance_ms(20ULL * 60'000);
    check(g.spawns("ada") == 3, "failed-starts-held",
          "then no more starts, however long (supervisor.cpp:1916-1927; testFailedStarts: a tick at +100 s is empty)",
          "spawns " + std::to_string(g.spawns("ada")));
    const std::string d = g.delivery("bo", id);
    check(d.rfind("QUEUED", 0) == 0 && has(d, " WAKE FAILED ") && has(d, "ada's driver could not be started for it"),
          "failed-starts-receipt",
          "the message is kept, not delivered and not dropped, and its receipt says so: QUEUED ... WAKE FAILED ...: ada's "
          "driver could not be started for it (hub.cpp:2332, 2343-2345; durable_test.cpp:2043-2046)", d);
    // The cause is fixed; the next message from another AI tries again from a count of 0.
    g.of("ada").fail_starts = 0;
    const std::string second = "bo's second message (failed starts)";
    (void)g.send("bo", "ada", second);
    for (int i = 0; i < 6 && count_of(g.to_driver("ada"), second) == 0; ++i) {
        if (g.open_turn("ada") != 0) g.done("ada");
        g.pump();
    }
    check(g.spawns("ada") == 4, "failed-starts-next-prompt",
          "the next prompt, another AI's, starts it again (supervisor.cpp:927-932; testFailedStarts for the person's)",
          "spawns " + std::to_string(g.spawns("ada")));
    const std::string log = g.to_driver("ada");
    check(count_of(log, first) == 1 && count_of(log, second) == 1 && log.find(first) < log.find(second),
          "failed-starts-both-once", "both messages go, oldest first, each once (supervisor.cpp:2605-2632)");
}

// v1: off duty, the driver not running: held, no start; back on duty, it starts and the message is given.
// hub.cpp:2088-2090 (holdReason), supervisor.cpp:853-856 (deliverable skips bus prompts while off);
// tests/store/durable_test.cpp:2177 test_ledger (2249-2255).
void off_duty() {
    Rig g("nexus_v1parity_peer_start_i");
    g.add("ada");
    g.add("bo");
    require(g.eng->bus().set_duty("ada", bus::Duty::Off).ok, "ada goes off duty");
    const std::string body = "bo's results for ada (off duty)";
    const std::string id = g.send("bo", "ada", body);
    for (int i = 0; i < 3; ++i) g.advance_ms(10ULL * 60'000);
    check(g.spawns("ada") == 0 && !has(g.to_driver("ada"), body), "off-duty-no-start",
          "off duty: another AI's message starts nothing (hub.cpp:2088-2090)",
          "spawns " + std::to_string(g.spawns("ada")));
    const std::string held = g.delivery("bo", id);
    check(held.rfind("QUEUED since ", 0) == 0 && has(held, "; nexus gives it to ada when ada is back on duty."),
          "off-duty-receipt", "the receipt says held until ada is back on duty (hub.cpp:2088-2090)", held);
    require(g.eng->bus().set_duty("ada", bus::Duty::On).ok, "ada is back on duty");
    for (int i = 0; i < 4 && count_of(g.to_driver("ada"), body) == 0; ++i) g.advance_ms(60'000);
    check(g.spawns("ada") == 1 && count_of(g.to_driver("ada"), body) == 1, "off-duty-back",
          "back on duty, the message starts the driver and is given once (hub.cpp:2109-2149)",
          "spawns " + std::to_string(g.spawns("ada")));
}

}  // namespace

int main() {
    v1p::card("v1_parity_peer_start_test");
    v1p::expected_fail(kExpectedFail);
    // Each case's Rig is torn down when its function returns, so finish() below runs after every teardown.
    never_started();
    exited_idle();
    crashed();
    stopped_not_running();
    signed_out();
    credits_reset_known();
    credits_no_reset();
    failed_starts();
    off_duty();
    std::printf("v1_parity_peer_start_test: 1 v1 case not driven (see the header)\n");
    return v1p::finish();
}
