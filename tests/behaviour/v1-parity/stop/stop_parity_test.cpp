// v1 parity, card `stop`: /stop and stay-stopped, driven on v2's engine and compared with v1's expected behaviour.
//
// The expected outputs are data, not code: tests/fixtures/v1-parity/stop/cases.tsv (exact text, with placeholders)
// and behaviour.tsv (observable effects), each row citing the v1 source (main 01058c7a) it comes from. This file only
// drives the scenarios v1's own tests drive (tests/server/notes_test.cpp stopStaysStopped, stopKeepsLiveWorkBlue,
// stopDropsGivenBackSteers, selfWakeFromTheStoppedTurnIsCancelled; tests/store/durable_test.cpp:1125-1139) and checks
// each fixture row by its id. Every row marked driven=yes must be checked here, or the test fails.
//
// No real time, sockets, network or processes: a ManualClock, an in-memory scripted ProcessHost, a temp state dir.
// The bus tools nexus_bus_send / nexus_bus_status are, on v2 today, bridged to the host's nova-bus binary
// (app/broker/ssh_github.cpp handle_nova_bridge), which a unit test must never run; so V2Surface reaches v2's own
// bus through the engine RPC entry the nexus.mcp channel serves (UnifiedServerEngine::handle_rpc, ops bus.send and
// bus.status). When the port gives nexus_bus_status its native who <name> / delivery <id> (v1's surface), switch the
// three V2Surface functions marked SURFACE to tools/call; nothing else changes.

#include "../window_prompt.h"
#include "../common/v1_check.h"
#include "app/drivers/child_process.h"
#include "app/drivers/protocol.h"
#include "app/starlark/json_lite.h"

#include <algorithm>
#include <cstdio>
#include <deque>
#include <filesystem>
#include "../common/work_dir.h"
#include <fstream>
#include <map>
#include <memory>
#include <regex>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#ifndef NEXUS_V1_PARITY_STOP_FIXTURE_DIR
#define NEXUS_V1_PARITY_STOP_FIXTURE_DIR "tests/fixtures/v1-parity/stop"
#endif

namespace {

namespace fs = std::filesystem;
namespace jl = nexus::starlark::detail;
using namespace nexus::app;

// Every fixture row is a case of its own (its id); a check outside a row belongs to the card.
// The rows v2 fails today, each with why. v1p::finish() fails a failing row not listed here, and an entry that
// matches no row.
const std::map<std::string, std::string> kExpectedFail = {
    {"delivery-given-while-stopped",
     "the receipt for a message given to the driver for the next turn, then the AI stopped: v1 says given to ada's "
     "driver (src/sync/hub.cpp:2314-2318); v2 says nexus holds it. Roadmap 2.9 (t-v2-stay-stopped)."},
};

// ---- The fixture --------------------------------------------------------------------------------------------------

struct Row {
    std::string id, driven, match, expected, source;
};

std::map<std::string, Row> g_cases;      // cases.tsv: text outputs
std::map<std::string, Row> g_behaviour;  // behaviour.tsv: observable effects
std::set<std::string> g_checked;

std::vector<std::string> split(const std::string& s, char sep) {
    std::vector<std::string> out;
    std::string cur;
    for (char c : s) {
        if (c == sep) { out.push_back(cur); cur.clear(); } else cur.push_back(c);
    }
    out.push_back(cur);
    return out;
}

std::string unescape(const std::string& s) {
    std::string out;
    for (std::size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '\\' && i + 1 < s.size() && (s[i + 1] == 't' || s[i + 1] == 'n' || s[i + 1] == '\\')) {
            out.push_back(s[i + 1] == 't' ? '\t' : s[i + 1] == 'n' ? '\n' : '\\');
            ++i;
        } else {
            out.push_back(s[i]);
        }
    }
    return out;
}

bool load(const std::string& file, std::map<std::string, Row>& into, bool text) {
    std::ifstream in(std::string(NEXUS_V1_PARITY_STOP_FIXTURE_DIR) + "/" + file);
    if (!in) return false;
    std::string line;
    bool header = true;
    while (std::getline(in, line)) {
        if (line.empty() || line[0] == '#') continue;
        if (header) { header = false; continue; }
        const auto f = split(line, '\t');
        Row r;
        if (text) {
            if (f.size() != 8) return false;  // id driven surface caller input match expected source
            r = Row{f[0], f[1], f[5], unescape(f[6]), f[7]};
        } else {
            if (f.size() != 5) return false;  // id driven input expected source
            r = Row{f[0], f[1], "", f[3], f[4]};
        }
        into[r.id] = r;
    }
    return !into.empty();
}

// The placeholders README.md defines, as regular expressions; everything else in `expected` is literal.
std::string pattern(const std::string& expected) {
    static const std::string utc = "[0-9]{4}-[0-9]{2}-[0-9]{2}T[0-9]{2}:[0-9]{2}:[0-9]{2}Z";
    static const std::map<std::string, std::string> holes = {
        {"UTC", utc},
        {"SENT", "(?:it was sent|" + utc + ")"},
        {"AT", "(?:at " + utc + "|at a time not known \\(before the server last started\\))"},
        {"ANY", "[^\\t\\n]*"},
        {"N", "[0-9]+"},
        {"SINCE", "(?: since " + utc + ")?"},
        {"FOR", "(?:\\tfor [0-9]+s)?"},
        {"STATE", "(?:idle|working)"},
    };
    std::string out;
    for (std::size_t i = 0; i < expected.size(); ++i) {
        const char c = expected[i];
        if (c == '{') {
            const auto end = expected.find('}', i);
            if (end != std::string::npos) {
                if (const auto h = holes.find(expected.substr(i + 1, end - i - 1)); h != holes.end()) {
                    out += h->second;
                    i = end;
                    continue;
                }
            }
        }
        if (c == '\t') { out += "\\t"; continue; }
        if (c == '\n') { out += "\\n"; continue; }
        if (std::string_view("\\^$.|?*+()[]{}").find(c) != std::string_view::npos) out.push_back('\\');
        out.push_back(c);
    }
    return out;
}

// Checks one cases.tsv row against what v2 gave.
void expect(const std::string& id, const std::string& got) {
    g_checked.insert(id);
    const auto it = g_cases.find(id);
    SETUP(it != g_cases.end(), "cases.tsv has no row " + id);
    const Row& r = it->second;
    const std::regex re(pattern(r.expected));
    bool ok = false;
    if (r.match == "line") {
        for (const auto& line : split(got, '\n')) ok = ok || std::regex_match(line, re);
    } else if (r.match == "contains") {
        ok = std::regex_search(got, re);
    } else if (r.match == "absent") {
        ok = !std::regex_search(got, re);
    }
    v1p::Case c(id);
    CHECK_V1(ok, r.match + " `" + r.expected + "` (v1: " + r.source + ")\n  v2 gave: `" + got + "`");
}

// Checks one behaviour.tsv row.
void behave(const std::string& id, bool ok, const std::string& detail = {}) {
    g_checked.insert(id);
    const auto it = g_behaviour.find(id);
    SETUP(it != g_behaviour.end(), "behaviour.tsv has no row " + id);
    v1p::Case c(id);
    CHECK_V1(ok, it->second.expected + " (v1: " + it->second.source + ")" +
                  (detail.empty() ? "" : "\n  v2: " + detail));
}

// ---- A scripted driver host: one handle per AI, what nexus wrote to it kept, what it says queued by the test ------

// Keep the transcripts alive in the scripted host after an engine restart destroys its handles.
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
    drivers::ProcessExit poll_exit() override { return drivers::ProcessExit{exited_, exited_ ? std::optional<int>(0) : std::nullopt, {}}; }
    drivers::Status terminate(bool) override { exited_ = true; return drivers::Status::ok(); }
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
        last = &all.back();
        by_cwd[spec.cwd] = last;
        auto h = std::make_unique<ScriptedHandle>(2000 + static_cast<std::int64_t>(all.size()), *last);
        last_cwd = spec.cwd;
        out = std::move(h);
        return drivers::Status::ok();
    }
    std::deque<DriverLog> all;
    std::map<std::string, DriverLog*> by_cwd;
    DriverLog* last = nullptr;
    std::string last_cwd;
};

// ---- v2's surface, in one place --------------------------------------------------------------------------------------

struct Rig {
    fs::path dir;
    bus::ManualClock clock{1'796'140'800'000ULL};  // 2026-12-01T16:00:00Z, synthetic
    ScriptedHost host;
    std::uint64_t command_seq = 0;
    std::unique_ptr<engine::UnifiedServerEngine> eng;
    std::map<std::string, std::uint64_t> sid;           // AI -> its bus session
    std::map<std::string, DriverLog*> driver;      // AI -> its driver now
    std::map<std::string, std::vector<DriverLog*>> drivers_of;  // AI -> every driver it had (a restart makes one)
    std::map<std::string, std::uint64_t> last_turn;     // AI -> the last turn seen open
    std::map<std::string, std::string> cwd_of;          // AI -> the cwd its driver was launched in

    explicit Rig(const char* name) : dir(nexus::v1_parity::v1_parity_work_dir(name)) {
        std::error_code ec;
        fs::remove_all(dir, ec);
        fs::create_directories(dir, ec);
        open();
    }
    ~Rig() {
        if (eng) eng->close();
        std::error_code ec;
        fs::remove_all(dir, ec);
    }
    engine::EngineConfig config() {
        engine::EngineConfig cfg;
        cfg.state_dir = (dir / "state").string();
        cfg.server_guid = "0193a6f2-4c1e-7d3b-9a52-0000000057a0";  // synthetic
        cfg.game_dir = NEXUS_PARITY_SCRIPTS_ROOT;
        cfg.allow_window_prompt = [](const std::string&, const std::string&) { return true; };
        cfg.clock_override = &clock;
        cfg.driver_process_host_override = &host;
        cfg.day1_bridge_nova_clis = false;  // never a host nova-* binary
        return cfg;
    }
    void open(bool restart = false) {
        eng = std::make_unique<engine::UnifiedServerEngine>(config());
        SETUP(eng->open(restart).ok(), "engine opens");
    }
    // The server restarts on the same state; each AI's driver is started again if the engine did not already.
    void restart() {
        eng->close();
        eng.reset();
        open(true);
        for (const auto& [ai, s] : sid) {
            DriverLog* before = host.last;
            (void)eng->drivers().start_driver(std::to_string(s));
            // By its launch cwd when that names it alone; else the driver this start_driver spawned, if any.
            const std::string cwd = cwd_of[ai];
            const bool unique = !cwd.empty() && std::count_if(cwd_of.begin(), cwd_of.end(), [&](const auto& kv) {
                return kv.second == cwd;
            }) == 1;
            const auto by = unique ? host.by_cwd.find(cwd) : host.by_cwd.end();
            DriverLog* now = by != host.by_cwd.end() ? by->second : (host.last != before ? host.last : nullptr);
            if (now && now != driver[ai]) {
                driver[ai] = now;
                drivers_of[ai].push_back(now);
            }
        }
        pump();
    }
    std::string ssid(const std::string& ai) { return std::to_string(sid[ai]); }

    // An AI with one session tab and a live driver (as engine_bus_delivery_test makes them).
    void add(const std::string& ai) {
        vault::PqIdentity id;
        (void)eng->vault().create_seat_identity(ai, ai, vault::Owner{"made-up-owner"}, id, /*is_admin=*/true, /*is_server=*/false);
        SETUP(eng->bus().add_ai(ai).ok, "add_ai " + ai);
        std::uint64_t s = 0;
        SETUP(eng->bus().open_session(ai, s, "main", "local", true).ok, "open_session " + ai);
        sid[ai] = s;
        drivers::SessionConfig c;
        c.session_id = std::to_string(s);
        c.ai_name = ai;
        c.harness = drivers::Harness::Mock;
        c.binary = "/bin/mock";
        c.project_dir = (dir / ai).string();
        fs::create_directories(c.project_dir);
        SETUP(eng->drivers().create_or_update_session(c).is_ok(), "create session " + ai);
        SETUP(eng->drivers().start_driver(c.session_id).is_ok(), "start driver " + ai);
        driver[ai] = host.last;
        cwd_of[ai] = host.last_cwd;
        drivers_of[ai].push_back(host.last);
    }

    std::uint64_t open_turn(const std::string& ai) {
        const auto* s = eng->drivers().session(ssid(ai));
        const std::uint64_t t = s ? s->open_turn : 0;
        if (t) last_turn[ai] = t;
        return t;
    }
    std::size_t queued(const std::string& ai) {
        const auto* s = eng->drivers().session(ssid(ai));
        return s ? s->queue.size() : 0;
    }
    // Everything nexus has written to the AI's drivers (every one it had, oldest first), one string.
    std::string to_driver(const std::string& ai) {
        std::string all;
        for (auto* h : drivers_of[ai]) for (const auto& l : h->written) all += l + "\n";
        return all;
    }
    void pump() {
        for (const auto& [ai, s] : sid) (void)eng->drivers().poll_session(std::to_string(s), 0, clock.now_ms());
        eng->pump_sync();
        (void)eng->tick_bus();
        eng->pump_sync();
    }
    // The driver says something (a nexus driver-protocol line), and nexus reads it.
    void says(const std::string& ai, const drivers::proto::DriverMessage& m) {
        if (auto* h = driver[ai]) h->pending.push_back(drivers::proto::encode_driver_message(m));
        pump();
    }
    void done(const std::string& ai, drivers::proto::Outcome how = drivers::proto::Outcome::Ok) {
        drivers::proto::Done d;
        d.turn = open_turn(ai) ? open_turn(ai) : last_turn[ai];
        d.outcome = how;
        says(ai, d);
    }

    // The person's acts in the AI's tab.
    void person_prompt(const std::string& ai, const std::string& text) {
        SETUP(parity::submit_window_prompt(*eng, command_seq, ssid(ai), text), "window prompt accepted");
        pump();
    }
    void person_stop(const std::string& ai) {
        person_prompt(ai, "/stop");
    }

    std::string rpc(const std::string& caller, const std::string& req) { return eng->handle_rpc(caller, req); }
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
    // SURFACE: v1's nexus_bus_status action=who [name=<ai>].
    std::string who(const std::string& caller, const std::string& name = {}) {
        return field(rpc(caller, R"({"op":"bus.status","name":)" + jl::json_escape(name) + "}"), "who");
    }
    // SURFACE: v1's nexus_bus_status action=delivery id=<id>.
    std::string delivery(const std::string& caller, const std::string& id) {
        return field(rpc(caller, R"({"op":"bus.status","message_id":)" + jl::json_escape(id) + "}"), "delivery");
    }
    // SURFACE: v1's nexus_bus_send to=<to> subject body; returns the receipt text and the message id.
    std::string send(const std::string& caller, const std::string& to, const std::string& subject,
                     const std::string& body, std::string* id_out) {
        const std::string out = rpc(caller, R"({"op":"bus.send","to":)" + jl::json_escape(to) +
                                                R"(,"subject":)" + jl::json_escape(subject) +
                                                R"(,"body":)" + jl::json_escape(body) + "}");
        if (id_out) *id_out = field(out, "message_id");
        pump();
        return out;
    }
    // v1's nexus_bus_send with in=<duration>: a wake, set from the caller's session.
    std::string send_in(const std::string& caller, const std::string& to, const std::string& in,
                        const std::string& subject, const std::string& body, const std::string& every = {},
                        const std::string& key = {}) {
        bus::ScheduleRequest r;
        r.every = every;
        r.key = key;
        r.from_session = sid[caller];
        r.author_ai = caller;
        r.to = to;
        r.subject = subject;
        r.body = body;
        r.in = in;
        const auto rc = eng->bus().schedule(r);
        pump();
        return rc.status.ok ? "Scheduled " + rc.id + (rc.summary.empty() ? "" : ": " + rc.summary) : rc.status.message;
    }
    void advance_minutes(std::uint64_t m) {
        clock.advance(m * 60'000ULL);
        pump();
        pump();
    }
};

std::size_t at(const std::string& hay, const std::string& needle) { return hay.find(needle); }
bool has(const std::string& hay, const std::string& needle) { return hay.find(needle) != std::string::npos; }

// ---- Scenarios ------------------------------------------------------------------------------------------------------

// v1 tests/server/notes_test.cpp stopStaysStopped + stopDropsGivenBackSteers + selfWakeFromTheStoppedTurnIsCancelled,
// tests/store/durable_test.cpp:1125-1139.
void stop_stays_stopped() {
    Rig g("nexus_v1parity_stop_a");
    g.add("ada");
    g.add("bo");

    g.person_prompt("ada", "long work");
    const std::uint64_t turn = g.open_turn("ada");
    CHECK_V1(turn != 0, "ada's turn opens on the person's prompt");
    // ada's own wake and timer, set by its turn.
    (void)g.send_in("ada", "ada", "40m", "Self", "ada's own wake");
    (void)g.send_in("ada", "ada", "", "Tick", "ada's own timer", "1h", "tick");
    // The person queues behind the open turn.
    g.person_prompt("ada", "queued for later");
    CHECK_V1(g.queued("ada") == 1, "the person's second prompt waits in ada's queue");

    // The person's stop.
    const std::size_t before_stop = g.to_driver("ada").size();
    g.person_stop("ada");
    behave("stop-clears-person-queue", g.queued("ada") == 0 && !has(g.to_driver("ada"), "queued for later"),
           "queue size " + std::to_string(g.queued("ada")));
    {
        const bool stop_line = has(g.to_driver("ada").substr(before_stop), "\"stop\"");
        // The stopped turn still ends: a send from it now is refused (it is being stopped).
        expect("send-from-stopping-turn", g.send_in("ada", "ada", "40m", "Self", "ada's late wake"));
        g.done("ada", drivers::proto::Outcome::Stopped);
        behave("stop-ends-open-turn", stop_line && g.open_turn("ada") == 0,
               stop_line ? "turn still open" : "no stop line reached ada's driver");
    }

    // who, as bo reads it, at the stop (0 s) and 7 s later.
    std::string who = g.who("bo");
    expect("who-stopped-head", who);
    behave("stopped-is-set", has(who, "ada\tstopped\t"), who);
    g.clock.advance(7'000);
    const std::string named = g.who("bo", "ada");
    expect("who-stopped-for", named);
    expect("who-named-stopped", "\n" + named);
    expect("who-named-no-person-line", named);

    // bo writes to ada, and sets a wake for it.
    std::string id;
    const std::string receipt = g.send("bo", "ada", "Results", "bo's results for ada", &id);
    expect("send-receipt-id", receipt);
    expect("send-receipt-held", receipt);
    expect("delivery-held", g.delivery("bo", id));
    expect("delivery-unknown-id", g.delivery("bo", "nx-999-00000000000000000000000000000000"));
    (void)g.send_in("bo", "ada", "10m", "Ping", "bo's wake for ada");
    behave("peer-mail-held", g.open_turn("ada") == 0 && !has(g.to_driver("ada"), "bo's results for ada"),
           "ada turn " + std::to_string(g.open_turn("ada")));
    expect("who-pip-grey-stopped", g.who("bo", "ada"));

    // Past every due time: ada's wake (40 m), bo's wake (10 m). Nothing opens a turn.
    const std::size_t sent_before = g.to_driver("ada").size();
    bool opened = false;
    for (int step = 0; step < 3; ++step) {
        g.advance_minutes(50);
        opened = opened || g.open_turn("ada") != 0;
    }
    behave("peer-wake-held", !has(g.to_driver("ada"), "bo's wake for ada"));
    behave("nothing-opens-while-stopped", !opened && g.to_driver("ada").size() == sent_before,
           opened ? "a turn opened" : "something reached ada's driver");

    // The server restarts: the stop holds (v1 keeps it in the store, nexus:stopped:<ai>).
    g.restart();
    const std::string who_after_restart = g.who("bo");
    behave("stop-survives-restart", has(who_after_restart, "ada\tstopped\t"), who_after_restart);
    // The person's prompt ends the stop, their words first.
    const std::size_t before_back = g.to_driver("ada").size();
    g.person_prompt("ada", "I am back");
    const std::string after = g.to_driver("ada").substr(before_back);
    behave("prompt-ends-stop", g.open_turn("ada") != 0 && has(after, "I am back") && !has(g.who("bo"), "ada\tstopped"),
           "turn " + std::to_string(g.open_turn("ada")));
    expect("who-after-prompt", g.who("bo", "ada"));
    expect("who-after-prompt-head", g.who("bo", "ada"));
    bool first = has(after, "I am back");
    for (const char* held : {"bo's results for ada", "bo's wake for ada"})
        if (has(after, held)) first = first && at(after, "I am back") < at(after, held);
    behave("prompt-goes-first", first);
    // What was held goes from here; ada's own wake and timer never.
    for (int turns = 0; turns < 6; ++turns) {
        if (g.open_turn("ada") != 0) g.done("ada");
        g.advance_minutes(2);
    }
    const std::string all = g.to_driver("ada");
    behave("held-given-after", has(all, "bo's results for ada") && has(all, "bo's wake for ada"));
    behave("stop-cancels-own-wake",
           !has(all, "ada's own wake") && !has(all, "ada's own timer") && !has(all, "ada's late wake"));
    behave("stop-clears-person-queue", !has(all, "queued for later"));
}

// v1 tests/server/notes_test.cpp stopKeepsLiveWorkBlue.
void live_work_stays_blue() {
    Rig g("nexus_v1parity_stop_b");
    g.add("ada");
    g.add("bo");
    g.person_prompt("ada", "start a helper");
    CHECK_V1(g.open_turn("ada") != 0, "ada's turn opens");
    g.person_stop("ada");
    drivers::proto::ChildAgents one;
    one.count = 1;
    g.says("ada", one);
    expect("who-pip-blue-live-work", g.who("bo", "ada"));
    expect("who-stopped-head-live-work", g.who("bo"));
    g.done("ada", drivers::proto::Outcome::Stopped);
    drivers::proto::ChildAgents none;
    g.says("ada", none);
    const std::string w = g.who("bo", "ada");
    behave("live-work-blue-then-grey",
           has(w, "pip grey") && has(w, "stopped by the person; waiting for their prompt"), w);
}

// v1 src/sync/hub.cpp:2314-2318: a message given to the driver for the next turn, then the person stops the AI.
void given_then_stopped() {
    Rig g("nexus_v1parity_stop_c");
    g.add("ada");
    g.add("bo");
    SETUP(g.eng->bus().set_duty("ada", bus::Duty::Available).ok, "ada goes available");
    g.person_prompt("ada", "go available");
    CHECK_V1(g.open_turn("ada") != 0, "ada's turn opens");
    std::string id;
    const std::string body = "bo's results for ada";
    (void)g.send("bo", "ada", "Results", body, &id);
    CHECK_V1(!id.empty() && !has(g.to_driver("ada"), body), "available peer mail never steers the open turn");
    g.clock.advance(7'000);
    g.person_stop("ada");
    g.done("ada", drivers::proto::Outcome::Stopped);
    const std::string stopped = g.delivery("bo", id);
    expect("delivery-given-while-stopped", stopped);
    g.restart();
    CHECK_V1(g.delivery("bo", id) == stopped, "stopped receipt survives restart");
    g.person_prompt("ada", "resume");
    CHECK_V1(!has(g.to_driver("ada"), body), "next-turn mail waits for the person's turn to end");
    g.done("ada");
    g.pump();
    if (g.open_turn("ada")) g.done("ada");
    const std::string log = g.to_driver("ada");
    CHECK_V1(has(log, body) && at(log, body) == log.rfind(body) && has(g.delivery("bo", id), "DELIVERED"),
          "next-turn mail delivered exactly once after resume");
}

}  // namespace

int main() {
    v1p::card("v1_parity_stop_test");
    v1p::expected_fail(kExpectedFail);
    SETUP(load("cases.tsv", g_cases, true) && load("behaviour.tsv", g_behaviour, false),
          std::string("cannot read the fixture in ") + NEXUS_V1_PARITY_STOP_FIXTURE_DIR);
    // Each scenario's Rig is torn down when its function returns, so finish() below runs after every teardown.
    stop_stays_stopped();
    live_work_stays_blue();
    given_then_stopped();

    // Every row marked driven=yes is checked above; the rest are v1 behaviour this card's surface cannot reach yet.
    // A driven row left unchecked is the card's own fault, so it is the rig's, not a v1 check.
    std::size_t not_driven = 0;
    for (const auto* table : {&g_cases, &g_behaviour})
        for (const auto& [id, r] : *table) {
            if (r.driven == "yes") SETUP(g_checked.count(id) == 1, "fixture row " + id + " is driven=yes but unchecked");
            else ++not_driven;
        }
    std::printf("v1_parity_stop_test: %zu fixture rows not driven (see README.md)\n", not_driven);
    return v1p::finish();
}
