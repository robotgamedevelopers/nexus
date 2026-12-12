// Unit tests of the swap's pure pieces (docs/builds.md, "The swap"; models/handover/Handover.tla SrvSwap): the swap
// record's codec (src/server/swap_record.h) with every field set and every refusal; the driver output reader's state
// (driver::LineReader::state, restore); the supervisor's snapshot and adoption (Supervisor::snapshot, adopt), held to
// replay equivalence: a supervisor adopted from a snapshot taken after any prefix of a turn's events, fed the rest,
// gives exactly the outputs the original gives; and the managed services' slots (ServiceProcesses::snapshot, adopt).
// Logic only: no processes, sockets, files or clock (the time is an argument).
//
//   swap_record_test           runs every group
//   swap_record_test <group>   runs one: codec refusals reader supervisor services

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <functional>
#include <limits>
#include <string>
#include <vector>

#include "driver/protocol.h"
#include "server/service_process.h"
#include "server/supervisor.h"
#include "server/swap_record.h"

namespace {

using namespace nexus;
using namespace nexus::server;
using namespace nexus::driver;

int failures = 0;

#define CHECK(cond)                                                                       \
    do {                                                                                  \
        if (!(cond)) {                                                                    \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                                   \
        }                                                                                 \
    } while (0)

constexpr Millis kStart = 1000;

Config config() {
    Config c;
    c.name = "ada";
    c.command = {"drv", "--x"};
    c.cwd = "/w";
    c.configured = "the test's table";
    c.timing = Timing{100, 200, 50, 60};
    c.model = "opus";
    c.effort = "high";
    c.limited = false;
    return c;
}

// Bytes a record must carry through untouched: every control byte, DEL, a backslash before each escape's letter,
// high bytes (not UTF-8 on purpose: a partial line may stop inside a character).
std::string awkward() {
    std::string s = "a\\n\\x0a \\\\ \"q\" ";
    for (int b = 0; b < 0x20; ++b) s += static_cast<char>(b);
    s += '\x7f';
    s += "\xc3\xa9\xe2\x82";
    s += "end\nend";
    return s;
}

Supervisor::Snapshot fullSnapshot() {
    Supervisor::Snapshot s;
    s.state.nextTurn = 7;
    s.state.openTurn = 6;
    s.state.session = "sess-" + awkward();
    s.state.waiting = {"/goal clear", "/goal clear", awkward(), ""};
    s.state.waitingGoals = {1};
    s.state.goalTurn = true;
    s.state.summary = true;
    s.state.sessionDir = "/w/" + awkward();
    s.state.sessionAccount = "";
    s.state.continuationPrompt = "cont";
    s.state.exhaustedAccounts = {"a", "b"};
    s.state.modelLimitPending = true;
    s.state.working = true;
    s.queue = {"q1", awkward()};
    s.state.queuedGoals = {1};
    s.phase = Phase::Stopping;
    s.stage = Stage::Termed;
    s.deadline = 123456789012345ull;
    s.openPrompt = awkward();
    s.gathered = "half a reply " + awkward();
    s.childAgents = 6;
    s.harnessBusy = true;
    s.wakeNext = true;
    s.joinNext = "";
    s.finished = true;
    s.failed = 2;
    s.held = true;
    s.noCredential = true;
    s.turnErrored = true;
    s.crashed = true;
    s.down = true;
    s.lastFailure = "lf";
    s.lastCause = "lc";
    s.lastFix = "fix";
    s.limitRefusal = "lr";
    s.driverEmail = "e@x";
    s.driverAccount = "acct";
    s.driverCwd = "/w";
    s.driverLimited = true;
    s.driverReads = {"/old/1", "/old/" + awkward()};
    s.driverKeepsOut = {"/k1", "/k2"};
    s.driverModel = "sonnet";
    s.driverEffort = "low";
    s.driverAdmin = true;
    s.retiring = true;
    s.driverSteers = true;
    s.driverFollowsUp = true;
    s.driverSettles = true;
    s.nextWritten = 9;
    s.written = {{3, false, "/goal clear", true}, {4, true, "/goal clear"}};
    s.reported = Queue{6, {3}, {4, 5}};
    s.everReported = {1, 3, 4};
    s.settled = true;
    s.creditsShown = {true, 1700000000, {}};
    s.creditsReported = 1700000500;
    s.creditsHold = true;
    s.limitWake = true;
    s.limitInterrupted = true;
    s.lastWokeResetAt = 1700000100;
    s.lastNow = 50000;
    s.turnErrorRecovers = true;
    s.recoveries = 2;
    s.forgetAt = 90000;
    s.owed = true;
    s.owedWork = true;
    s.recoverAt = 91000;
    s.continuing = true;
    return s;
}

SwapRecord fullRecord() {
    SwapRecord r;
    r.from = "abc123";
    r.binary = "/srv/builds/abc123/bin/nexus-server";
    r.storeLock = 7;
    r.dir = 8;
    SwapSession a;
    a.id = 1;
    a.sup = fullSnapshot();
    a.process = SwapProcess{4242, 11, 12, true, "{\"kind\":\"send\"}\n" + awkward(), true,
                            LineReader::State{"{\"kind\":\"te", false, 31}, 99887766ull, "output", true};
    SwapSession b;   // a session with no driver alive
    b.id = 2;
    SwapProcess dropping;
    dropping.pid = 77;
    dropping.in = -1;
    dropping.out = 13;
    dropping.reader = LineReader::State{"", true, 4};
    SwapSession c;
    c.id = 3;
    c.sup.phase = Phase::Idle;
    c.process = dropping;
    r.sessions = {a, b, c};
    SwapService s1;
    s1.name = "sprint";
    s1.desired = ManagedService{"sprint", {"nova-sprint", "run", awkward()}, {{"PATH", "/bin"}, {"X", awkward()}},
                                "/w", "/w/log", 60};
    s1.helper = 5555;
    s1.control = 14;
    s1.next = 1;
    s1.started = 2;
    s1.dueWall = 3;
    s1.claim = 4;
    s1.failures = 5;
    s1.running = true;
    SwapService s2;     // being stopped: no longer desired, its lifetime socket already closed
    s2.name = "old";
    s2.helper = 6666;
    s2.stopping = true;
    r.services = {s1, s2};
    r.clients = {{"win-1", "1.0.27"}, {"", "1.0.27-dev"}, {"old-win", ""}};
    return r;
}

void testCodec() {
    const SwapRecord r = fullRecord();
    const std::string text = encodeSwapRecord(r);
    CHECK(text.rfind("nexus-swap 2\n", 0) == 0);
    CHECK(text.size() >= 4 && text.substr(text.size() - 4) == "end\n");
    SwapRecord back;
    std::string why;
    CHECK(decodeSwapRecord(text, &back, &why));
    CHECK(why.empty());
    CHECK(back == r);
    CHECK(encodeSwapRecord(back) == text);   // one spelling
    CHECK(text.find("turn-cost-bits") == std::string::npos); // unknown on older handoffs
    for (double prior : {0.0, 0.1234567890123456}) {
        SwapRecord measured = r;
        measured.sessions.front().sup.priorTurnCostUsd = prior;
        SwapRecord restored;
        CHECK(decodeSwapRecord(encodeSwapRecord(measured), &restored, &why));
        CHECK(restored == measured);
    }
    // A v1 handoff had no command metadata; every prompt remains literal.
    std::string legacy = "nexus-swap 1\n";
    for (std::size_t at = text.find('\n') + 1; at < text.size();) {
        auto end = text.find('\n', at) + 1;
        auto line = text.substr(at, end - at);
        if (!line.starts_with("queued-goal") && !line.starts_with("waiting-goal") && !line.starts_with("goal-turn ") && !line.starts_with("written-goal "))
            legacy += line;
        at = end;
    }
    SwapRecord old;
    CHECK(decodeSwapRecord(legacy, &old, &why));
    auto expected = r;
    expected.sessions.front().sup.state.queuedGoals.clear();
    expected.sessions.front().sup.state.waitingGoals.clear();
    expected.sessions.front().sup.state.goalTurn = false;
    expected.sessions.front().sup.written.front().goalCommand = false;
    CHECK(old == expected);
    CHECK(encodeSwapRecord(expected) == legacy);
    // `continuing`, `driver-read`, auto-wakeup limit fields, and `clients` are emitted only when present.
    CHECK(text.find("\ncontinuing 1\n") != std::string::npos);
    CHECK(text.find("\ncredits-hold 1\n") != std::string::npos);
    SwapRecord unset = r;
    for (auto& s : unset.sessions) {
        s.sup.continuing = false;
        s.sup.driverReads.clear();
        s.sup.creditsHold = false;
        s.sup.limitWake = false;
        s.sup.limitInterrupted = false;
        s.sup.lastWokeResetAt = 0;
        s.sup.lastNow = 0;
    }
    unset.clients.clear();
    const std::string plain = encodeSwapRecord(unset);
    CHECK(plain.find("continuing") == std::string::npos);
    CHECK(plain.find("credits-hold") == std::string::npos);
    CHECK(plain.find("limit-wake") == std::string::npos);
    CHECK(plain.find("limit-interrupted") == std::string::npos);
    CHECK(plain.find("last-woke-reset-at") == std::string::npos);
    CHECK(plain.find("last-now") == std::string::npos);
    CHECK(plain.find("driver-reads ") == std::string::npos);
    CHECK(plain.find("\nclients ") == std::string::npos);
    CHECK(decodeSwapRecord(plain, &back, &why) && back == unset);
    // Only the version line, `end`, and lines of `key value`: no raw control byte reaches the text but newlines.
    for (const char ch : text) {
        const auto b = static_cast<unsigned char>(ch);
        CHECK(ch == '\n' || (b >= 0x20 && b != 0x7f));
    }
    // The descriptors it names, each once: what the image before clears close-on-exec on.
    CHECK((r.descriptors() == std::vector<int>{7, 8, 11, 12, 13, 14}));
    // The smallest record: a store lock and nothing running.
    SwapRecord empty;
    empty.storeLock = 3;
    SwapRecord emptyBack;
    CHECK(decodeSwapRecord(encodeSwapRecord(empty), &emptyBack, &why));
    CHECK(emptyBack == empty);
}

// Each mutation of a good record is refused whole, saying why, and `out` is left as it was.
void refused(const std::string& text, const std::string& reason, int line) {
    SwapRecord out;
    out.from = "untouched";
    std::string why;
    const bool ok = decodeSwapRecord(text, &out, &why);
    if (ok || why.find(reason) == std::string::npos || out.from != "untouched") {
        std::fprintf(stderr, "%s:%d: expected a refusal naming \"%s\", got %s: %s\n", __FILE__, line, reason.c_str(),
                     ok ? "accepted" : "refused", why.c_str());
        ++failures;
    }
}

std::string replaced(std::string text, const std::string& from, const std::string& to) {
    const std::size_t at = text.find(from);
    CHECK(at != std::string::npos);
    if (at != std::string::npos) text.replace(at, from.size(), to);
    return text;
}

void testRefusals() {
    const std::string good = encodeSwapRecord(fullRecord());
    for (double invalid : {-1.0, std::numeric_limits<double>::infinity(), std::numeric_limits<double>::quiet_NaN()}) {
        SwapRecord measured = fullRecord();
        measured.sessions.front().sup.priorTurnCostUsd = invalid;
        refused(encodeSwapRecord(measured), "turn-cost-bits", __LINE__);
    }
    refused("", "not a swap record", __LINE__);
    refused("hello\n", "not a swap record", __LINE__);
    refused(replaced(good, "nexus-swap 2\n", "nexus-swap 3\n"), "version 3", __LINE__);
    refused(replaced(good, "nexus-swap 2\n", "nexus-swap 01\n"), "version 01", __LINE__);
    refused(good.substr(0, good.size() - 4), "where `end` was due", __LINE__);
    refused(good.substr(0, good.size() - 1), "`end` has no newline", __LINE__);
    refused(good + "end\n", "goes on after its `end`", __LINE__);
    refused(good + "x 1\n", "goes on after its `end`", __LINE__);
    refused(good.substr(0, good.size() / 2), "", __LINE__);
    refused(replaced(good, "\nfrom ", "\nfrom-build "), "where `from` was due", __LINE__);
    refused(replaced(good, "\nstore-lock 7\n", "\nstore-lock -\n"), "no store lock", __LINE__);
    refused(replaced(good, "\nstore-lock 7\n", "\nstore-lock seven\n"), "not a descriptor", __LINE__);
    refused(replaced(good, "\ndir 8\n", "\ndir 11\n"), "descriptor 11 is named twice", __LINE__);
    refused(replaced(good, "\nsessions 3\n", "\nsessions 4\n"), "", __LINE__);
    refused(replaced(good, "\nsessions 3\n", "\nsessions 99999999\n"), "a count the record holds", __LINE__);
    refused(replaced(good, "\nsession 2\n", "\nsession 1\n"), "session 1 is named twice", __LINE__);
    refused(replaced(good, "\nwaiting-goal 1\n", "\nwaiting-goal 4\n"), "invalid waiting goal position", __LINE__);
    refused(replaced(good, "\nphase stopping\n", "\nphase resting\n"), "not a phase", __LINE__);
    refused(replaced(good, "\nstage termed\n", "\nstage gone\n"), "not a stage", __LINE__);
    refused(replaced(good, "\nheld 1\n", "\nheld 2\n"), "not 0 or 1", __LINE__);
    refused(replaced(good, "\nnext-turn 7\n", "\nnext-turn 07\n"), "not a number", __LINE__);
    refused(replaced(good, "\nnext-turn 7\n", "\nnext-turn 99999999999999999999\n"), "not a number", __LINE__);
    refused(replaced(good, "\nnext-turn 7\n", "\nnext-turn -7\n"), "not a number", __LINE__);
    refused(replaced(good, "\npid 4242\n", "\npid 1\n"), "not a process id", __LINE__);
    refused(replaced(good, "\nopen-prompt ", "\nopen-prompt \x01"), "not escaped", __LINE__);
    refused(replaced(good, "\nopen-prompt ", "\nopen-prompt \\q"), "not escaped", __LINE__);
    refused(replaced(good, "\nopen-prompt ", "\nopen-prompt \\x41"), "not escaped", __LINE__);   // needed no escape
    refused(replaced(good, "\nopen-prompt ", "\nopen-prompt \\x0A"), "not escaped", __LINE__);   // upper case
    refused(replaced(good, "\nopen-prompt ", "\nopen-prompt \\x0"), "not escaped", __LINE__);
    refused(replaced(good, "\nopen-prompt ", "\nopen-prompt \\"), "not escaped", __LINE__);
    refused(replaced(good, "\nreader-line 31\n", "\nreader-line 0\n"), "a reader state no reader is in", __LINE__);
    refused(replaced(good, "\nreader-partial \n", "\nreader-partial x\n"), "a reader state no reader is in", __LINE__);
    refused(replaced(good, "\nreader-partial {", "\nreader-partial \\n{"), "a reader state no reader is in", __LINE__);
    refused(replaced(good, "\npending \n", "\npending x\n"), "whose input is closed", __LINE__);
    refused(replaced(good, "\njoining 1\njoin \n", "\njoining 0\njoin x\n"), "a join with joining 0", __LINE__);
    refused(replaced(good, "\nhas-session-account 1\nsession-account \n", "\nhas-session-account 0\nsession-account x\n"),
            "has-session-account 0", __LINE__);
    refused(replaced(good, "\never-reported 3\n", "\never-reported 1\n"), "reported twice", __LINE__);
    refused(replaced(good, "\nenv-name X\n", "\nenv-name PATH\n"), "named twice", __LINE__);
    refused(replaced(good, "\nservice old\n", "\nservice sprint\n"), "service sprint is named twice", __LINE__);
    refused(replaced(good, "\ncontrol 14\n", "\ncontrol 13\n"), "descriptor 13 is named twice", __LINE__);
    refused(replaced(good, "\nhelper 6666\n", "\nhelper 1\n"), "not a process id or 0", __LINE__);
    refused(replaced(good, "\nphase none\n", "\nphase idle\n"), "a driver phase but no process", __LINE__);
    refused(replaced(good, "\nclients 3\n", "\nclients 99999999\n"), "a count the record holds", __LINE__);
    refused(replaced(good, "\nfrom abc123\n", "\nfrom abc123"), "", __LINE__);
    refused(replaced(good, "\nfrom abc123\n", "\nfrom\n"), "has no value", __LINE__);
    // The binary to go back to reads from any version, and from nothing else.
    CHECK(swapRecordBinary(good) == "/srv/builds/abc123/bin/nexus-server");
    CHECK(swapRecordBinary(replaced(good, "nexus-swap 2\n", "nexus-swap 7\n")) == "/srv/builds/abc123/bin/nexus-server");
    CHECK(swapRecordBinary("nexus-swap 7\nfrom x\nbinary /b\nwhatever comes later\n") == "/b");
    CHECK(swapRecordBinary("").empty());
    CHECK(swapRecordBinary("hello\nfrom x\nbinary /b\n").empty());
    CHECK(swapRecordBinary("nexus-swap 1\nbinary /b\n").empty());
    CHECK(swapRecordBinary("nexus-swap 1\nfrom x\nbinary relative/b\n").empty());
}

void testReader() {
    LineReader a;
    std::vector<LineReader::Line> outA;
    a.feed("{\"kind\":\"text\"}\n{\"kind\":\"te", outA);
    CHECK(outA.size() == 1);
    const LineReader::State st = a.state();
    CHECK(st.partial == "{\"kind\":\"te");
    CHECK(!st.dropping);
    CHECK(st.lineNumber == 2);
    LineReader b;
    CHECK(b.restore(st));
    CHECK(b.state() == st);
    std::vector<LineReader::Line> la, lb;
    a.feed("xt\"}\nlast", la);
    b.feed("xt\"}\nlast", lb);
    CHECK(la.size() == 1 && lb.size() == 1);
    CHECK(la[0].text == lb[0].text && la[0].number == lb[0].number && la[0].text == "{\"kind\":\"text\"}");
    // A reader dropping a line too long goes on dropping it after the restore.
    LineReader c;
    std::vector<LineReader::Line> lc;
    c.feed(std::string(kMaxLineBytes + 1, 'x'), lc);
    CHECK(lc.size() == 1 && !lc[0].error.empty());
    LineReader d;
    CHECK(d.restore(c.state()));
    std::vector<LineReader::Line> ld;
    d.feed("yyy\nok\n", ld);
    CHECK(ld.size() == 1 && ld[0].text == "ok" && ld[0].number == 2);
    // States no reader is in are refused, and the reader is left as it was.
    LineReader e;
    CHECK(!e.restore(LineReader::State{"x", false, 0}));
    CHECK(!e.restore(LineReader::State{"x", true, 3}));
    CHECK(!e.restore(LineReader::State{"a\nb", false, 3}));
    CHECK(!e.restore(LineReader::State{std::string(kMaxLineBytes + 1, 'x'), false, 3}));
    CHECK(e.state() == LineReader::State{});
    // The decoding reader passes its state through.
    DriverReader m;
    std::vector<DriverReader::Item> items;
    m.feed("{\"kind\":\"busy\",", items);
    DriverReader n;
    CHECK(n.restore(m.state()));
    std::vector<DriverReader::Item> mi, ni;
    m.feed("\"busy\":true}\n", mi);
    n.feed("\"busy\":true}\n", ni);
    CHECK(mi.size() == 1 && ni.size() == 1 && mi[0].message == ni[0].message && mi[0].message.has_value());
}

using Event = std::function<Output(Supervisor&)>;

// One session's life across a turn with everything a swap must carry in flight: a driver that names steer, follow-up
// and settled; its credential and session; text gathered across the entry limit; background agents; a steer and a
// follow-up written into the turn, a queue report; a prompt queued and one waiting; the turn's done; the agents
// running on with no turn open; a second turn stopped and its deadline passed; the driver's exit.
std::vector<Event> events() {
    std::vector<Event> e;
    Millis t = kStart;
    auto at = [&t](Millis step) { t += step; return t; };
    auto msg = [&e](DriverMessage m, Millis when) {
        e.push_back([m, when](Supervisor& s) { return s.message(m, when); });
    };
    e.push_back([w = at(1)](Supervisor& s) { return s.prompt("first \\n \"q\"\n\t\xc3\xa9 end", w); });
    msg(Hello{kProtocolVersion, "claude", {"steer", "follow-up", "settled"}}, at(5));
    msg(Credential{Billing::Subscription, "max"}, at(1));
    msg(Session{"harness-1"}, at(1));
    msg(Text{1, "Hello, "}, at(1));
    msg(Text{1, std::string(40 * 1024, 'z')}, at(1));
    msg(ChildAgents{3}, at(1));
    e.push_back([w = at(1)](Supervisor& s) { return s.steer("go left", w); });
    e.push_back([w = at(1)](Supervisor& s) { return s.followUp("and then right", w); });
    msg(Queue{1, {1}, {2}}, at(1));
    msg(Text{1, " more"}, at(1));
    msg(TextEnd{1}, at(1));
    msg(Tool{1, "Bash", "ls"}, at(1));
    msg(Queue{1, {}, {2}}, at(1));
    e.push_back([w = at(1)](Supervisor& s) { return s.queued("later", w); });
    e.push_back([w = at(1)](Supervisor& s) { return s.prompt("waiting \xe2\x82\xac\nline", w); });
    e.push_back([w = at(1)](Supervisor& s) { return s.tick(w); });
    msg(Settled{1, false}, at(1));
    msg(Done{1, Outcome::Ok, 0.25, std::nullopt}, at(1));
    msg(Text{2, "second"}, at(1));
    msg(ChildAgents{1}, at(1));
    msg(Busy{true}, at(1));
    e.push_back([w = at(1)](Supervisor& s) { return s.stop(w); });
    e.push_back([w = at(150)](Supervisor& s) { return s.tick(w); });
    e.push_back([w = at(250)](Supervisor& s) { return s.tick(w); });
    e.push_back([w = at(100)](Supervisor& s) { return s.tick(w); });
    e.push_back([w = at(1)](Supervisor& s) { return s.exited("exit 0", w); });
    e.push_back([w = at(1)](Supervisor& s) { return s.prompt("after", w); });
    return e;
}

void testSupervisor() {
    const std::vector<Event> evs = events();
    // The original, run whole; its outputs and its snapshot after each event.
    Output first;
    Supervisor whole(config(), {}, kStart, &first);
    std::vector<Output> outs;
    std::vector<Supervisor::Snapshot> snaps{whole.snapshot()};
    for (const Event& ev : evs) {
        outs.push_back(ev(whole));
        snaps.push_back(whole.snapshot());
    }
    // The run must reach what a swap carries: a turn open with text gathered, steering in flight, agents.
    bool sawGathered = false, sawWritten = false, sawAgents = false, sawStopping = false;
    for (const auto& s : snaps) {
        sawGathered = sawGathered || (!s.gathered.empty() && s.state.openTurn != 0);
        sawWritten = sawWritten || !s.written.empty();
        sawAgents = sawAgents || (s.childAgents != 0 && s.state.openTurn == 0);
        sawStopping = sawStopping || s.phase == Phase::Stopping;
    }
    CHECK(sawGathered && sawWritten && sawAgents && sawStopping);

    // Cut after each prefix: adopt the snapshot, through the swap record's text, and feed both the rest.
    for (std::size_t k = 0; k <= evs.size(); ++k) {
        Output o;
        Supervisor before(config(), {}, kStart, &o);
        for (std::size_t i = 0; i < k; ++i) evs[i](before);
        SwapRecord rec;
        rec.storeLock = 3;
        rec.sessions.push_back(SwapSession{1, before.snapshot(), std::nullopt});
        if (rec.sessions[0].sup.phase != Phase::None) {
            SwapProcess p;
            p.pid = 100;
            p.in = 4;
            p.out = 5;
            rec.sessions[0].process = p;
        }
        SwapRecord carried;
        std::string why;
        CHECK(decodeSwapRecord(encodeSwapRecord(rec), &carried, &why));
        CHECK(carried.sessions.size() == 1);
        if (carried.sessions.size() != 1) return;
        Supervisor after = Supervisor::adopt(config(), carried.sessions[0].sup);
        CHECK(after.snapshot() == snaps[k]);
        // Adoption made nothing: no prompt written again, no kInterruptedPrompt, the turn not cut.
        CHECK(after.state() == before.state());
        for (const std::string& w : after.state().waiting) CHECK(w != kInterruptedPrompt);
        for (std::size_t i = k; i < evs.size(); ++i) {
            const Output a = evs[i](after);
            CHECK(a == outs[i]);
            if (!(a == outs[i])) {
                std::fprintf(stderr, "  cut after %zu events: event %zu's output differs\n", k, i);
                break;
            }
        }
        CHECK(after.snapshot() == snaps.back());
    }

    // The contrast the adoption exists for: a restart's constructor over the same working state cuts the turn and
    // writes kInterruptedPrompt (Handover.tla HSwapDropsDrivers, HSwapResends), where adopt() does neither.
    Supervisor mid(config(), {}, kStart, &first);
    for (std::size_t i = 0; i < 7; ++i) evs[i](mid);
    CHECK(mid.state().openTurn != 0);
    Output restarted;
    Supervisor fresh(config(), mid.state(), kStart + 100, &restarted);
    bool cut = false;
    for (const Effect& e : restarted.effects) {
        cut = cut || e.what == Effect::What::Cut;
    }
    // kInterruptedPrompt is a system prompt: it waits first, and shows nothing (Glenn, 2026-11-30).
    const bool resent = !fresh.state().waiting.empty() && fresh.state().waiting.front() == kInterruptedPrompt;
    CHECK(cut && resent);
    const Supervisor adopted = Supervisor::adopt(config(), mid.snapshot());
    CHECK(adopted.state().openTurn == mid.state().openTurn);
    CHECK(adopted.phase() == Phase::Working);
    CHECK(adopted.gathered() == mid.gathered());
    CHECK(adopted.activeAgents() == mid.activeAgents());

    // Out of credits on its account, carried by a swap: the record holds no account for the credits (its format stays
    // 1), and the adopted supervisor names the session's, the one that ran out (setAccount clears them on a change),
    // with the reset time kept.
    {
        Config c = config();
        c.account = "first";
        Output o;
        Supervisor out(c, {}, kStart, &o);
        out.prompt("go", kStart);
        out.message(Hello{1, "h"}, kStart);
        out.message(Error{"usage limit reached", "wait", 1, ErrorCode::UsageLimit, 1796090400}, kStart);
        out.message(Done{1, Outcome::Error, std::nullopt, std::nullopt}, kStart);
        out.rotationExhausted();
        CHECK(out.credits() == (sync::Credits{true, 1796090400, "first"}));
        SwapRecord rec;
        rec.storeLock = 3;
        rec.sessions.push_back(SwapSession{1, out.snapshot(), std::nullopt});
        SwapProcess p;
        p.pid = 100;
        p.in = 4;
        p.out = 5;
        rec.sessions[0].process = p;
        SwapRecord carried;
        std::string why;
        CHECK(decodeSwapRecord(encodeSwapRecord(rec), &carried, &why) && carried.sessions.size() == 1);
        if (carried.sessions.size() == 1) {
            const Supervisor adoptedOut = Supervisor::adopt(c, carried.sessions[0].sup);
            CHECK(adoptedOut.credits() == out.credits());
            CHECK(adoptedOut.snapshot() == out.snapshot());
        }
    }

    // Auto-wakeup at `resetAt` survives a server swap (`creditsHold_`, `limitWake_`, `lastNow_`): `deadline()` aims at
    // `resetAt` and `tick()` wakes the continuation turn once `resetAt` passes.
    {
        std::uint64_t wall = 1796090000ull * 1000;
        Config c = config();
        c.account = "first";
        c.autoAccount = false;
        c.wallMs = [&wall] { return wall; };
        Output o;
        Supervisor sup(c, {}, kStart, &o);
        sup.prompt("go", kStart);
        sup.message(Hello{1, "h"}, kStart);
        sup.message(Error{"usage limit reached", "wait", 1, ErrorCode::UsageLimit, 1796090400}, kStart);
        sup.message(Done{1, Outcome::Error, std::nullopt, std::nullopt}, kStart);
        sup.rotationExhausted();
        CHECK(sup.creditsHold() && sup.limitWake());
        SwapRecord rec;
        rec.storeLock = 3;
        SwapProcess p;
        p.pid = 100;
        p.in = 4;
        p.out = 5;
        rec.sessions.push_back(SwapSession{1, sup.snapshot(), p});
        SwapRecord carried;
        std::string why;
        CHECK(decodeSwapRecord(encodeSwapRecord(rec), &carried, &why) && carried.sessions.size() == 1);
        if (carried.sessions.size() == 1) {
            Supervisor adoptedWake = Supervisor::adopt(c, carried.sessions[0].sup);
            CHECK(adoptedWake.snapshot() == sup.snapshot());
            CHECK(adoptedWake.deadline() == kStart + 400'000);
            wall = 1796090400ull * 1000;
            const Output wakeOut = adoptedWake.tick(kStart + 1000);
            CHECK(!adoptedWake.creditsHeld() && !adoptedWake.limitWake() && !wakeOut.commands.empty());
        }
    }

    // SEC-08: driverReads_ survives the swap record, enforcing read revocation (weaker()) while not spuriously retiring
    // unchanged limited drivers at idle, and clears on exited().
    {
        Config c = config();
        c.limited = true;
        c.reads = {"/old/a", "/old/b"};
        Output o;
        Supervisor sup(c, {}, kStart, &o);
        sup.prompt("work", kStart + 1);
        sup.message(Hello{kProtocolVersion, "claude", {"limit"}}, kStart + 2);
        CHECK(sup.phase() == Phase::Working);
        CHECK((sup.snapshot().driverReads == std::vector<std::string>{"/old/a", "/old/b"}));
        SwapRecord rec;
        rec.storeLock = 3;
        SwapProcess p;
        p.pid = 100;
        p.in = 4;
        p.out = 5;
        rec.sessions.push_back(SwapSession{1, sup.snapshot(), p});
        SwapRecord carried;
        std::string why;
        CHECK(decodeSwapRecord(encodeSwapRecord(rec), &carried, &why) && carried.sessions.size() == 1);
        if (carried.sessions.size() == 1) {
            // Revoking an old_home across a swap stops the open turn.
            Config revoked = c;
            revoked.reads = {"/old/b"};
            Supervisor adoptedRevoked = Supervisor::adopt(revoked, carried.sessions[0].sup);
            CHECK((adoptedRevoked.snapshot().driverReads == std::vector<std::string>{"/old/a", "/old/b"}));
            const Output stopOut = adoptedRevoked.adopted(kStart + 10);
            CHECK(adoptedRevoked.phase() == Phase::Stopping);
            CHECK(!stopOut.commands.empty());

            // Exiting clears the prior driver's driverReads_; here kInterruptedPrompt immediately starts the
            // replacement driver under the revoked config (only "/old/b").
            adoptedRevoked.exited("exit 0", kStart + 20);
            CHECK((adoptedRevoked.snapshot().driverReads == std::vector<std::string>{"/old/b"}));
        }
        // Unchanged old_homes at idle stays Idle and is NOT spuriously retired after adoption.
        sup.message(Done{1, Outcome::Ok, std::nullopt, std::nullopt}, kStart + 3);
        CHECK(sup.phase() == Phase::Idle);
        rec.sessions[0].sup = sup.snapshot();
        SwapRecord carriedIdle;
        CHECK(decodeSwapRecord(encodeSwapRecord(rec), &carriedIdle, &why) && carriedIdle.sessions.size() == 1);
        if (carriedIdle.sessions.size() == 1) {
            Supervisor adoptedIdle = Supervisor::adopt(c, carriedIdle.sessions[0].sup);
            const Output idleOut = adoptedIdle.adopted(kStart + 10);
            CHECK(idleOut.commands.empty());
            const Output setOut = adoptedIdle.setReads(c.reads, kStart + 11);
            CHECK(adoptedIdle.phase() == Phase::Idle);
            CHECK(setOut.commands.empty());
            // Exiting at idle with no replacement driver leaves driverReads empty.
            adoptedIdle.shutdown(kStart + 20);
            adoptedIdle.exited("exit 0", kStart + 21);
            CHECK(adoptedIdle.snapshot().driverReads.empty());
        }
    }
}

void testServices() {
    const SwapRecord r = fullRecord();
    std::vector<SwapService> slots = r.services;
    for (SwapService& s : slots) s.control = -1;   // no descriptor here: the destructor closes what it holds
    for (SwapService& s : slots) s.helper = -1;    // nor a process it would wait for
    std::sort(slots.begin(), slots.end(), [](const SwapService& a, const SwapService& b) { return a.name < b.name; });
    ServiceProcesses p("/nonexistent/nexus-server", [] { return std::string("/nonexistent/leases"); });
    p.adopt(slots);
    CHECK(p.snapshot() == slots);
    // Taken back, nothing starts on its own account: what is desired and adopted stays as it is on configure().
    std::vector<ManagedService> desired;
    for (const SwapService& s : slots)
        if (s.desired) desired.push_back(*s.desired);
    std::vector<SwapService> beforeConfigure = p.snapshot();
    p.configure(desired, 0);
    std::vector<SwapService> afterConfigure = p.snapshot();
    // The slot no longer desired ("old") stays until its helper is collected; the desired one is untouched.
    CHECK(afterConfigure.size() == beforeConfigure.size());
    for (std::size_t i = 0; i < afterConfigure.size() && i < beforeConfigure.size(); ++i)
        if (afterConfigure[i].desired) CHECK(afterConfigure[i] == beforeConfigure[i]);
    // adopt() replaces what was held.
    p.adopt({});
    CHECK(p.snapshot().empty());
}

} // namespace

int main(int argc, char** argv) {
    struct Group {
        const char* name;
        void (*run)();
    };
    const Group groups[] = {{"codec", testCodec}, {"refusals", testRefusals}, {"reader", testReader},
                            {"supervisor", testSupervisor}, {"services", testServices}};
    bool ran = false;
    for (const Group& g : groups) {
        if (argc > 1 && std::strcmp(argv[1], g.name) != 0) continue;
        g.run();
        ran = true;
    }
    if (!ran) {
        std::fprintf(stderr, "swap_record_test: no group %s\n", argc > 1 ? argv[1] : "");
        return 2;
    }
    if (failures != 0) {
        std::fprintf(stderr, "swap_record_test: %d check(s) failed\n", failures);
        return 1;
    }
    std::printf("swap_record_test: ok\n");
    return 0;
}
