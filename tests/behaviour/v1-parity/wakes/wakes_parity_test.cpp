// v1 parity, roadmap row 2.7 (t-sp-wakes): wakes as in v1.0.80, driven on v2's engine (its real DriverSessionManager
// and BusEngine, wired as the server wires them) and checked against v1's behaviour.
//
// Each case below is one of v1.0.80's own test cases, named by its file and line at the tag v1.0.80, and states the
// behaviour that case asserts. The expectations are behaviour (did a turn open, what went to the driver, in what
// order, with which flags), not recorded text: where a case names a prompt, it is the prompt the test itself gave.
//
//   Driver wakes (the harness's own work ending with no turn open; v1 src/server/supervisor.cpp:1475-1498, wakeable
//   at :1933-1939, tick at :1962-1975, the send at :2383-2445; docs/driver-protocol.md "Waking the AI"):
//     a wake while idle opens a turn of its own, Send{wake:true} with the wake's prompt and nothing in the transcript;
//     one that crosses a send (a turn open) is dropped, the driver gives that turn what it held; while the credits
//     are held (a usage limit with a reset time, a stated wait) it is kept and goes as that same wake once the hold
//     ends, unless a turn of the person's takes it first; while the person has the AI stopped, or its account is
//     signed out, it is dropped, and the person's stop cancels one kept.
//   Timed messages (v1 src/server/drivers.cpp:3684-3804 serveWakes, src/sync/hub.cpp:1883-1917 deliverNote and
//   :2077-2107 holdReason, src/sync/notes.cpp:303-321, :403): never into an open turn; at the turn's end one turn;
//   a timer's missed times are one delivery; overdue one-shots come together in one turn; held while the AI's
//   credits are held or its account signed out, and given once after; a wake for another AI starts that AI's driver.
//   The turn a timed message opens is the bus's: Send{peer:true, wake:false} (supervisor.cpp:1763-1772 bus() ->
//   prompt(..., peer=true); :2386-2391 peerTurn_; :2440 send.peer).
//
// Not here, already driven elsewhere: a timed message to a stopped AI held and the AI's own cancelled (v1_parity_stop,
// rows peer-wake-held and stop-cancels-own-wake); an overdue message's text (v1_parity_row_24); a self-wake back to its
// own session (v1_parity_row_29); timer refusals, keys and cadence at the bus (v1_parity_timers).
//
// Cases v2 fails today are listed in kExpectedFail with the reason; the suite carries v1-parity-expected-fail and its
// passing count is in ../expected-fail.tsv. A case that passes and is in kExpectedFail is said, so the list is trimmed.
//
// No real time, sockets, network or processes: a ManualClock, an in-memory scripted ProcessHost, a state directory of
// this process's own under the working directory. One engine serves every case; each case's AIs are its own.

#include "../window_prompt.h"
#include "app/drivers/process.h"
#include "app/drivers/protocol.h"

#include "../common/parity_line.h"
#include "../common/work_dir.h"

#include <cstdio>
#include <cstdlib>
#include <deque>
#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <variant>
#include <vector>

namespace {

namespace fs = std::filesystem;
using namespace nexus::app;
namespace proto = nexus::app::drivers::proto;

// ---- Cases and checks ------------------------------------------------------------------------------------------------

// The cases v2 fails today, each with why (file and line in v2, and the audit finding when there is one).
const std::map<std::string, std::string> kExpectedFail = {
    {"wake-in-open-turn-dropped",
     "a wake that comes while a turn is open is queued behind it and opens a turn of its own after it "
     "(app/drivers/sessions.cpp:2442-2445; app/drivers/tests/drivers_test.cpp:4811 asserts it)"},
    {"child-end-wakes-idle-ai",
     "ChildAgents{wakeRequired} only sets wake_pending; nothing sends the wake (sessions.cpp:2300-2302; audit "
     "02-drivers F-H9)"},
    {"stopped-wake-opens-nothing",
     "the proto::Wake handler opens a turn with no stop check (sessions.cpp:2431-2440; open_turn_internal checks "
     "none either; audit 02-drivers F-M2)"},
    {"throttled-person-turn-takes-wake",
     "the person's prompt is queued behind the held wake (sessions.cpp:1682-1696) and the drain stops at the wake "
     "while the wait holds (sessions.cpp:1566-1570)"},
    {"signed-out-wake-dropped",
     "a wake while signed out is queued with wake_pending, and resume_after_sign_in opens a turn for it "
     "(sessions.cpp:2442-2445, 2159-2173)"},
    {"usage-limit-wake-one-turn-at-reset",
     "at the reset, check_session_credit_reset opens a wake turn of its own words (sessions.cpp:2794-2798) and the "
     "wake's prompt waits in the queue for a second turn"},
    {"wake-for-another-starts-its-driver",
     "the bus sink answers FailedStart when the driver is not running and never starts it (app/engine/engine.cpp:90-94; "
     "audit 02-drivers, a peer message cannot start a driver)"},
};

struct CaseResult {
    std::string source;
    int checks = 0;
    int failed = 0;
};

std::map<std::string, CaseResult> g_cases;
std::vector<std::string> g_order;
std::string g_case;
int g_tag = 0;  // the case's number, in its AIs' names
int g_checks = 0;
int g_failed = 0;

void begin(const std::string& name, const std::string& source) {
    ++g_tag;
    g_case = name;
    g_order.push_back(name);
    g_cases[name].source = source;
}

// The rig's own steps (the engine opens, an AI and its session are made, a prompt is taken, a wake is set): not v1's
// behaviour, so not counted. One that fails means the rig is broken, not that v2 differs: exit 2 at once, with no
// PARITY line, so a broken rig can never be offset by a behaviour check that newly passes.
[[noreturn]] void rig_broken(const std::string& what) {
    std::fprintf(stderr, "RIG BROKEN [%s] %s\n", g_case.c_str(), what.c_str());
    std::fflush(stderr);
    std::exit(2);
}

void require(bool ok, const std::string& what) {
    if (!ok) rig_broken(what);
}

// One of v1's behaviours, counted.
void check(bool ok, const std::string& what) {
    ++g_checks;
    ++g_cases[g_case].checks;
    if (!ok) {
        ++g_failed;
        ++g_cases[g_case].failed;
        std::fprintf(stderr, "FAIL [%s] %s\n", g_case.c_str(), what.c_str());
    }
}

bool has(const std::string& hay, const std::string& needle) { return hay.find(needle) != std::string::npos; }

std::size_t count(const std::string& hay, const std::string& needle) {
    std::size_t n = 0;
    for (std::size_t at = hay.find(needle); at != std::string::npos; at = hay.find(needle, at + needle.size())) ++n;
    return n;
}

// ---- A scripted driver host: what nexus wrote to each driver kept, what the driver says queued by the test ----------

struct DriverLog {
    std::vector<std::string> written;
    std::deque<std::string> pending;
};

class ScriptedHandle : public drivers::ProcessHandle {
public:
    ScriptedHandle(std::int64_t pid, DriverLog& log) : pid_(pid), log_(log) {}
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
        return drivers::ProcessExit{exited_, exited_ ? std::optional<int>(0) : std::nullopt, {}};
    }
    drivers::Status terminate(bool) override {
        exited_ = true;
        return drivers::Status::ok();
    }
    std::int64_t pid() const override { return pid_; }

private:
    std::int64_t pid_;
    DriverLog& log_;
    bool exited_ = false;
};

class ScriptedHost : public drivers::ProcessHost {
public:
    drivers::Status spawn(const drivers::HarnessLaunchSpec& spec, const std::vector<int>&,
                          std::unique_ptr<drivers::ProcessHandle>& out) override {
        all.emplace_back();
        DriverLog* log = &all.back();
        by_cwd[spec.cwd].push_back(log);
        out = std::make_unique<ScriptedHandle>(3000 + static_cast<std::int64_t>(all.size()), *log);
        return drivers::Status::ok();
    }
    std::deque<DriverLog> all;
    std::map<std::string, std::vector<DriverLog*>> by_cwd;
};

// ---- v2's engine, as the server runs it ------------------------------------------------------------------------------

struct Rig {
    fs::path dir;
    bus::ManualClock clock{1'796'140'800'000ULL};  // 2026-12-01T16:00:00Z, synthetic
    ScriptedHost host;
    std::uint64_t command_seq = 0;
    std::unique_ptr<engine::UnifiedServerEngine> eng;
    std::map<std::string, std::uint64_t> sid;      // AI -> its bus session
    std::map<std::string, std::uint64_t> last_turn;

    explicit Rig(const std::string& name) : dir(nexus::v1_parity::v1_parity_work_dir("wakes-" + name)) {
        std::error_code ec;
        fs::remove_all(dir, ec);
        fs::create_directories(dir, ec);
        engine::EngineConfig cfg;
        cfg.state_dir = (dir / "state").string();
        cfg.server_guid = "0193a6f2-4c1e-7d3b-9a52-0000000057a7";  // synthetic
        cfg.game_dir = NEXUS_PARITY_SCRIPTS_ROOT;
        cfg.allow_window_prompt = [](const std::string&, const std::string&) { return true; };
        cfg.clock_override = &clock;
        cfg.driver_process_host_override = &host;
        cfg.day1_bridge_nova_clis = false;  // never a host nova-* binary
        eng = std::make_unique<engine::UnifiedServerEngine>(cfg);
        require(eng->open(false).ok(), "engine opens");
    }
    ~Rig() {
        if (eng) eng->close();
        std::error_code ec;
        fs::remove_all(dir, ec);
    }
    std::string ssid(const std::string& ai) { return std::to_string(sid[ai]); }

    // An AI with one session tab, its driver started (or not: a driver that is not running, as after a server start).
    void add(const std::string& ai, bool start = true) {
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
        c.project_dir = (dir / ai).string();
        fs::create_directories(c.project_dir);
        require(eng->drivers().create_or_update_session(c).is_ok(), "create session " + ai);
        if (start) require(eng->drivers().start_driver(c.session_id).is_ok(), "start driver " + ai);
    }
    const drivers::SessionSnapshot* snap(const std::string& ai) { return eng->drivers().session(ssid(ai)); }
    std::uint64_t open_turn(const std::string& ai) {
        const auto* s = snap(ai);
        const std::uint64_t t = s ? s->open_turn : 0;
        if (t) last_turn[ai] = t;
        return t;
    }
    // Every driver this AI has had, oldest first: a driver is launched in its AI's project directory.
    std::vector<DriverLog*> logs(const std::string& ai) {
        const std::string mine = (dir / ai).string();
        std::vector<DriverLog*> out;
        for (const auto& [where, ls] : host.by_cwd)
            if (where == mine || (where.size() > ai.size() && where.compare(where.size() - ai.size() - 1, std::string::npos, "/" + ai) == 0))
                for (auto* l : ls) out.push_back(l);
        return out;
    }
    std::string to_driver(const std::string& ai) {
        std::string all;
        for (auto* l : logs(ai))
            for (const auto& line : l->written) all += line + "\n";
        return all;
    }
    // Every turn nexus opened on the AI's drivers, in order.
    std::vector<proto::Send> sends(const std::string& ai) {
        std::vector<proto::Send> out;
        for (auto* l : logs(ai))
            for (const auto& line : l->written) {
                proto::ServerMessage m;
                if (!proto::decode_server_message(line, m).is_ok()) continue;
                if (const auto* s = std::get_if<proto::Send>(&m)) out.push_back(*s);
            }
        return out;
    }
    void pump() {
        for (const auto& [ai, s] : sid) (void)eng->drivers().poll_session(std::to_string(s), 0, clock.now_ms());
        eng->pump_sync();
        (void)eng->tick_bus();
        // The bus learns a driver's turn state only from the engine's driver polling, which visits at most
        // kSessionsPerTick sessions and stops at a 2 ms budget of real time (app/engine/driver_polling.h). On a loaded
        // runner one tick may not reach every AI: tick again until a slice visits the rest within its budget.
        for (std::size_t k = 0; k < sid.size(); ++k) {
            const engine::DriverPollSlice slice = eng->last_driver_poll_slice();
            if (!slice.time_budget_reached && slice.visited < engine::DriverPolling::kSessionsPerTick) break;
            (void)eng->tick_bus();
        }
        eng->pump_sync();
    }
    // One pump reads what every driver said, then the bus fires what is due and gives what it can: enough for one
    // step. Each pump writes the bus's store, so the suite takes no more than it needs (a CI job has two minutes).
    void settle(int pumps = 1) {
        for (int i = 0; i < pumps; ++i) pump();
    }
    void says(const std::string& ai, const proto::DriverMessage& m) {
        const auto ls = logs(ai);
        if (!ls.empty()) ls.back()->pending.push_back(proto::encode_driver_message(m));
        settle();
    }
    void done(const std::string& ai, proto::Outcome how = proto::Outcome::Ok) {
        proto::Done d;
        d.turn = open_turn(ai) ? open_turn(ai) : last_turn[ai];
        d.outcome = how;
        says(ai, d);
    }
    void error(const std::string& ai, proto::ErrorCode code, std::optional<std::uint64_t> resets_at_s = {}) {
        proto::Error e;
        e.cause = "scripted";
        e.code = code;
        e.turn = open_turn(ai) ? open_turn(ai) : last_turn[ai];
        e.resets_at = resets_at_s;
        says(ai, e);
    }
    void children(const std::string& ai, std::uint32_t n, bool wake_required = false) {
        proto::ChildAgents c;
        c.count = n;
        for (std::uint32_t i = 0; i < n; ++i) c.labels.push_back("worker");
        c.wake_required = wake_required;
        says(ai, c);
    }
    void wake(const std::string& ai, const std::string& prompt) { says(ai, proto::Wake{prompt}); }
    void person(const std::string& ai, const std::string& text) {
        require(parity::submit_window_prompt(*eng, command_seq, ssid(ai), text), "window prompt accepted: " + text);
        settle();
    }
    std::string schedule(const std::string& author, const std::string& to, const std::string& in,
                         const std::string& body, const std::string& every = {}, const std::string& key = {}) {
        bus::ScheduleRequest r;
        r.from_session = sid[author];
        r.author_ai = author;
        r.to = to;
        r.subject = "Timed";
        r.body = body;
        r.in = in;
        r.every = every;
        r.key = key;
        const auto rc = eng->bus().schedule(r);
        require(rc.status.ok, "scheduled " + body + ": " + rc.status.message);
        settle();
        return rc.id;
    }
    // Time passing: a second pump gives what the first released (a hold that ended, a retry that is due).
    void advance_minutes(std::uint64_t m) {
        clock.advance(m * 60'000ULL);
        settle(2);
    }
    void advance_ms(std::uint64_t ms) {
        clock.advance(ms);
        settle(2);
    }
    std::uint64_t now_s() const { return clock.now_ms() / 1000ULL; }
};

// One engine for every case (an engine's open is most of a case's time): each case has AIs of its own, named with the
// case's number, and reads only what their drivers were given.
Rig* g_rig = nullptr;
Rig& rig() { return *g_rig; }
std::string named(const char* ai) { return std::string(ai) + std::to_string(g_tag); }

// One AI with its first turn done and nothing open: the state every driver-wake case starts from.
void first_turn_done(Rig& g, const std::string& ai) {
    g.person(ai, "first");
    require(g.open_turn(ai) != 0, ai + "'s first turn opens");
    g.done(ai);
    require(g.open_turn(ai) == 0, ai + "'s first turn ends");
}

// ---- Driver wakes ----------------------------------------------------------------------------------------------------

// v1 tests/server/supervisor_test.cpp:764-769 (testWake): an idle AI's harness wakes it: Send{2, prompt, wake:true},
// nothing shown; the person's next prompt is no wake.
void idle_wake_opens_wake_turn() {
    begin("idle-wake-opens-wake-turn", "tests/server/supervisor_test.cpp:764-769");
    Rig& g = rig();
    const std::string ada = named("ada");
    g.add(ada);
    first_turn_done(g, ada);
    const std::size_t before = g.sends(ada).size();
    const std::size_t transcript = g.snap(ada)->transcript.size();
    g.wake(ada, "Sub-agents finished: hostname.");
    const auto s = g.sends(ada);
    check(s.size() == before + 1, "one turn opens for the wake");
    if (s.size() == before + 1) {
        check(s.back().wake, "the turn is the driver's wake (Send.wake)");
        check(!s.back().peer, "a wake is not peer talk");
        check(s.back().prompt == "Sub-agents finished: hostname.", "its prompt is the wake's: " + s.back().prompt);
    }
    bool shown = false;
    for (std::size_t i = transcript; i < g.snap(ada)->transcript.size(); ++i)
        shown = shown || has(g.snap(ada)->transcript[i].text, "Sub-agents finished");
    check(!shown, "nothing of the wake is in the transcript");
    g.done(ada);
    g.person(ada, "next");
    const auto after = g.sends(ada);
    check(!after.empty() && after.back().prompt == "next" && !after.back().wake, "the person's prompt is no wake");
}

// v1 tests/server/supervisor_test.cpp:756-760 (testWake): a wake while a turn is open is dropped (the driver gives that
// turn what it held); the turn ends and nothing more opens.
void wake_in_open_turn_dropped() {
    begin("wake-in-open-turn-dropped", "tests/server/supervisor_test.cpp:756-760; supervisor.cpp:1476-1478");
    Rig& g = rig();
    const std::string ada = named("ada");
    g.add(ada);
    g.person(ada, "work");
    require(g.open_turn(ada) != 0, "the person's turn opens");
    g.children(ada, 1);
    const std::size_t before = g.sends(ada).size();
    g.wake(ada, "Sub-agents finished.");
    check(g.sends(ada).size() == before, "nothing is written while the turn is open");
    g.done(ada);
    g.advance_minutes(1);
    check(g.sends(ada).size() == before && g.open_turn(ada) == 0, "no turn opens for the dropped wake");
}

// v1 drivers/claude/src/driver.ts:1716-1730 and drivers/rpc/nexus_rpc/driver.py:2199-2207 write `wake` when the AI's
// background agents finish with no turn open; tests drivers/claude/test/unit/driver.test.ts:251, busy.test.ts:42,
// drivers/rpc/test_driver.py:860, 950, 992. v2's adapters say it as ChildAgents{0, wakeRequired}: the same wake.
void child_end_wakes_idle_ai() {
    begin("child-end-wakes-idle-ai", "drivers/claude/test/unit/driver.test.ts:251; drivers/rpc/test_driver.py:860");
    Rig& g = rig();
    const std::string ada = named("ada");
    g.add(ada);
    g.person(ada, "start a background agent");
    g.children(ada, 1);
    g.done(ada);
    require(g.open_turn(ada) == 0, "the turn ends with the agent still running");
    const std::size_t before = g.sends(ada).size();
    g.children(ada, 0, /*wake_required=*/true);
    const auto s = g.sends(ada);
    check(s.size() == before + 1, "the finished agent wakes the idle AI: one turn opens");
    if (s.size() == before + 1) check(s.back().wake && !s.back().peer, "that turn is a wake");
    g.done(ada);
    g.advance_minutes(1);
    check(g.sends(ada).size() == before + 1, "one wake, one turn");
}

// v1 src/server/supervisor.cpp:1933-1936 (wakeable: never while stoppedNow), tests/server/supervisor_test.cpp:3715-3760
// (testStopDropsWakes: the person's prompt opens a turn with their words alone): a harness's wake on an AI the person
// stopped opens nothing, then or after.
void stopped_wake_opens_nothing() {
    begin("stopped-wake-opens-nothing", "src/server/supervisor.cpp:1933-1936; tests/server/supervisor_test.cpp:3715-3760");
    Rig& g = rig();
    const std::string ada = named("ada");
    g.add(ada);
    first_turn_done(g, ada);
    g.person(ada, "/stop");
    const std::size_t before = g.sends(ada).size();
    g.wake(ada, "Sub-agents finished.");
    g.advance_minutes(5);
    check(g.sends(ada).size() == before && g.open_turn(ada) == 0, "no turn opens on the stopped AI");
    g.person(ada, "back");
    const auto s = g.sends(ada);
    check(s.size() == before + 1 && s.back().prompt == "back", "the person's prompt opens the next turn");
    g.done(ada);
    g.advance_minutes(5);
    check(g.sends(ada).size() == before + 1, "the dropped wake never opens a turn after it");
    check(!has(g.to_driver(ada), "Sub-agents finished."), "the wake's words never reach the driver");
}

// The same with the wake said as v2's adapters say it (ChildAgents{0, wakeRequired}). It passes today only because v2
// sends no children's wake at all (F-H9): the fix for child-end-wakes-idle-ai must keep it passing.
void stopped_child_end_opens_nothing() {
    begin("stopped-child-end-opens-nothing", "src/server/supervisor.cpp:1933-1936; tests/server/supervisor_test.cpp:3715-3760");
    Rig& g = rig();
    const std::string ada = named("ada");
    g.add(ada);
    g.person(ada, "start a background agent");
    g.children(ada, 1);
    g.done(ada);
    g.person(ada, "/stop");
    const std::size_t before = g.sends(ada).size();
    g.children(ada, 0, /*wake_required=*/true);
    g.advance_minutes(5);
    check(g.sends(ada).size() == before && g.open_turn(ada) == 0, "no turn opens on the stopped AI");
    g.person(ada, "back");
    const auto s = g.sends(ada);
    check(s.size() == before + 1 && s.back().prompt == "back", "the person's prompt opens the next turn");
    g.done(ada);
    g.advance_minutes(5);
    check(g.sends(ada).size() == before + 1, "no wake turn follows the person's");
}

// v1 tests/server/supervisor_test.cpp:4398-4415 (testThrottleHeld, "The time passes"): a wake during a stated wait is
// kept, nothing sent a second before the wait ends; after it, the kept wake goes as the driver's wake.
void throttled_wake_kept_then_sent() {
    begin("throttled-wake-kept-then-sent", "tests/server/supervisor_test.cpp:4398-4415");
    Rig& g = rig();
    const std::string ada = named("ada");
    g.add(ada);
    g.person(ada, "go");
    const std::uint64_t until = g.now_s() + 300;
    g.error(ada, proto::ErrorCode::RateLimit, until);
    require(g.open_turn(ada) == 0, "the turn ends with the stated wait");
    const std::size_t before = g.sends(ada).size();
    g.wake(ada, "Sub-agents finished.");
    check(g.sends(ada).size() == before, "the wake is kept, nothing sent");
    g.advance_ms(299'000);
    check(g.sends(ada).size() == before, "a second short of the wait, nothing");
    g.advance_ms(1'000);
    g.advance_ms(1'000);
    const auto s = g.sends(ada);
    check(s.size() == before + 1, "after the wait, one turn: the kept wake");
    if (s.size() == before + 1)
        check(s.back().wake && s.back().prompt == "Sub-agents finished.", "it goes as the driver's wake, its words");
}

// v1 tests/server/supervisor_test.cpp:4365-4376 (testThrottleHeld): a wake kept through a stated wait; the person's own
// prompt goes, held or not, and its turn takes the kept wake (the driver gives that turn what it held).
void throttled_person_turn_takes_wake() {
    begin("throttled-person-turn-takes-wake", "tests/server/supervisor_test.cpp:4365-4376");
    Rig& g = rig();
    const std::string ada = named("ada");
    g.add(ada);
    g.person(ada, "go");
    const std::uint64_t until = g.now_s() + 300;
    g.error(ada, proto::ErrorCode::RateLimit, until);
    const std::size_t before = g.sends(ada).size();
    g.wake(ada, "Sub-agents finished.");
    g.person(ada, "try again");
    const auto s = g.sends(ada);
    check(s.size() == before + 1 && s.back().prompt == "try again" && !s.back().wake,
          "the person's prompt opens a turn during the wait");
    g.done(ada);
    g.advance_minutes(10);
    check(g.sends(ada).size() == before + 1, "the kept wake was that turn's: no wake turn after the wait");
}

// v1 tests/server/supervisor_test.cpp:3715-3760 (testStopDropsWakes): a wake kept through a hold, then the person's
// stop: past the reset nothing opens; the person's prompt opens a turn with their words alone.
void stop_cancels_held_wake() {
    begin("stop-cancels-held-wake", "tests/server/supervisor_test.cpp:3715-3760");
    Rig& g = rig();
    const std::string ada = named("ada");
    g.add(ada);
    g.person(ada, "go");
    const std::uint64_t until = g.now_s() + 300;
    g.error(ada, proto::ErrorCode::UsageLimit, until);
    g.wake(ada, "1 sub-agent finished:\n- a: done");
    g.person(ada, "/stop");
    const std::size_t before = g.sends(ada).size();
    g.advance_minutes(10);
    check(g.sends(ada).size() == before && g.open_turn(ada) == 0, "past the reset nothing opens");
    g.person(ada, "back");
    const auto s = g.sends(ada);
    check(s.size() == before + 1 && s.back().prompt == "back", "the person's prompt opens a turn, their words alone");
    g.done(ada);
    g.advance_minutes(5);
    check(g.sends(ada).size() == before + 1, "the cancelled wake never comes");
    check(!has(g.to_driver(ada), "1 sub-agent finished"), "the wake's words never reach the driver");
}

// v1 src/server/supervisor.cpp:1428-1442 (NoCredential: held, driver ended, nothing more written) and :1933-1937
// (wakeable: never while held_); src/server/supervisor.cpp:961-970 (signedIn: advance, nothing of its own): a wake
// while signed out opens nothing, and signing in opens no turn for it.
void signed_out_wake_dropped() {
    begin("signed-out-wake-dropped", "src/server/supervisor.cpp:1428-1442, 1933-1937, 961-970");
    Rig& g = rig();
    const std::string ada = named("ada");
    g.add(ada);
    g.person(ada, "go");
    g.error(ada, proto::ErrorCode::NoCredential);
    const std::size_t before = g.sends(ada).size();
    g.wake(ada, "Sub-agents finished.");
    g.advance_minutes(5);
    check(g.sends(ada).size() == before && g.open_turn(ada) == 0, "no turn opens while signed out");
    (void)g.eng->drivers().resume_after_sign_in(g.ssid(ada), g.clock.now_ms());
    g.advance_minutes(5);
    check(g.sends(ada).size() == before && g.open_turn(ada) == 0, "signing in opens no turn for the wake");
}

// v1 tests/server/supervisor_test.cpp:3396-3410 (testCreditsResetAutoWake 2): a wake during a usage limit's hold is
// kept; at the reset it goes as one turn, Send{2, the wake's prompt, wake:true}, and nothing else.
void usage_limit_wake_one_turn_at_reset() {
    begin("usage-limit-wake-one-turn-at-reset", "tests/server/supervisor_test.cpp:3396-3410");
    Rig& g = rig();
    const std::string ada = named("ada");
    g.add(ada);
    g.person(ada, "subagents running");
    const std::uint64_t reset = g.now_s() + 400;
    g.error(ada, proto::ErrorCode::UsageLimit, reset);
    const std::size_t before = g.sends(ada).size();
    g.wake(ada, "2 sub-agents finished.");
    check(g.sends(ada).size() == before, "kept, nothing sent");
    g.advance_ms(399'000);
    check(g.sends(ada).size() == before, "before the reset, nothing");
    g.advance_ms(1'000);
    g.advance_ms(1'000);
    const auto s = g.sends(ada);
    check(s.size() == before + 1, "at the reset one turn opens");
    if (s.size() >= before + 1)
        check(s[before].wake && s[before].prompt == "2 sub-agents finished.",
              "it is the kept wake, its own words: " + s[before].prompt);
    g.done(ada);
    g.advance_minutes(1);
    check(g.sends(ada).size() == before + 1, "and nothing else");
}

// ---- Timed messages --------------------------------------------------------------------------------------------------

// v1 tests/server/notes_test.cpp:1013-1033 (wakeForOneself): its time comes while the AI is in a turn: never delivered
// into it; at the turn's end, one turn, its prompt the note. The turn is the bus's (peer talk), not a driver wake.
void timer_waits_for_turn_end() {
    begin("timed-message-waits-for-turn-end", "tests/server/notes_test.cpp:1013-1033; supervisor.cpp:1763-1772, 2440");
    Rig& g = rig();
    const std::string ada = named("ada");
    g.add(ada);
    g.person(ada, "watch the profile");
    (void)g.schedule(ada, ada, "40m", "It ends at 16:40; read it.");
    g.done(ada);
    g.person(ada, "something else");
    g.advance_minutes(41);
    check(!has(g.to_driver(ada), "It ends at 16:40"), "never delivered into the open turn");
    const std::size_t before = g.sends(ada).size();
    g.done(ada);
    const auto s = g.sends(ada);
    check(s.size() == before + 1, "at the turn's end, one turn");
    check(count(g.to_driver(ada), "It ends at 16:40; read it.") == 1, "its prompt is the note, once");
    if (s.size() == before + 1) {
        check(s.back().peer, "a timed message's turn is the bus's (Send.peer)");
        check(!s.back().wake, "and not the driver's wake (Send.wake false)");
    }
    g.done(ada);
    g.advance_minutes(60);
    check(count(g.to_driver(ada), "It ends at 16:40; read it.") == 1, "never again");
}

// v1 tests/server/notes_test.cpp:2120-2150 (timerThroughTheServer): busy from before its next time to long after: never
// into the turn; at its end one delivery for the times missed, not OVERDUE, and the next on the cadence after now.
void timer_missed_times_one_delivery() {
    begin("timer-missed-times-one-delivery", "tests/server/notes_test.cpp:2120-2150");
    Rig& g = rig();
    const std::string ada = named("ada");
    g.add(ada);
    g.person(ada, "set a timer");
    (void)g.schedule(ada, ada, "", "look at the queue", "30m", "check");
    g.done(ada);
    g.advance_minutes(30);
    check(count(g.to_driver(ada), "look at the queue") == 1, "at 30m the first delivery");
    g.done(ada);
    g.advance_minutes(29);  // 59m
    g.person(ada, "a long job");
    g.advance_minutes(141);  // 200m
    check(count(g.to_driver(ada), "look at the queue") == 1, "never into the long turn");
    g.done(ada);
    check(count(g.to_driver(ada), "look at the queue") == 2, "at its end one delivery for four missed times");
    check(!has(g.to_driver(ada), "OVERDUE"), "a timer's missed times are not OVERDUE");
    g.done(ada);
    g.advance_minutes(5);  // 205m: the next is at 210m, on the cadence
    check(count(g.to_driver(ada), "look at the queue") == 2, "nothing before the next time on the cadence");
    g.advance_minutes(6);  // 211m
    check(count(g.to_driver(ada), "look at the queue") == 3, "the next on the cadence after now");
}

// v1 tests/server/notes_test.cpp:1983-2040 (overdueWakesComeTogether): wakes that came due while the AI was busy, three
// of its own and one from bo, come together in one turn at the turn's end.
void overdue_come_together() {
    begin("overdue-come-together-in-one-turn", "tests/server/notes_test.cpp:1983-2040");
    Rig& g = rig();
    const std::string ada = named("ada");
    const std::string bo = named("bo");
    g.add(ada);
    g.add(bo);
    g.person(ada, "a long job");
    (void)g.schedule(ada, ada, "5m", "first of mine");
    (void)g.schedule(ada, ada, "10m", "second of mine");
    (void)g.schedule(ada, ada, "15m", "third of mine");
    (void)g.schedule(bo, ada, "20m", "one from bo");
    g.advance_minutes(30);
    const std::size_t before = g.sends(ada).size();
    g.done(ada);
    const auto s = g.sends(ada);
    check(s.size() == before + 1, "one turn at the turn's end");
    if (s.size() == before + 1) {
        bool all = true;
        for (const char* body : {"first of mine", "second of mine", "third of mine", "one from bo"})
            all = all && has(s.back().prompt, body);
        check(all, "all four in it");
    }
    g.done(ada);
    g.advance_minutes(5);
    check(g.sends(ada).size() == before + 1, "none again");
}

// v1 tests/server/notes_test.cpp:1051-1093 (wakeSurvivesRestartAndGoesToAFriend): a wake for another AI whose driver
// is not running starts it and is delivered once (src/server/drivers.cpp:1185-1202 pending; supervisor.cpp:2605-2632).
void wake_for_another_starts_its_driver() {
    begin("wake-for-another-starts-its-driver", "tests/server/notes_test.cpp:1051-1093");
    Rig& g = rig();
    const std::string ada = named("ada");
    const std::string bo = named("bo");
    g.add(ada);
    g.add(bo, /*start=*/false);
    g.person(ada, "plan");
    (void)g.schedule(ada, bo, "1h", "Please look at the build.");
    g.done(ada);
    g.advance_minutes(30);
    check(!has(g.to_driver(bo), "Please look at the build."), "nothing before its time");
    g.advance_minutes(31);
    check(!g.logs(bo).empty(), "bo's driver is started for it");
    check(count(g.to_driver(bo), "Please look at the build.") == 1, "delivered once");
    g.done(bo);
    g.advance_minutes(60);
    check(count(g.to_driver(bo), "Please look at the build.") == 1, "and never again");
}

// v1 src/sync/hub.cpp:2101-2103 (holdReason: responder busHeld, the credits held, a stated wait included) and
// :1908 (deliverNote: held is busy, Wait); src/sync/notes.cpp:403 (overdue at 60 s late): a timed message due during a
// stated wait waits for it, then comes once, marked OVERDUE.
void timer_held_while_throttled() {
    begin("timed-message-held-while-credits-held", "src/sync/hub.cpp:1908, 2101-2103; src/sync/notes.cpp:403");
    Rig& g = rig();
    const std::string ada = named("ada");
    g.add(ada);
    g.person(ada, "go");
    (void)g.schedule(ada, ada, "10m", "after the wait");
    const std::uint64_t until = g.now_s() + 30 * 60;
    g.error(ada, proto::ErrorCode::RateLimit, until);
    g.advance_minutes(20);
    check(!has(g.to_driver(ada), "after the wait"), "held through the wait");
    g.advance_minutes(11);
    check(count(g.to_driver(ada), "after the wait") == 1, "given once after it");
    check(has(g.to_driver(ada), "OVERDUE"), "marked OVERDUE, 21 minutes late");
}

// v1 src/sync/hub.cpp:2091-2095 (holdReason: signed out) and :1834-1835 (deliverBus refuses a signed-out account): a
// timed message due while the AI's account is signed out waits, then comes once after the sign-in.
void timer_held_while_signed_out() {
    begin("timed-message-held-while-signed-out", "src/sync/hub.cpp:1834-1835, 2091-2095");
    Rig& g = rig();
    const std::string ada = named("ada");
    g.add(ada);
    g.person(ada, "go");
    (void)g.schedule(ada, ada, "10m", "after the sign-in");
    g.error(ada, proto::ErrorCode::NoCredential);
    g.advance_minutes(20);
    check(!has(g.to_driver(ada), "after the sign-in"), "held while signed out");
    (void)g.eng->drivers().resume_after_sign_in(g.ssid(ada), g.clock.now_ms());
    g.advance_minutes(1);
    g.advance_minutes(1);
    check(count(g.to_driver(ada), "after the sign-in") == 1, "given once after the sign-in");
}

}  // namespace

// Two tests of one program, so they run side by side: v1_parity_wakes (the driver's wakes, and the timed message that
// must start a driver, marked expected to fail) and v1_parity_wakes_timers (--timers: the timed messages v2 already
// gives as v1 does, in the gate).
int main(int argc, char** argv) {
    const bool timers = argc > 1 && std::string(argv[1]) == "--timers";
    const char* suite = timers ? "v1_parity_wakes_timers" : "v1_parity_wakes";
    auto shared = std::make_unique<Rig>(timers ? "timers" : "drivers");
    g_rig = shared.get();
    if (timers) {
        timer_waits_for_turn_end();
        timer_missed_times_one_delivery();
        overdue_come_together();
        timer_held_while_throttled();
        timer_held_while_signed_out();
    } else {
        idle_wake_opens_wake_turn();
        wake_in_open_turn_dropped();
        child_end_wakes_idle_ai();
        stopped_wake_opens_nothing();
        stopped_child_end_opens_nothing();
        throttled_wake_kept_then_sent();
        throttled_person_turn_takes_wake();
        stop_cancels_held_wake();
        signed_out_wake_dropped();
        usage_limit_wake_one_turn_at_reset();
        wake_for_another_starts_its_driver();
    }

    int unexpected = 0;
    for (const auto& name : g_order) {
        const CaseResult& r = g_cases[name];
        const auto xf = kExpectedFail.find(name);
        if (r.failed == 0) {
            std::printf("CASE %s PASS (%d checks; v1 %s)%s\n", name.c_str(), r.checks, r.source.c_str(),
                        xf != kExpectedFail.end() ? " -- listed as expected to fail: take it off kExpectedFail" : "");
        } else {
            std::printf("CASE %s FAIL (%d of %d checks; v1 %s)%s%s\n", name.c_str(), r.failed, r.checks,
                        r.source.c_str(), xf != kExpectedFail.end() ? " expected: " : " NOT EXPECTED",
                        xf != kExpectedFail.end() ? xf->second.c_str() : "");
            if (xf == kExpectedFail.end()) ++unexpected;
        }
    }
    for (const auto& [name, why] : kExpectedFail)
        if (!timers && !g_cases.count(name)) {
            std::printf("kExpectedFail names no case: %s\n", name.c_str());
            ++unexpected;
        }
    std::printf("%s: %zu cases, %d checks, %d failed, %d failing cases not listed\n", suite, g_order.size(), g_checks,
                g_failed, unexpected);
    // The engine closes before the PARITY line: a teardown that fails ends the run without one.
    g_rig = nullptr;
    shared.reset();
    if (unexpected > 0) {
        // A case that fails and is not listed, or a listed name with no case: no PARITY line, exit 2, so the inverse
        // step names this test instead of counting it.
        std::fprintf(stderr, "%s: %d failing case(s) not in kExpectedFail, or names in it with no case\n", suite,
                     unexpected);
        return 2;
    }
    parity_line(suite, g_checks - g_failed, g_failed);
    return g_failed == 0 ? 0 : 1;
}
