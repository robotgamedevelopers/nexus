// Unit tests of the driver supervisor (src/server/supervisor.h), by rule: starting a driver, turn numbers, prompts that
// wait, every protocol break that ends a driver, every deadline at its edges (one millisecond before, at, after), text
// gathering and splitting, the failed-start count, the credential, errors, stop, the AI taken out of ais.json
// and added back (alone and through the hub's reload), shutdown from every phase, and a restart's state. Logic only: no
// processes, no clock (the time is an argument, from 1000), no files.
//
//   supervisor_test           runs every group
//   supervisor_test <group>   runs one

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "accounts/registry.h"
#include "driver/protocol.h"
#include "server/supervisor.h"
#include "sync/bus_peer.h"
#include "sync/hub.h"

namespace {

using namespace nexus;
using namespace nexus::server;
using namespace nexus::driver;
using What = Effect::What;
using Kind = Command::Kind;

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
    c.maxFailedStarts = 3;
    c.maxEntryBytes = 10;
    c.limited = false;      // the tests of the limit set it; a Config is limited by default (testLimit)
    c.maxRecoveries = 0;    // the recover group turns recovery on (testRecover); the others test their own rule
    c.recoveryWindow = 1000;
    c.recoveryBackoff = {10, 30, 120};
    return c;
}

Supervisor make(sync::DriverState state = {}, Output* first = nullptr) {
    Output o;
    Supervisor s(config(), std::move(state), kStart, &o);
    if (first != nullptr) {
        *first = o;
    }
    return s;
}

std::vector<What> whats(const Output& o) {
    std::vector<What> w;
    for (const Effect& e : o.effects) {
        w.push_back(e.what);
    }
    return w;
}

std::vector<Kind> kinds(const Output& o) {
    std::vector<Kind> k;
    for (const Command& c : o.commands) {
        k.push_back(c.kind);
    }
    return k;
}

bool contains(const std::string& text, const std::string& part) {
    return text.find(part) != std::string::npos;
}

// The server messages an output writes.
std::vector<ServerMessage> written(const Output& o) {
    std::vector<ServerMessage> out;
    for (const Command& c : o.commands) {
        if (c.kind != Kind::Write) {
            continue;
        }
        CHECK(!c.line.empty() && c.line.back() == '\n');
        const auto d = decodeServerMessage(std::string_view(c.line).substr(0, c.line.size() - 1));
        CHECK(d.message.has_value());
        if (d.message) {
            out.push_back(*d.message);
        }
    }
    return out;
}

bool sends(const Output& o, std::uint64_t turn, const std::string& prompt) {
    const auto w = written(o);
    return w.size() == 1 && w[0] == ServerMessage(Send{turn, prompt});
}

// A supervisor whose driver said hello and holds turn 1 of `prompt` open.
Supervisor working(const std::string& prompt = "hi") {
    Supervisor s = make();
    s.prompt(prompt, kStart);
    s.message(Hello{1, "h"}, kStart + 1);
    CHECK(s.phase() == Phase::Working);
    return s;
}

// The end of a driver: its input closed and the phase.
bool ended(const Supervisor& s, const Output& o) {
    return s.phase() == Phase::Ending && s.stage() == Stage::Closed && !o.commands.empty() &&
        o.commands.back().kind == Kind::CloseInput;
}

// ---- start ----

void testStart() {
    Output first;
    Supervisor s = make({}, &first);
    CHECK(first.effects.empty() && first.commands.empty() && !first.durable);
    CHECK(s.phase() == Phase::None && !s.deadline() && !s.alive());

    Output o = s.prompt("hello", kStart);
    CHECK(whats(o) == std::vector<What>{What::Prompt});
    CHECK(o.effects[0].text == "hello" && entryKind(What::Prompt) == EntryKind::Person);
    CHECK(o.durable && s.state().waiting == std::vector<std::string>{"hello"});
    CHECK(kinds(o) == std::vector<Kind>{Kind::Start});
    CHECK((o.commands[0].argv == std::vector<std::string>{"drv", "--x", "--cwd", "/w"}));
    CHECK(s.phase() == Phase::Starting && s.deadline() == kStart + 100);

    o = s.message(Hello{1, "h"}, kStart + 5);
    CHECK(sends(o, 1, "hello"));
    CHECK(o.durable && s.state().nextTurn == 2 && s.state().openTurn == 1 && s.state().waiting.empty());
    CHECK(s.phase() == Phase::Working && !s.deadline() && s.openPrompt() == "hello");

    // A known session id is the start's --resume.
    sync::DriverState known;
    known.session = "s-1";
    known.sessionAccount = "";
    Supervisor r = make(known);
    o = r.prompt("x", kStart);
    CHECK((o.commands[0].argv == std::vector<std::string>{"drv", "--x", "--cwd", "/w", "--resume", "s-1"}));

    // configure() changes the next start's command.
    Supervisor c = make();
    c.configure({"other"}, "/v", "elsewhere", kStart);
    o = c.prompt("x", kStart);
    CHECK((o.commands[0].argv == std::vector<std::string>{"other", "--cwd", "/v"}));
}

// ---- turns ----

void testTurns() {
    Supervisor s = working("one");
    Output o = s.message(Done{1, Outcome::Ok, std::nullopt, std::nullopt}, kStart + 2);
    CHECK(s.phase() == Phase::Idle && s.state().openTurn == 0 && o.durable && s.finished());
    CHECK(o.commands.empty());
    o = s.prompt("two", kStart + 3);
    CHECK(whats(o) == std::vector<What>{What::Prompt});
    CHECK(sends(o, 2, "two"));     // to the idle driver at once: no start
    CHECK(s.state().nextTurn == 3);

    // Numbers continue from the durable state, never from 1.
    sync::DriverState later;
    later.nextTurn = 7;
    Supervisor r = make(later);
    r.prompt("x", kStart);
    o = r.message(Hello{1, "h"}, kStart);
    CHECK(sends(o, 7, "x") && r.state().nextTurn == 8);

    // A driver that exits mid-turn: the turn is cut and never sent again; the next prompt is the next number.
    Supervisor e = working("lost");
    o = e.exited("exited with status 1", kStart + 5);
    CHECK((whats(o) == std::vector<What>{What::Notice, What::Cut}));
    CHECK(contains(o.effects[0].text, "exited with status 1") && o.effects[1].turn == 1);
    CHECK(contains(o.effects[1].text, "unknown") && e.state().openTurn == 0 && e.state().waiting.empty());
    CHECK(o.commands.empty() && e.phase() == Phase::None);
    o = e.prompt("again", kStart + 6);
    CHECK(kinds(o) == std::vector<Kind>{Kind::Start});
    o = e.message(Hello{1, "h"}, kStart + 7);
    CHECK(sends(o, 2, "again"));
}

// ---- waiting ----

void testWaiting() {
    Supervisor s = working("one");
    Output o = s.prompt("two", kStart + 2);
    CHECK(whats(o) == std::vector<What>{What::Prompt} && o.commands.empty());
    o = s.prompt("three", kStart + 3);
    CHECK(o.commands.empty() && s.state().waiting.size() == 2);
    // In order, each when the turn before is done.
    o = s.message(Done{1, Outcome::Ok, std::nullopt, std::nullopt}, kStart + 5);
    CHECK(sends(o, 2, "two"));
    o = s.message(Done{2, Outcome::Ok, std::nullopt, std::nullopt}, kStart + 6);
    CHECK(sends(o, 3, "three"));

    // Prompts wait while the driver starts.
    Supervisor t = make();
    t.prompt("a", kStart);
    o = t.prompt("b", kStart);
    CHECK(o.commands.empty() && t.state().waiting.size() == 2);

    // A prompt that cannot be a protocol line (not UTF-8) is refused before it waits.
    Supervisor u = make();
    o = u.prompt("bad \xff", kStart);
    CHECK(whats(o) == std::vector<What>{What::Notice} && o.commands.empty() && u.state().waiting.empty());
    CHECK(contains(o.effects[0].text, "was not sent"));
}

// No limit on what waits for a busy AI (Glenn, 2026-11-30: "There should be no limit of queued messages"): 100
// prompts sent while a turn runs, and 100 queued, each 400 bytes (40,000 bytes, past the 32 KiB the old limit held),
// none refused, and each written in order as the turn before it is done.
void testWaitingUnbounded() {
    constexpr std::uint64_t kCount = 100;
    for (const bool queue : {false, true}) {
        Supervisor s = working("one");
        std::vector<std::string> texts;
        std::size_t bytes = 0;
        for (std::uint64_t i = 0; i < kCount; ++i) {
            std::string text = (queue ? "q" : "p") + std::to_string(i + 1) + " ";
            text.resize(400, 'x');
            bytes += text.size();
            const Output o = queue ? s.queued(text, kStart + 2) : s.prompt(text, kStart + 2);
            const std::vector<What> w = whats(o);
            CHECK(o.commands.empty() && std::count(w.begin(), w.end(), What::Notice) == 0);
            texts.push_back(std::move(text));
        }
        CHECK(bytes > 32 * 1024);
        CHECK((queue ? s.queue().size() : s.state().waiting.size()) == kCount);
        for (std::uint64_t i = 0; i < kCount; ++i) {
            const Output o = s.message(Done{i + 1, Outcome::Ok, std::nullopt, std::nullopt}, kStart + 3 + i);
            const std::vector<What> w = whats(o);
            CHECK(sends(o, i + 2, texts[i]) && std::count(w.begin(), w.end(), What::Notice) == 0);
        }
        CHECK(s.state().waiting.empty() && s.queue().empty() && s.state().openTurn == kCount + 1);
    }
}

// ---- protocol: what ends a driver ----

void testProtocol() {
    // Anything but hello first.
    const std::vector<DriverMessage> early = {Text{1, "x"}, Session{"s"}, Credential{Billing::Subscription, ""},
        Error{"c", "f", std::nullopt, ErrorCode::Other}, Done{1, Outcome::Ok, std::nullopt, std::nullopt}};
    for (const DriverMessage& m : early) {
        Supervisor s = make();
        s.prompt("x", kStart);
        Output o = s.message(m, kStart + 1);
        CHECK(ended(s, o) && whats(o) == std::vector<What>{What::Notice});
        CHECK(contains(o.effects[0].text, "before its hello"));
        CHECK(s.state().waiting.size() == 1);   // the prompt was never written: it waits for the next driver
    }
    // A protocol this server does not speak.
    {
        Supervisor s = make();
        s.prompt("x", kStart);
        Output o = s.message(Hello{2, "h"}, kStart + 1);
        CHECK(ended(s, o) && contains(o.effects[0].text, "version 2"));
    }
    // A second hello; a message of a turn not open; a second done. Each cuts the open turn.
    const std::vector<DriverMessage> breaks = {Hello{1, "h"}, Text{2, "x"}, TextEnd{2}, Tool{3, "n", "s"},
        Done{2, Outcome::Ok, std::nullopt, std::nullopt}};
    for (const DriverMessage& m : breaks) {
        Supervisor s = working();
        Output o = s.message(m, kStart + 2);
        CHECK(ended(s, o) && (whats(o) == std::vector<What>{What::Notice, What::Cut}));
        CHECK(contains(o.effects[0].text, "breaks the driver protocol"));
    }
    {
        Supervisor s = working();
        s.message(Done{1, Outcome::Ok, std::nullopt, std::nullopt}, kStart + 2);
        Output o = s.message(Done{1, Outcome::Ok, std::nullopt, std::nullopt}, kStart + 3);
        CHECK(ended(s, o) && whats(o) == std::vector<What>{What::Notice});
        CHECK(contains(o.effects[0].text, "with no turn open"));
    }
    // An error of a turn not open is dropped; an unknown kind is skipped.
    {
        Supervisor s = working();
        Output o = s.message(Error{"c", "f", 9, ErrorCode::Protocol}, kStart + 2);
        CHECK(o.effects.empty() && o.commands.empty() && s.phase() == Phase::Working);
        o = s.message(Unknown{"later"}, kStart + 3);
        CHECK(o.effects.empty() && o.commands.empty() && s.phase() == Phase::Working);
    }
    // A refused line, or a pipe closing.
    {
        Supervisor s = working();
        Output o = s.refused("line 2: not JSON", kStart + 2);
        CHECK(ended(s, o) && contains(o.effects[0].text, "line 2: not JSON"));
        Supervisor t = working();
        o = t.closed("output", kStart + 2);
        CHECK(ended(t, o) && contains(o.effects[0].text, "closed its output"));
    }
    // Once ending, whatever the driver says is dropped, and nothing more ends it.
    {
        Supervisor s = working();
        s.refused("x", kStart + 2);
        for (const DriverMessage& m : breaks) {
            Output o = s.message(m, kStart + 3);
            CHECK(o.effects.empty() && o.commands.empty());
        }
        Output o = s.refused("y", kStart + 3);
        CHECK(o.effects.empty() && o.commands.empty());
        o = s.message(Text{1, "late"}, kStart + 3);
        CHECK(o.effects.empty());
    }
    // Nothing reaches a supervisor with no driver.
    {
        Supervisor s = make();
        Output o = s.message(Text{1, "x"}, kStart);
        CHECK(o.effects.empty() && o.commands.empty());
        o = s.exited("exited with status 0", kStart);
        CHECK(o.effects.empty() && o.commands.empty() && s.failedStarts() == 0);
    }
}

// ---- deadlines, each one millisecond before, at, and after ----

void testDeadlines() {
    // hello: 100 from the start.
    for (Millis at : {kStart + 100, kStart + 101}) {
        Supervisor s = make();
        s.prompt("x", kStart);
        Output o = s.tick(kStart + 99);
        CHECK(o.effects.empty() && o.commands.empty() && s.phase() == Phase::Starting);
        o = s.tick(at);
        CHECK(ended(s, o) && contains(o.effects[0].text, "did not say hello within 0.1 s"));
    }
    // stop: 200 from the stop.
    for (Millis at : {kStart + 300, kStart + 301}) {
        Supervisor s = working();
        s.stop(kStart + 100);
        CHECK(s.deadline() == kStart + 300);
        Output o = s.tick(kStart + 299);
        CHECK(o.effects.empty() && s.phase() == Phase::Stopping);
        o = s.tick(at);
        CHECK(ended(s, o) && (whats(o) == std::vector<What>{What::Notice, What::Cut}));
        CHECK(contains(o.effects[0].text, "did not end the stopped turn"));
    }
    // ending: TERM 50 after the input closed, KILL 60 after TERM, then no deadline.
    {
        Supervisor s = working();
        s.refused("x", kStart + 10);
        CHECK(s.deadline() == kStart + 60);
        CHECK(s.tick(kStart + 59).commands.empty());
        Output o = s.tick(kStart + 60);
        CHECK(kinds(o) == std::vector<Kind>{Kind::Terminate} && s.stage() == Stage::Termed);
        CHECK(s.deadline() == kStart + 120);
        CHECK(s.tick(kStart + 119).commands.empty());
        o = s.tick(kStart + 121);
        CHECK(kinds(o) == std::vector<Kind>{Kind::Kill} && s.stage() == Stage::Killed && !s.deadline());
        CHECK(s.tick(kStart + 100000).commands.empty());
    }
    // A working turn has no deadline, however long it runs.
    {
        Supervisor s = working();
        CHECK(!s.deadline());
        Output o = s.tick(kStart + 1000ull * 60 * 60 * 24);
        CHECK(o.effects.empty() && o.commands.empty() && s.phase() == Phase::Working);
        s.message(Done{1, Outcome::Ok, std::nullopt, std::nullopt}, kStart + 3);
        CHECK(!s.deadline());   // nor an idle driver
    }
}

// ---- text ----

void testText() {
    // Deltas gather into one entry at text-end.
    {
        Supervisor s = working();
        CHECK(s.message(Text{1, "Let "}, kStart + 2).effects.empty());
        s.message(Text{1, "me."}, kStart + 3);
        CHECK(s.gathering());
        Output o = s.message(TextEnd{1}, kStart + 4);
        CHECK(whats(o) == std::vector<What>{What::Reply} && o.effects[0].text == "Let me." && o.effects[0].turn == 1);
        CHECK(!s.gathering() && entryKind(What::Reply) == EntryKind::AI);
        // An empty block adds nothing.
        CHECK(s.message(TextEnd{1}, kStart + 5).effects.empty());
    }
    // Past the entry limit (10 bytes here), split between characters: "é" is two bytes.
    {
        Supervisor s = working();
        const std::string text = "ab\xc3\xa9\xc3\xa9\xc3\xa9\xc3\xa9\xc3\xa9xyz";     // 2 + 10 + 3 bytes
        s.message(Text{1, text.substr(0, 4)}, kStart + 2);
        Output o = s.message(Text{1, text.substr(4)}, kStart + 3);
        CHECK(whats(o) == std::vector<What>{What::Reply});      // a full entry goes in as soon as there is one
        CHECK(o.effects[0].text == "ab\xc3\xa9\xc3\xa9\xc3\xa9\xc3\xa9");
        o = s.message(TextEnd{1}, kStart + 4);
        CHECK(whats(o) == std::vector<What>{What::Reply} && o.effects[0].text == "\xc3\xa9xyz");
    }
    // A tool: the text before it first, then one line, cut to the limit.
    {
        Supervisor s = working();
        s.message(Text{1, "a"}, kStart + 2);
        Output o = s.message(Tool{1, "Bash", "ls"}, kStart + 3);
        CHECK((whats(o) == std::vector<What>{What::Reply, What::Tool}) && o.effects[1].text == "Bash: ls");
        o = s.message(Tool{1, "Bash", "ls -la src"}, kStart + 4);
        CHECK(o.effects[0].text == "Bash: ls -" && entryKind(What::Tool) == EntryKind::Tool);
    }
    // A cut keeps the text gathered, before the notice.
    {
        Supervisor s = working();
        s.message(Text{1, "half"}, kStart + 2);
        Output o = s.exited("was killed by signal 9", kStart + 3);
        CHECK((whats(o) == std::vector<What>{What::Reply, What::Notice, What::Cut}) && o.effects[0].text == "half");
    }
    // done: the text, then for a stopped turn a notice, and the cost.
    {
        Supervisor s = working();
        s.message(Text{1, "part"}, kStart + 2);
        Output o = s.message(Done{1, Outcome::Stopped, 0.5, std::nullopt}, kStart + 3);
        CHECK((whats(o) == std::vector<What>{What::Reply, What::Stopped}) && o.sessionCostUsd == 0.5);
        CHECK(entryKind(What::Stopped) == EntryKind::Notice);
        // No "Stopped." line for the person: the cursor going idle says it, and the server log has "turn stopped"
        // (AGENTS.md "The server writes nothing of its own into a conversation"). Red with Stopped shown again.
        CHECK(!shownInTranscript(o.effects[1]));
    }
}

// ---- failed starts ----

void testFailedStarts() {
    Supervisor s = make();
    s.prompt("x", kStart);
    for (int i = 1; i <= 3; ++i) {
        Output o = s.exited("exited with status 2", kStart + Millis(i));
        CHECK(s.failedStarts() == i);
        if (i < 3) {
            CHECK(kinds(o) == std::vector<Kind>{Kind::Start});     // tried again
        } else {
            CHECK(o.commands.empty() && s.held() && s.phase() == Phase::None);
            CHECK((whats(o) == std::vector<What>{What::Notice, What::Notice}));
            CHECK(contains(o.effects[1].text, "after 3 failed starts") && contains(o.effects[1].text, "status 2"));
            CHECK(contains(o.effects[1].text, "`drv`") && contains(o.effects[1].text, "the test's table"));
        }
    }
    CHECK(s.state().waiting.size() == 1);   // still waiting
    CHECK(s.tick(kStart + 100000).commands.empty());
    // The next prompt tries again, from a count of 0.
    Output o = s.prompt("y", kStart + 10);
    CHECK(kinds(o) == std::vector<Kind>{Kind::Start} && !s.held() && s.failedStarts() == 0);

    // A hello timeout's end counts too; the driver's own fix is in the notice.
    Supervisor t = make();
    t.prompt("x", kStart);
    t.message(Hello{1, "h"}, kStart);
    t.message(Done{1, Outcome::Ok, std::nullopt, std::nullopt}, kStart);
    // A driver that finished a turn and then exits is not a failed start.
    t.exited("exited with status 0", kStart + 1);
    CHECK(t.failedStarts() == 0);
    t.prompt("y", kStart + 2);
    t.tick(kStart + 102);
    t.exited("exited with status 0", kStart + 103);
    CHECK(t.failedStarts() == 1 && t.phase() == Phase::Starting);   // "y" still waits: started again
    // A driver that says hello, reports it cannot work, and exits: the prompt it was sent is cut, and the next prompt
    // starts the next try, until the hold. (A driver that reports no credential holds at once: the credential
    // group.)
    for (Millis at = kStart + 200; t.failedStarts() < 3; at += 10) {
        if (t.phase() == Phase::None) {
            t.prompt("z", at);
        }
        t.message(Hello{1, "h"}, at + 1);
        t.message(Error{"no login", "run login", std::nullopt, ErrorCode::Harness}, at + 2);
        o = t.exited("exited with status 1", at + 3);
    }
    CHECK(t.held() && contains(o.effects.back().text, "The last: no login. run login."));
}

// ---- sign-in: the secret dialog stored the account's login (Supervisor.tla SignIn) ----

bool hasArgs(const Output& o, const std::vector<std::string>& args) {
    for (const Command& c : o.commands) {
        if (c.kind == Kind::Start &&
                std::search(c.argv.begin(), c.argv.end(), args.begin(), args.end()) != c.argv.end()) {
            return true;
        }
    }
    return false;
}

// A session held for want of a credential starts its driver for the prompt waiting the moment the login arrives,
// without a restart or another prompt; so does one held by failed starts, from a count of 0. One not held is left as
// it is.
// Why a driver is down, and an admin's start (rough edge re-8ef092a8, 2026-12-04: Stella shown "driver down since
// 00:27:40Z" with no cause, and no AI could do anything; Supervisor.tla AdminStart, AdminNeverPastSignIn).
void testAdminStart() {
    {
        // No login: the reason names the account and says only the person can sign in; the last driver's end says how
        // and why it ended; an admin's start does nothing at all, and asks for no login.
        Supervisor s = working();
        s.prompt("waits", kStart + 2);
        s.message(Error{"not signed in", "sign in", 1, ErrorCode::NoCredential}, kStart + 3);
        s.message(Done{1, Outcome::Error, std::nullopt, std::nullopt}, kStart + 3);
        s.exited("exited with status 0", kStart + 4);
        CHECK(s.signInHeld() && s.shownActivity() == sync::Activity::Down);
        CHECK(s.downWhy().find("needs a sign-in") != std::string::npos);
        CHECK(s.downWhy().find("only the person") != std::string::npos);
        CHECK(s.lastEnd().exit == "exited with status 0");
        CHECK(s.lastEnd().why == "its harness had no login it can use");
        CHECK(!s.adminStartable());
        Output o = s.adminStart(kStart + 5);
        CHECK(o.commands.empty() && o.effects.empty() && s.held() && s.signInHeld() && s.phase() == Phase::None);
        // The person's sign-in lifts it, and the hold for a sign-in with it.
        o = s.signedIn(kStart + 6);
        CHECK(!s.held() && !s.signInHeld() && kinds(o) == std::vector<Kind>{Kind::Start});
    }
    for (Billing b : {Billing::ApiKey, Billing::None}) {
        // A credential with none is a sign-in's hold; an API key is not (signing in cannot take it away), and an admin's
        // start may lift it as the person's next prompt would.
        Supervisor s = working();
        s.message(Credential{b, ""}, kStart + 2);
        s.exited("exited with status 0", kStart + 3);
        CHECK(s.held() && s.signInHeld() == (b == Billing::None));
        CHECK(s.adminStartable() == (b == Billing::ApiKey));
        CHECK(s.lastEnd().why.find(b == Billing::ApiKey ? "API key" : "no login") != std::string::npos);
    }
    {
        // Failed starts held back: the reason says so with the last cause; an admin's start lifts the hold, and the
        // prompt that waits goes on, as the person's next prompt would make it.
        Supervisor s = make();
        s.prompt("x", kStart);
        for (int i = 0; i < 3; ++i) s.exited("could not be started: no such file", kStart + 1);
        CHECK(s.held() && !s.signInHeld() && s.shownActivity() == sync::Activity::Down);
        CHECK(s.downWhy().find("stopped starting its driver after 3 failed starts") != std::string::npos);
        CHECK(s.downWhy().find("no such file") != std::string::npos);
        CHECK(s.adminStartable());
        Output o = s.adminStart(kStart + 2);
        CHECK(!s.held() && s.failedStarts() == 0 && kinds(o) == std::vector<Kind>{Kind::Start});
        CHECK(s.shownActivity() != sync::Activity::Down && s.downWhy().empty());
    }
    {
        // A driver that ended by itself, with the recoveries spent: red, with the cause. An admin's start clears it and,
        // with nothing waiting, starts nothing: the AI shows idle, and its next prompt starts its driver.
        Config c = config();
        c.maxRecoveries = 0;
        Output o;
        Supervisor s(c, {}, kStart, &o);
        s.prompt("go", kStart);
        s.message(Hello{1, "h"}, kStart + 1);
        s.exited("killed by signal 9", kStart + 2);
        CHECK(s.crashed() && s.shownActivity() == sync::Activity::Down);
        CHECK(s.lastEnd().exit == "killed by signal 9" && s.lastEnd().why.find("by itself") != std::string::npos);
        CHECK(s.downWhy().find("its driver failed") != std::string::npos);
        o = s.adminStart(kStart + 3);
        CHECK(o.commands.empty() && !s.crashed() && s.activity() == sync::Activity::Idle && s.downWhy().empty());
        // Told once, first of its next send, who started it and why it was down.
        s.noteStartedBy("rowan asked nexus to start your driver again. It was down: its driver failed.");
        o = s.prompt("next", kStart + 4);
        o = s.message(Hello{1, "h"}, kStart + 5);
        bool told = false;
        for (const Command& cmd : o.commands)
            told = told || (cmd.kind == Kind::Write && cmd.line.find("[nexus: rowan asked nexus to start your driver "
                                                                     "again.") != std::string::npos);
        CHECK(told);
    }
    {
        // A turn that ended in an error: down with its cause; not startable while the server stops, nor with no
        // driver configured; a retirement at idle is no down at all, and its end says why.
        Config c = config();
        c.maxRecoveries = 0;
        Output o;
        Supervisor s(c, {}, kStart, &o);
        s.prompt("go", kStart);
        s.message(Hello{1, "h"}, kStart + 1);
        s.message(Error{"The harness failed", "", 1, ErrorCode::Harness}, kStart + 2);
        s.message(Done{1, Outcome::Error, std::nullopt, std::nullopt}, kStart + 2);
        CHECK(s.turnErrored() && s.downWhy().find("its last turn ended in an error") != std::string::npos);
        CHECK(s.adminStartable());
        s.setAccount("other", kStart + 3);   // the driver under the old account is retired at idle
        s.exited("exited with status 0", kStart + 4);
        CHECK(s.lastEnd().why.find("retired at idle") != std::string::npos);
        s.shutdown(kStart + 5);
        CHECK(!s.adminStartable() && s.adminStart(kStart + 6).commands.empty() && s.turnErrored());
    }
    {
        // Idle is not down: nothing to start, no reason.
        Supervisor s = working();
        s.message(Done{1, Outcome::Ok, std::nullopt, std::nullopt}, kStart + 2);
        CHECK(s.shownActivity() == sync::Activity::Idle && s.downWhy().empty() && !s.adminStartable());
    }
    {
        // The hold for a sign-in survives a swap (Snapshot, the swap record): an admin's start after it still does
        // nothing.
        Supervisor s = working();
        s.message(Credential{Billing::None, ""}, kStart + 2);
        s.exited("exited with status 0", kStart + 3);
        Supervisor a = Supervisor::adopt(config(), s.snapshot());
        CHECK(a.signInHeld() && !a.adminStartable());
    }
}

// The person's restart (/restart, `nexus-server restart-ai`; Supervisor.tla PersonRestart, RestartLeavesBlankSlate,
// RestartStartsUnlessItCannot, RestartRelaunches). Never refused (the owner, 2026-12-11: "Just. Restart."), and the
// person's stop first, its own code (Supervisor::blankStep; "both should clear everything"): what waits and what is
// queued are dropped, the work stopped. Idle: the driver is ended quietly and started again with nothing to send, on
// --resume of the same harness session. Mid-turn: the turn stopped, the driver ended at its done and started again.
// Child agents or the harness's own work: ended with the driver at once. Down, held after failed starts or for a
// sign-in: the holds lift and a driver starts. Stopped: a new driver, and no turn opens. No driver can start (none
// configured, the server stopping): what runs ends, no start is owed, and it says why. Whether the AI is stopped after
// it is the hub's (server_unit_notes restartMakesABlankSlate, restartAiKeepsThePersonsStop).
void testPersonRestart() {
    const auto startArgv = [](const Output& o) {
        for (const Command& c : o.commands)
            if (c.kind == Kind::Start) return c.argv;
        return std::vector<std::string>{};
    };
    const std::vector<std::string> resume{"--resume", "s-7"};
    const auto resumes = [&](const Output& o) {
        const auto argv = startArgv(o);
        return std::search(argv.begin(), argv.end(), resume.begin(), resume.end()) != argv.end();
    };
    {
        // Idle: ended, then started again on --resume of the same harness session, and idle after its hello.
        Supervisor s = working();
        s.message(Session{"s-7"}, kStart + 2);
        s.message(Done{1, Outcome::Ok, std::nullopt, std::nullopt}, kStart + 3);
        CHECK(s.phase() == Phase::Idle && s.restartCannotStart().empty());
        const std::size_t next = s.state().nextTurn;
        Output o = s.restart(kStart + 4);
        CHECK(ended(s, o) && s.retiring() && s.relaunchOwed() && o.effects.empty() && written(o).empty());
        o = s.exited("exited with status 0", kStart + 5);
        CHECK(kinds(o) == std::vector<Kind>{Kind::Start} && !s.relaunchOwed() && s.failedStarts() == 0 && resumes(o));
        CHECK(s.lastEnd().why.find("the person's restart") != std::string::npos);
        o = s.message(Hello{1, "h"}, kStart + 6);
        CHECK(s.phase() == Phase::Idle && written(o).empty() && s.state().nextTurn == next && o.effects.empty());
    }
    {
        // Mid-turn, with a prompt waiting and one queued: the person's stop first (the blank slate: the turn stopped,
        // what waited and what was queued dropped), its driver ended at its done and started again, sent nothing.
        Supervisor s = working("go");
        s.message(Session{"s-7"}, kStart + 2);
        s.prompt("next", kStart + 2);
        s.queued("later", kStart + 2);
        Output o = s.restart(kStart + 3);
        CHECK(written(o) == std::vector<ServerMessage>{ServerMessage(Stop{1})} && s.phase() == Phase::Stopping);
        CHECK(s.relaunchOwed() && s.restartEnds());
        CHECK(s.state().waiting.empty() && s.queue().empty() && o.taken == 1);
        o = s.message(Done{1, Outcome::Stopped, std::nullopt, std::nullopt}, kStart + 4);
        CHECK(ended(s, o) && !s.restartEnds() && s.state().openTurn == 0 && s.state().waiting.empty());
        o = s.exited("exited with status 0", kStart + 5);
        CHECK(kinds(o) == std::vector<Kind>{Kind::Start} && resumes(o) && s.failedStarts() == 0);
        o = s.message(Hello{1, "h"}, kStart + 6);
        CHECK(written(o).empty() && s.state().openTurn == 0);
    }
    {
        // A driver that ignores the stop: killed on the stop's deadlines and started again all the same.
        Supervisor s = working();
        s.restart(kStart + 2);
        Output o = s.tick(kStart + 2 + 10000);
        for (int i = 0; i < 4 && s.phase() != Phase::None; ++i) o = s.tick(kStart + 2 + 10000 * (i + 2));
        o = s.exited("killed by signal 9", kStart + 60000);
        CHECK(kinds(o) == std::vector<Kind>{Kind::Start} && !s.relaunchOwed());
    }
    {
        // Child agents running after the turn: ended with the driver at once; started again.
        Supervisor s = working();
        s.message(ChildAgents{2}, kStart + 2);
        s.message(Done{1, Outcome::Ok, std::nullopt, std::nullopt}, kStart + 3);
        Output o = s.restart(kStart + 4);
        CHECK(ended(s, o) && s.relaunchOwed());
        o = s.exited("exited with status 0", kStart + 5);
        CHECK(kinds(o) == std::vector<Kind>{Kind::Start});
    }
    {
        // Starting: the prompt it was for dropped (the blank slate), the starting driver ended, and a new one started.
        Supervisor s = make();
        s.prompt("go", kStart);
        Output o = s.restart(kStart + 1);
        CHECK(ended(s, o) && s.state().waiting.empty());
        o = s.exited("exited with status 0", kStart + 2);
        CHECK(kinds(o) == std::vector<Kind>{Kind::Start} && s.failedStarts() == 0);
    }
    {
        // Down, held after failed starts with a prompt waiting: the hold lifts and a driver starts for it.
        Supervisor s = make();
        s.prompt("x", kStart);
        for (int i = 0; i < 3; ++i) s.exited("could not be started: no such file", kStart + 1);
        CHECK(s.held());
        Output o = s.restart(kStart + 2);
        CHECK(!s.held() && s.failedStarts() == 0 && kinds(o) == std::vector<Kind>{Kind::Start});
    }
    {
        // Held for a sign-in: the person's restart is their own act; the hold lifts and a driver starts, which fails
        // as any start does if the login is still missing.
        Supervisor s = working();
        s.message(Credential{Billing::None, ""}, kStart + 2);
        s.exited("exited with status 0", kStart + 3);
        CHECK(s.signInHeld());
        Output o = s.restart(kStart + 4);
        CHECK(!s.signInHeld() && !s.held() && kinds(o) == std::vector<Kind>{Kind::Start});
    }
    {
        // No driver alive and nothing down: one is started, with nothing to send.
        Supervisor s = make();
        Output o = s.restart(kStart);
        CHECK(kinds(o) == std::vector<Kind>{Kind::Start});
        o = s.message(Hello{1, "h"}, kStart + 1);
        CHECK(written(o).empty() && s.phase() == Phase::Idle);
    }
    {
        // Stopped by the person: a new driver, and nothing opens a turn; what the person queued stays queued.
        bool stopped = false;
        Config c = config();
        c.stopped = [&stopped] { return stopped; };
        Output o;
        Supervisor s(c, {}, kStart, &o);
        s.prompt("go", kStart);
        s.message(Hello{1, "h"}, kStart + 1);
        s.message(Done{1, Outcome::Ok, std::nullopt, std::nullopt}, kStart + 2);
        stopped = true;
        o = s.restart(kStart + 3);
        CHECK(ended(s, o));
        o = s.exited("exited with status 0", kStart + 4);
        CHECK(kinds(o) == std::vector<Kind>{Kind::Start});
        o = s.message(Hello{1, "h"}, kStart + 5);
        CHECK(written(o).empty() && s.state().openTurn == 0 && s.phase() == Phase::Idle);
    }
    {
        // No driver can start (the server stopping, or none configured): what runs still ends, no start is owed, and
        // the cause is said.
        Supervisor s = working();
        s.message(Done{1, Outcome::Ok, std::nullopt, std::nullopt}, kStart + 2);
        s.shutdown(kStart + 3);
        CHECK(s.restartCannotStart() == "nexus-server is stopping");
        s.restart(kStart + 4);
        CHECK(!s.relaunchOwed());
        Supervisor u = working();
        u.message(Done{1, Outcome::Ok, std::nullopt, std::nullopt}, kStart + 2);
        u.configure({}, "/work", "test", kStart + 3);
        CHECK(u.restartCannotStart() == "the drivers file gives it no driver");
        Output o = u.restart(kStart + 4);
        CHECK(!u.relaunchOwed() && (u.phase() == Phase::Ending || u.phase() == Phase::None));
    }
    const auto said = [](const Output& o, const std::string& part) {
        for (const Effect& e : o.effects)
            if (e.what == What::Notice && e.text.find(part) != std::string::npos) return true;
        return false;
    };
    {
        // Review of 06cebecc: the AI taken out of ais.json while the restart's stopped turn ends. The start it owed is
        // dropped once the old driver has gone, said as a failed start, and never left waiting (it held every swap).
        Supervisor s = working();
        s.restart(kStart + 2);
        s.setPresent(false, kStart + 3);
        s.message(Done{1, Outcome::Stopped, std::nullopt, std::nullopt}, kStart + 4);
        Output o = s.exited("exited with status 0", kStart + 5);
        CHECK(!s.relaunchOwed() && !s.restartEnds() && kinds(o).empty());
        CHECK(said(o, "restart could not start its driver: it is not in ais.json"));
        CHECK(s.takeRestartFailed() == "it is not in ais.json" && s.takeRestartFailed().empty());
    }
    {
        // Review of 06cebecc: the old driver says it has no login while its turn stops. The start is dropped, said, and
        // the hold for a sign-in stays (only the person's sign-in or prompt lifts it).
        Supervisor s = working();
        s.restart(kStart + 2);
        s.message(Credential{Billing::None, ""}, kStart + 3);
        s.message(Done{1, Outcome::Stopped, std::nullopt, std::nullopt}, kStart + 4);
        Output o = s.exited("exited with status 0", kStart + 5);
        CHECK(!s.relaunchOwed() && s.held() && kinds(o).empty() && said(o, "no login"));
    }
    {
        // Review of 06cebecc: out of credits with a reset ahead, after a server's start while the AI worked (its "Please
        // continue" waits for the reset). The restart starts the driver, and nothing reaches the account before the
        // reset; the "Please continue" was the server's own, which the person's stop drops, so none goes at the reset.
        Config c = config();
        c.account = "first";
        std::uint64_t wall = 1796090000ull * 1000;
        c.wallMs = [&wall] { return wall; };
        c.outAtStart = sync::Credits{true, 1796090400, "first"};
        sync::DriverState st;
        st.working = true;
        st.nextTurn = 3;
        st.session = "s-7";
        Output o;
        Supervisor s(c, st, kStart, &o);
        CHECK(s.held() && s.creditsHeld() && kinds(o).empty());
        o = s.restart(kStart + 1);
        CHECK(kinds(o) == std::vector<Kind>{Kind::Start} && s.held() && s.creditsHeld());
        o = s.message(Hello{1, "h"}, kStart + 2);
        CHECK(written(o).empty() && s.state().openTurn == 0);
        wall = 1796090401ull * 1000;
        o = s.tick(kStart + 3);
        CHECK(written(o).empty() && s.state().openTurn == 0);
    }
    {
        // Out of credits after a usage limit (rotationExhausted, a reset ahead), another AI's message sent then: the
        // restart starts a driver and sends it nothing before the reset.
        Config c = config();
        c.account = "first";
        c.autoAccount = false;
        std::uint64_t wall = 1796090000ull * 1000;
        c.wallMs = [&wall] { return wall; };
        Output o;
        Supervisor s(c, {}, kStart, &o);
        s.prompt("go", kStart);
        s.message(Hello{1, "h"}, kStart);
        s.message(Error{"usage limit reached", "wait", 1, ErrorCode::UsageLimit, 1796090400}, kStart);
        s.message(Done{1, Outcome::Error, std::nullopt, std::nullopt}, kStart);
        s.rotationExhausted();
        s.prompt("from the bus", kStart, false);
        CHECK(s.creditsHeld());
        o = s.restart(kStart + 1);
        if (s.phase() == Phase::Ending) o = s.exited("exited with status 0", kStart + 2);
        CHECK(kinds(o) == std::vector<Kind>{Kind::Start});
        o = s.message(Hello{1, "h"}, kStart + 3);
        CHECK(written(o).empty() && s.state().openTurn == 0 && s.creditsHeld());
    }
    {
        // A wake its harness held through the credits' hold goes with the restart, as the person's stop drops it.
        Config c = config();
        c.account = "first";
        c.autoAccount = false;
        std::uint64_t wall = 1796090000ull * 1000;
        c.wallMs = [&wall] { return wall; };
        Output o;
        Supervisor s(c, {}, kStart, &o);
        s.prompt("go", kStart);
        s.message(Hello{1, "h"}, kStart);
        s.message(Error{"usage limit reached", "wait", 1, ErrorCode::UsageLimit, 1796090400}, kStart);
        s.message(Done{1, Outcome::Error, std::nullopt, std::nullopt}, kStart);
        s.rotationExhausted();
        s.message(Wake{"1 sub-agent finished:\n- a: done"}, kStart + 1);
        CHECK(s.wakeHeld());
        s.restart(kStart + 2);
        s.exited("exited with status 0", kStart + 3);
        CHECK(!s.wakeHeld());
    }
    {
        // A driver that ignores the restart's stop: at the stop's deadline the turn is cut for the restart, with no
        // crash shown, no failure notice and no recovery owed, what was written into it dropped; the driver started
        // again after its exit.
        Supervisor s = working("go");
        s.restart(kStart + 2);
        Output o = s.tick(kStart + 2 + 200);
        bool cutForRestart = false, notice = false;
        for (const Effect& e : o.effects) {
            cutForRestart = cutForRestart || (e.what == What::Cut && e.text.find("ended by the restart") != std::string::npos);
            notice = notice || e.what == What::Notice;
        }
        CHECK(cutForRestart && !notice && !s.crashed() && !s.owed() && ended(s, o));
        o = s.exited("killed by signal 9", kStart + 2 + 400);
        CHECK(kinds(o) == std::vector<Kind>{Kind::Start} && s.shownActivity() != sync::Activity::Down);
    }
    {
        // The server stops while a restart's stopped turn runs: the next server tells the AI nothing of it (no working
        // mark), as the restart's own path tells nothing.
        Supervisor s = working();
        s.restart(kStart + 2);
        CHECK(s.state().working);
        s.shutdown(kStart + 3);
        CHECK(!s.state().working);
    }
    {
        // Review of 194646b1: the server stops mid-restart with child agents about. Idle with children (the restart
        // ending the driver at once), and mid-turn once the stopped turn ended (retire cleared restartEnd_) while they
        // live: either way the next server sends no "Please continue" for it.
        Supervisor s = working();
        s.message(ChildAgents{1}, kStart + 2);
        s.message(Done{1, Outcome::Ok, std::nullopt, std::nullopt}, kStart + 3);
        CHECK(s.state().working);           // the child agent keeps the mark
        s.restart(kStart + 4);
        CHECK(s.relaunchOwed() && !s.restartEnds());
        s.shutdown(kStart + 5);
        CHECK(!s.state().working);
        Supervisor u = working();
        u.restart(kStart + 2);
        u.message(ChildAgents{1}, kStart + 3);
        u.message(Done{1, Outcome::Stopped, std::nullopt, std::nullopt}, kStart + 4);
        CHECK(!u.restartEnds() && u.relaunchOwed() && u.phase() == Phase::Ending);
        u.shutdown(kStart + 5);
        CHECK(!u.state().working);
    }
    {
        // Review of 194646b1: the driver exits while the restart stops its turn. Ended for the restart: no crash shown,
        // no failure notice, no recovery owed (recoveries on here), and a new driver started.
        Config c = config();
        c.maxRecoveries = 2;
        Output o;
        Supervisor s(c, {}, kStart, &o);
        s.prompt("go", kStart);
        s.message(Hello{1, "h"}, kStart + 1);
        s.message(Text{1, "half"}, kStart + 1);
        s.restart(kStart + 2);
        o = s.exited("exited with status 1", kStart + 3);
        bool cut = false, notice = false;
        for (const Effect& e : o.effects) {
            cut = cut || (e.what == What::Cut && e.text.find("ended by the restart") != std::string::npos);
            notice = notice || e.what == What::Notice;
        }
        CHECK(cut && !notice && !s.crashed() && !s.owed() && s.state().openTurn == 0);
        CHECK(kinds(o) == std::vector<Kind>{Kind::Start} && s.lastEnd().why == "ended by the person's restart");
    }
    {
        // Review of 194646b1: `nexus-server restart-ai` (not the person's) never lifts a hold for a sign-in: nothing but
        // the person brings a sign-in card (re-8ef092a8). The start is said to have failed; the person's own /restart
        // lifts it and starts the driver.
        Supervisor s = working();
        s.message(Credential{Billing::None, ""}, kStart + 2);
        s.exited("exited with status 0", kStart + 3);
        CHECK(s.signInHeld());
        Output o = s.restart(kStart + 4, false);
        CHECK(s.signInHeld() && s.held() && kinds(o).empty() && !s.relaunchOwed());
        CHECK(s.takeRestartFailed().find("no login") != std::string::npos);
        o = s.restart(kStart + 5, true);
        CHECK(!s.signInHeld() && kinds(o) == std::vector<Kind>{Kind::Start});
    }
    {
        // Stopped, with another AI's message waiting: the restart's blank slate drops it (handed to the hub in
        // peerDropped, so its sender is told), its new driver is sent nothing; only the person's next prompt opens a
        // turn.
        bool stopped = false;
        Config c = config();
        c.stopped = [&stopped] { return stopped; };
        Output o;
        Supervisor s(c, {}, kStart, &o);
        s.prompt("go", kStart);
        s.message(Hello{1, "h"}, kStart + 1);
        s.message(Done{1, Outcome::Ok, std::nullopt, std::nullopt}, kStart + 2);
        stopped = true;
        s.prompt("from the bus", kStart + 2, false, false, true);
        CHECK(s.state().waiting.size() == 1);
        o = s.restart(kStart + 3);
        CHECK(o.peerDropped == std::vector<std::string>{"from the bus"} && s.state().waiting.empty());
        o = s.exited("exited with status 0", kStart + 4);
        CHECK(kinds(o) == std::vector<Kind>{Kind::Start});
        o = s.message(Hello{1, "h"}, kStart + 5);
        CHECK(written(o).empty() && s.state().openTurn == 0 && s.state().waiting.empty());
        o = s.tick(kStart + 6);
        CHECK(written(o).empty() && s.state().openTurn == 0);
        stopped = false;
        o = s.prompt("hi", kStart + 7);
        CHECK(s.state().openTurn != 0);
    }
    // Review of d61e2697: another AI's message written into the turn the restart stopped, never taken in, is dropped
    // with that turn however it ends: at its done (giveBack), and also when it is cut, its driver missing the stop's
    // deadline (restartCut) or exiting first (exited, restartCutTurn). Each path hands it to the hub in peerDropped, so
    // its sender is told DROPPED, never left reading DELIVERED (models/StopGrey.tla DroppedTold). Plant: drop the
    // peerDropped push from cutWritten and the two cut cases go red.
    const std::string bo = "Nexus message from bo (id nx-9-00000000000000000000000000000001)\nbo's note";
    const auto peerInTurn = [&](Output& o) {
        Supervisor s = make();
        s.prompt("go", kStart);
        s.message(Hello{1, "h", {"steer", "settled"}}, kStart + 1);
        s.bus(bo, kStart + 2);
        s.message(driver::Queue{1, {1}, {}}, kStart + 2);     // answered: queued, not taken in
        o = s.restart(kStart + 3);
        return s;
    };
    {
        // The harness misses the stop's deadline.
        Output o;
        Supervisor s = peerInTurn(o);
        CHECK(s.restartEnds() && s.phase() == Phase::Stopping && o.peerDropped.empty());
        o = s.tick(kStart + 3 + 200);
        CHECK(o.peerDropped == std::vector<std::string>{bo} && s.state().openTurn == 0 && !s.crashed());
        o = s.exited("killed by signal 9", kStart + 400);
        CHECK(o.peerDropped.empty() && kinds(o) == std::vector<Kind>{Kind::Start});
    }
    {
        // The harness exits before the stopped turn's done.
        Output o;
        Supervisor s = peerInTurn(o);
        o = s.exited("exited with status 1", kStart + 4);
        CHECK(o.peerDropped == std::vector<std::string>{bo} && s.state().openTurn == 0 && !s.crashed());
        CHECK(kinds(o) == std::vector<Kind>{Kind::Start});
    }
    {
        // The person's /stop (the blank slate, no restart): its stopped turn's driver misses the deadline, ended as a
        // failure as ever, and the message written into it is dropped and told all the same.
        Supervisor s = make();
        s.prompt("go", kStart);
        s.message(Hello{1, "h", {"steer", "settled"}}, kStart + 1);
        s.bus(bo, kStart + 2);
        s.blankSlate(kStart + 3);
        Output o = s.tick(kStart + 3 + 200);
        CHECK(o.peerDropped == std::vector<std::string>{bo} && s.state().openTurn == 0);
    }
    {
        // Review of d61e2697: held for a sign-in and by the credits' hold at once. `nexus-server restart-ai` (not the
        // person's) starts no driver past them: the sign-in's hold wins (Supervisor.tla AdminNeverPastSignIn, with ch).
        // The credits coming back lift the credits' hold alone. The person's own /restart lifts the sign-in's hold, and
        // its start goes past the credits' hold that is left. Plant: startDriver's creditsHeldOnly() back to
        // creditsHold_ and the first CHECK goes red.
        Config c = config();
        c.account = "first";
        c.autoAccount = false;
        std::uint64_t wall = 1796090000ull * 1000;
        c.wallMs = [&wall] { return wall; };
        Output o;
        Supervisor s(c, {}, kStart, &o);
        s.prompt("go", kStart);
        s.message(Hello{1, "h"}, kStart);
        s.message(Error{"usage limit reached", "wait", 1, ErrorCode::UsageLimit, 1796090400}, kStart);
        s.message(Done{1, Outcome::Error, std::nullopt, std::nullopt}, kStart);
        s.message(Credential{Billing::None, ""}, kStart + 1);
        s.exited("exited with status 0", kStart + 2);
        s.rotationExhausted();
        CHECK(s.signInHeld() && s.creditsHold() && s.held() && s.phase() == Phase::None);
        o = s.restart(kStart + 3, false);
        CHECK(kinds(o).empty() && !s.relaunchOwed() && s.signInHeld() && s.held());
        CHECK(s.takeRestartFailed().find("no login") != std::string::npos);
        o = s.tick(kStart + 4);
        CHECK(kinds(o).empty());
        o = s.restart(kStart + 5, true);
        CHECK(!s.signInHeld() && s.creditsHold() && kinds(o) == std::vector<Kind>{Kind::Start});
    }
    {
        // The credits coming back while a sign-in's hold stands: the credits' hold goes, the sign-in's stays.
        Config c = config();
        c.account = "first";
        c.autoAccount = false;
        std::uint64_t wall = 1796090000ull * 1000;
        c.wallMs = [&wall] { return wall; };
        Output o;
        Supervisor s(c, {}, kStart, &o);
        s.prompt("go", kStart);
        s.message(Hello{1, "h"}, kStart);
        s.message(Error{"usage limit reached", "wait", 1, ErrorCode::UsageLimit, 1796090400}, kStart);
        s.message(Done{1, Outcome::Error, std::nullopt, std::nullopt}, kStart);
        s.message(Credential{Billing::None, ""}, kStart + 1);
        s.exited("exited with status 0", kStart + 2);
        s.rotationExhausted();
        CHECK(s.signInHeld() && s.creditsHold());
        o = s.creditsAvailable("first", kStart + 3);
        CHECK(!s.creditsHold() && s.signInHeld() && s.held() && kinds(o).empty());
    }
}

void testSignIn() {
    for (Billing b : {Billing::ApiKey, Billing::None}) {
        Supervisor s = working();
        s.prompt("waits", kStart + 2);
        s.message(Credential{b, ""}, kStart + 3);
        s.exited("exited with status 0", kStart + 4);
        CHECK(s.held() && s.phase() == Phase::None && s.state().waiting.size() == 1);
        Output o = s.signedIn(kStart + 5);
        CHECK(!s.held() && s.failedStarts() == 0 && kinds(o) == std::vector<Kind>{Kind::Start});
        CHECK(s.state().waiting == std::vector<std::string>{"waits"});
    }
    {
        Supervisor s = make();
        s.prompt("x", kStart);
        for (int i = 0; i < 3; ++i) {
            s.exited("could not be started: no such file", kStart + 1);
        }
        CHECK(s.held() && s.failedStarts() == 3);
        Output o = s.signedIn(kStart + 2);
        CHECK(!s.held() && s.failedStarts() == 0 && kinds(o) == std::vector<Kind>{Kind::Start});
    }
    {
        // Held with nothing waiting: the hold lifts and nothing starts until a prompt.
        Supervisor s = working();
        s.message(Credential{Billing::None, ""}, kStart + 2);
        s.exited("exited with status 0", kStart + 3);
        CHECK(s.held() && s.state().waiting.empty());
        Output o = s.signedIn(kStart + 4);
        CHECK(!s.held() && o.commands.empty() && s.phase() == Phase::None);
    }
    // The driver started after a sign-in runs under the limit its AI's record gives the session (Config::limited,
    // kept by setLimited), as every driver start does: limited, `--limit cwd`; not, no --limit at all.
    for (const bool limited : {true, false}) {
        Config c = config();
        c.limited = limited;
        Output first;
        Supervisor s(c, {}, kStart, &first);
        s.prompt("first", kStart);
        s.prompt("waits", kStart + 1);
        s.message(Hello{1, "h", {"limit"}}, kStart + 2);
        s.message(Credential{Billing::None, ""}, kStart + 3);
        s.exited("exited with status 0", kStart + 4);
        CHECK(s.held());
        Output o = s.signedIn(kStart + 5);
        CHECK(kinds(o) == std::vector<Kind>{Kind::Start} && s.driverLimited() == limited);
        const bool flag = !o.commands.empty() && std::find(o.commands[0].argv.begin(), o.commands[0].argv.end(),
                                                           "--limit") != o.commands[0].argv.end();
        CHECK(!o.commands.empty() && flag == limited);
        CHECK(!limited || hasArgs(o, {"--limit", "cwd"}));
    }
    // Its AI's record changed while the session was held: the start after the sign-in takes the new limit.
    {
        Config c = config();
        c.limited = false;
        Output first;
        Supervisor s(c, {}, kStart, &first);
        s.prompt("first", kStart);
        s.prompt("waits", kStart + 1);
        s.message(Hello{1, "h", {"limit"}}, kStart + 2);
        s.message(Credential{Billing::None, ""}, kStart + 3);
        s.exited("exited with status 0", kStart + 4);
        s.setLimited(true, kStart + 5);
        Output o = s.signedIn(kStart + 6);
        CHECK(kinds(o) == std::vector<Kind>{Kind::Start} && hasArgs(o, {"--limit", "cwd"}) && s.driverLimited());
    }
    {
        // Not held: nothing changes.
        Supervisor s = working();
        Output o = s.signedIn(kStart + 2);
        CHECK(o.commands.empty() && o.effects.empty() && s.phase() == Phase::Working && !s.held());
        Supervisor idle = make();
        o = idle.signedIn(kStart);
        CHECK(o.commands.empty() && o.effects.empty() && idle.phase() == Phase::None);
    }
}

// ---- holds work: what a draining server waits for (Drivers::busy; Handover.tla Work) ----

// A driver starting, an open turn, and background agents after the turn has ended each hold the session's work; a
// session with none of them, and a driver that has exited, hold none.
void testHoldsWork() {
    Supervisor s = make();
    CHECK(!s.holdsWork());
    s.prompt("x", kStart);
    CHECK(s.phase() == Phase::Starting && s.holdsWork());
    s.message(Hello{1, "h"}, kStart + 1);
    CHECK(s.state().openTurn == 1 && s.holdsWork());
    s.message(ChildAgents{1}, kStart + 2);
    s.message(Done{1, Outcome::Ok, std::nullopt, std::nullopt}, kStart + 3);
    // The turn is done and the AI waits for the person, but a background agent still runs: the work is held.
    CHECK(s.phase() == Phase::Idle && s.state().openTurn == 0 && s.holdsWork());
    s.message(ChildAgents{0}, kStart + 4);
    CHECK(!s.holdsWork());
    s.message(ChildAgents{2}, kStart + 5);
    CHECK(s.holdsWork());
    // The driver ends: its agents with it (the count resets), so nothing is held.
    s.exited("exited with status 0", kStart + 6);
    CHECK(s.phase() == Phase::None && !s.holdsWork());
}

// ---- wake: sub-agents that outlived a turn finished (docs/driver-protocol.md, "Waking the AI") ----

// A wake with the driver idle opens the next turn for it at once, its send marked wake and nothing shown for it
// (no notice); one that crosses a send (a turn open) is dropped; a stop with no turn open while agents run stops the last
// turn, which ends them; with none running it writes nothing.
void testWake() {
    Supervisor s = working();
    s.message(ChildAgents{1}, kStart + 2);
    Output o = s.message(Wake{"Sub-agents finished."}, kStart + 3);
    CHECK(written(o).empty() && o.effects.empty());     // a turn is open: the wake is dropped
    s.message(Done{1, Outcome::Ok, std::nullopt, std::nullopt}, kStart + 4);
    CHECK(s.phase() == Phase::Idle);
    o = s.stop(kStart + 5);
    CHECK(written(o).size() == 1 && written(o)[0] == ServerMessage(Stop{1}));
    s.message(ChildAgents{0}, kStart + 6);
    o = s.stop(kStart + 7);
    CHECK(written(o).empty());
    o = s.message(Wake{"Sub-agents finished: hostname."}, kStart + 8);
    CHECK(written(o).size() == 1 && written(o)[0] == ServerMessage(Send{2, "Sub-agents finished: hostname.", true}));
    CHECK(whats(o).empty() && s.state().openTurn == 2);
    s.message(Done{2, Outcome::Ok, std::nullopt, std::nullopt}, kStart + 9);
    o = s.prompt("next", kStart + 10);
    CHECK(sends(o, 3, "next"));     // the person's own prompt is no wake
    {
        // Friend notes ready when the wake's turn opens ride on it, so its send is a plain one, and the driver gives
        // it the results its wake held before the prompt. The wake's own words name those results again: the prompt
        // is the notes alone, or the AI is given each result twice (a Grok AI's, 2026-12-08: an idle notice with the
        // child's id and hash, then "1 sub-agent finished" with the same; models/RpcWake.tla GivenOnce).
        Config c = config();
        c.maxEntryBytes = 32 * 1024;
        c.readyFriendNotes = [](std::uint64_t* at) {
            *at = 7;
            return std::string(sync::kNotesHeading) + "\n- bo is idle.";
        };
        Output first;
        Supervisor w(c, {}, kStart, &first);
        w.prompt("hi", kStart);
        w.message(Hello{1, "h"}, kStart + 1);
        w.message(ChildAgents{1}, kStart + 2);
        w.message(Done{1, Outcome::Ok, std::nullopt, std::nullopt}, kStart + 3);
        w.message(ChildAgents{0}, kStart + 4);
        o = w.message(Wake{"1 sub-agent finished:\n- 784a90c9: done"}, kStart + 5);
        const std::string notes = std::string(sync::kNotesHeading).substr(2) + "\n- bo is idle.";
        CHECK(written(o).size() == 1 && written(o)[0] == ServerMessage(Send{2, notes, false}));
        CHECK(o.friendNotesAt == 7 && w.state().openTurn == 2);
    }
}

// ---- busy: the harness's own work with no turn open (docs/driver-protocol.md; models/RpcWake.tla GreyMeansStopped) ----

// A turn that ends with the harness still at work of its own, its count at zero (a host kept for results it will wake
// the AI with, or its own turn about to begin): never Idle, since grey says the AI is stopped and waits for input. Busy
// until the driver says it is not, or exits; meanwhile the work is held, and a stop of the last turn goes to the driver.
void testBusy() {
    using sync::Activity;
    Supervisor s = working();
    s.message(ChildAgents{1}, kStart + 2);
    s.message(Busy{true}, kStart + 3);
    s.message(Done{1, Outcome::Ok, std::nullopt, std::nullopt}, kStart + 4);
    CHECK(s.activity() == Activity::Working);
    s.message(ChildAgents{0}, kStart + 5);     // the last agent's result is ready; the harness has yet to wake the AI
    CHECK(s.state().openTurn == 0 && s.activity() == Activity::Busy && s.holdsWork());
    Output o = s.stop(kStart + 6);
    CHECK(written(o).size() == 1 && written(o)[0] == ServerMessage(Stop{1}));
    s.message(Busy{false}, kStart + 7);
    CHECK(s.activity() == Activity::Idle && !s.holdsWork());
    o = s.stop(kStart + 8);
    CHECK(written(o).empty());
    // The driver exits while busy: its harness ends with it, and so does the busy it said.
    s.message(Busy{true}, kStart + 9);
    CHECK(s.activity() == Activity::Busy);
    s.exited("exited with status 0", kStart + 10);
    CHECK(s.activity() != Activity::Busy && !s.holdsWork());
}

// ---- compaction: the harness compacts the AI's context (docs/compaction.md; models/Compaction.tla) ----

// The effects of an output that are the compaction's entry.
std::size_t compacted(const Output& o) {
    std::size_t n = 0;
    for (const Effect& e : o.effects) n += e.what == What::Compacted ? 1 : 0;
    return n;
}

// Start then end: "Compacting…" while it runs (compacting()), then one entry, after the AI's text gathered before it,
// and the bubble gone. A second start while one runs is the same compaction. Start then the turn ends, start then the
// driver dies, start then the server stops and starts again: the bubble goes, nothing is stored, and the server log
// says why (Output::notes). A failed end shows nothing and is logged. With no turn open (an idle conversation) it is
// the same, and the next turn's end clears one left open. A server from before it skips the kind: Unknown.
void testCompaction() {
    {
        Supervisor s = working();
        s.message(Text{1, "before"}, kStart + 2);
        Output o = s.message(Compaction{true, true}, kStart + 3);
        CHECK(s.compacting() && o.effects.empty() && o.notes.empty());
        o = s.message(Compaction{true, true}, kStart + 4);      // Claude Code says it again every 30 s while it runs
        CHECK(s.compacting() && o.effects.empty());
        o = s.message(Compaction{false, true}, kStart + 5);
        CHECK(!s.compacting());
        CHECK((whats(o) == std::vector<What>{What::Reply, What::Compacted}));   // below what the AI said before it
        CHECK(compacted(o) == 1 && entryKind(What::Compacted) == EntryKind::Notice && shownInTranscript(o.effects[1]));
        o = s.message(Done{1, Outcome::Ok, std::nullopt, std::nullopt}, kStart + 6);
        CHECK(!s.compacting() && compacted(o) == 0 && o.notes.empty());
    }
    {
        // Start, then the turn ends with no end said: no bubble, no entry, a line in the log.
        Supervisor s = working();
        s.message(Compaction{true, true}, kStart + 2);
        Output o = s.message(Done{1, Outcome::Error, std::nullopt, std::nullopt}, kStart + 3);
        CHECK(!s.compacting() && compacted(o) == 0);
        CHECK(o.notes.size() == 1 && contains(o.notes[0], "never said it ended before its turn ended"));
    }
    {
        // Start, then the driver dies.
        Supervisor s = working();
        s.message(Compaction{true, true}, kStart + 2);
        Output o = s.exited("was ended by signal 9 (Killed)", kStart + 3);
        CHECK(!s.compacting() && compacted(o) == 0);
        CHECK(o.notes.size() == 1 && contains(o.notes[0], "before its driver"));
    }
    {
        // Start, then a stop: the stop's done ends the turn, and the compaction with it.
        Supervisor s = working();
        s.message(Compaction{true, true}, kStart + 2);
        s.stop(kStart + 3);
        CHECK(s.compacting());
        Output o = s.message(Done{1, Outcome::Stopped, std::nullopt, std::nullopt}, kStart + 4);
        CHECK(!s.compacting() && compacted(o) == 0 && o.notes.size() == 1);
    }
    {
        // Start, then the server stops: the driver is being ended, and the bubble goes at once.
        Supervisor s = working();
        s.message(Compaction{true, true}, kStart + 2);
        Output o = s.shutdown(kStart + 3);
        CHECK(!s.compacting() && compacted(o) == 0 && o.notes.size() == 1);
        // A server that starts again holds none: it is in memory only.
        Supervisor again = make(s.state());
        CHECK(!again.compacting());
    }
    {
        // A failed end: nothing shown, logged.
        Supervisor s = working();
        s.message(Compaction{true, true}, kStart + 2);
        Output o = s.message(Compaction{false, false}, kStart + 3);
        CHECK(!s.compacting() && compacted(o) == 0 && o.effects.empty());
        CHECK(o.notes.size() == 1 && contains(o.notes[0], "failed"));
    }
    {
        // With no turn open: Claude Code compacts an idle conversation. An end with no start is still one compaction.
        Supervisor s = working();
        s.message(Done{1, Outcome::Ok, std::nullopt, std::nullopt}, kStart + 2);
        CHECK(s.phase() == Phase::Idle);
        Output o = s.message(Compaction{true, true}, kStart + 3);
        CHECK(s.compacting() && s.phase() == Phase::Idle && o.commands.empty());
        o = s.message(Compaction{false, true}, kStart + 4);
        CHECK(!s.compacting() && compacted(o) == 1 && o.effects[0].turn == 0);
        o = s.message(Compaction{false, true}, kStart + 5);
        CHECK(compacted(o) == 1);
        // Left open while idle: the next turn's end clears it.
        s.message(Compaction{true, true}, kStart + 6);
        s.prompt("go", kStart + 7);
        CHECK(s.compacting() && s.state().openTurn == 2);
        o = s.message(Done{2, Outcome::Ok, std::nullopt, std::nullopt}, kStart + 8);
        CHECK(!s.compacting() && o.notes.size() == 1);
    }
    // A server from before the kind: it decodes as Unknown and is skipped, the turn going on.
    const auto old = decodeDriverMessage("{\"kind\":\"compaction-v9\",\"phase\":\"start\"}");
    CHECK(old.message && std::holds_alternative<Unknown>(*old.message));
    Supervisor s = working();
    Output o = s.message(*old.message, kStart + 2);
    CHECK(s.phase() == Phase::Working && !s.compacting() && o.effects.empty());
}

// ---- stale build: a driver adopted from an older build by a swap ----

// The supervisor a newer image adopts from `s` (Supervisor::snapshot, adopt), its driver marked as running the build before.
Supervisor swapped(const Supervisor& s, bool reportsWork = true, bool held = false) {
    Supervisor a = Supervisor::adopt(config(), s.snapshot());
    a.adoptedFromSwap(reportsWork, held);
    return a;
}

// A driver adopted from an older build is retired at its next idle point, quietly, and only there (Supervisor.tla
// RetireStale, StaleRetireNeverCutsWork): idle, it is ended at once, nothing in the transcript, no failed start, the AI
// shown idle, never red, and no recovery owed; working, only after its turn's done; with child agents or the harness's
// own work running, only once they end; a driver this image started, never. A prompt that waits while the stale one
// ends starts the replacement, which is this image's (the mark clear).
void testStaleBuild() {
    using sync::Activity;
    // Idle when adopted: ended at once, quietly.
    {
        Supervisor before = working();
        before.message(Done{1, Outcome::Ok, std::nullopt, std::nullopt}, kStart + 2);
        CHECK(before.phase() == Phase::Idle && !before.staleBuild() && !before.staleQuiet());
        CHECK(before.retireStale(kStart + 3) == Output{});     // a driver this image started: never
        Supervisor s = swapped(before);
        CHECK(s.staleBuild() && s.staleQuiet());
        Output o = s.retireStale(kStart + 3);
        CHECK(o.staleRetired && ended(s, o) && kinds(o) == std::vector<Kind>{Kind::CloseInput});
        CHECK(o.effects.empty() && s.retiring());
        CHECK(s.activity() == Activity::Idle && s.shownActivity() == Activity::Idle && !s.owed());
        o = s.exited("exited with status 0", kStart + 4);
        CHECK(o.effects.empty() && o.commands.empty());
        CHECK(s.phase() == Phase::None && s.failedStarts() == 0 && !s.crashed() && !s.held() && !s.owed());
        CHECK(s.activity() == Activity::Idle && !s.staleBuild());
        // The next prompt starts a driver of this image's build, resuming the harness session; it is never retired.
        o = s.prompt("next", kStart + 5);
        CHECK(kinds(o) == std::vector<Kind>{Kind::Start} && s.phase() == Phase::Starting && !s.staleBuild());
        o = s.message(Hello{1, "h"}, kStart + 6);
        CHECK(sends(o, 2, "next"));
        s.message(Done{2, Outcome::Ok, std::nullopt, std::nullopt}, kStart + 7);
        CHECK(s.phase() == Phase::Idle && !s.staleQuiet() && s.retireStale(kStart + 8) == Output{});
    }
    // Working when adopted: its turn runs to its done, then it is retired.
    {
        Supervisor s = swapped(working());
        CHECK(s.staleBuild() && !s.staleQuiet());
        CHECK(s.retireStale(kStart + 2) == Output{} && s.phase() == Phase::Working && s.state().openTurn == 1);
        s.message(Text{1, "answer"}, kStart + 3);
        Output o = s.message(Done{1, Outcome::Ok, std::nullopt, std::nullopt}, kStart + 4);
        CHECK(whats(o) == std::vector<What>{What::Reply});
        CHECK(s.staleQuiet());
        o = s.retireStale(kStart + 5);
        CHECK(o.staleRetired && ended(s, o) && o.effects.empty());
    }
    // Idle with child agents, or with work of its harness's own: left to run; retired once they end.
    for (const bool agents : {true, false}) {
        Supervisor before = working();
        if (agents) {
            before.message(ChildAgents{1}, kStart + 2);
        } else {
            before.message(Busy{true}, kStart + 2);
        }
        before.message(Done{1, Outcome::Ok, std::nullopt, std::nullopt}, kStart + 3);
        Supervisor s = swapped(before);
        CHECK(s.phase() == Phase::Idle && s.staleBuild() && !s.staleQuiet());
        CHECK(s.retireStale(kStart + 4) == Output{} && s.phase() == Phase::Idle);
        CHECK(s.activity() == (agents ? Activity::Working : Activity::Busy));
        if (agents) {
            s.message(ChildAgents{0}, kStart + 5);
        } else {
            s.message(Busy{false}, kStart + 5);
        }
        CHECK(s.staleQuiet());
        const Output o = s.retireStale(kStart + 6);
        CHECK(o.staleRetired && ended(s, o));
    }
    // A prompt that arrives while the stale driver ends waits, shown busy, and starts the replacement at its exit; so
    // does a prompt queued for later.
    for (const bool queued : {false, true}) {
        Supervisor before = working();
        before.message(Done{1, Outcome::Ok, std::nullopt, std::nullopt}, kStart + 2);
        Supervisor s = swapped(before);
        CHECK(s.retireStale(kStart + 3).staleRetired);
        Output o = queued ? s.queued("later", kStart + 4) : s.prompt("later", kStart + 4);
        CHECK(o.commands.empty() && s.phase() == Phase::Ending);
        CHECK(s.state().waiting == std::vector<std::string>{"later"} && s.activity() == Activity::Busy);
        CHECK(!queued || o.taken == 1);
        o = s.exited("exited with status 0", kStart + 5);
        CHECK(kinds(o) == std::vector<Kind>{Kind::Start} && s.phase() == Phase::Starting && !s.staleBuild());
        CHECK(s.failedStarts() == 0 && !s.crashed());
        o = s.message(Hello{1, "h"}, kStart + 6);
        CHECK(sends(o, 2, "later"));
    }
    // A driver ended for another reason before its idle point (it exits by itself) takes the mark with it.
    {
        Supervisor s = swapped(working());
        s.exited("exited with status 1", kStart + 2);
        CHECK(!s.staleBuild() && !s.staleQuiet());
    }
}

// A stale driver whose harness does not report all its live work between turns (Claude's Monitor watchers and session
// schedules) is never retired at idle: it waits for its next natural restart (Supervisor.tla StaleQuiet reports,
// witnesses/WSupStaleHiddenCut). One whose AI is held (ais.json retire_at_idle false) is kept while held, and retired
// at the next idle point once the hold is lifted. staleKept says why each is kept.
void testStaleKept() {
    using sync::Activity;
    Supervisor idle = working();
    idle.message(Done{1, Outcome::Ok, std::nullopt, std::nullopt}, kStart + 2);
    CHECK(idle.staleKept().empty());                    // not stale: nothing to say
    // A harness that does not report: idle, no agents, not busy, and still never retired.
    {
        Supervisor s = swapped(idle, false, false);
        CHECK(s.staleBuild() && s.phase() == Phase::Idle && !s.staleQuiet());
        CHECK(s.retireStale(kStart + 3) == Output{} && s.phase() == Phase::Idle);
        CHECK(s.staleKept() == "its harness runs work between turns its driver does not report");
        s.setRetireAtIdle(true);                        // no hold changes that
        CHECK(!s.staleQuiet() && s.retireStale(kStart + 4) == Output{});
        // Swapped again: still stale, still kept.
        Supervisor t = swapped(s, false, false);
        CHECK(t.staleBuild() && !t.staleQuiet());
    }
    // Held: kept while held; the hold lifted, retired at once.
    {
        Supervisor s = swapped(idle, true, true);
        CHECK(s.staleBuild() && !s.staleQuiet() && s.retireStale(kStart + 3) == Output{});
        CHECK(s.staleKept() == "its AI says retire_at_idle false in ais.json");
        s.setRetireAtIdle(true);
        CHECK(s.staleQuiet() && s.staleKept().empty());
        const Output o = s.retireStale(kStart + 4);
        CHECK(o.staleRetired && ended(s, o));
    }
    // The other reasons, in order.
    {
        Supervisor s = swapped(working());
        CHECK(s.staleKept() == "a turn is open");
        Supervisor a = working();
        a.message(ChildAgents{2}, kStart + 2);
        a.message(Done{1, Outcome::Ok, std::nullopt, std::nullopt}, kStart + 3);
        CHECK(swapped(a).staleKept() == "2 child agents or background programs run");
        Supervisor b = working();
        b.message(Busy{true}, kStart + 2);
        b.message(Done{1, Outcome::Ok, std::nullopt, std::nullopt}, kStart + 3);
        CHECK(swapped(b).staleKept() == "its harness works with no turn open (busy)");
    }
}

// ---- activity: the window's state cursor ----

// Busy from the prompt until the turn's done (the start, the turn, the stop); Idle with nothing running, waiting or to
// be taken; Down after a driver ends before it finished a turn, while starting is held back, and with no credential;
// a driver ended for an account change stays Idle; the next prompt makes it Busy again.
void testActivity() {
    using sync::Activity;
    Supervisor s = make();
    CHECK(s.activity() == Activity::Idle);
    s.prompt("x", kStart);
    CHECK(s.phase() == Phase::Starting && s.activity() == Activity::Busy);
    s.message(Hello{1, "h"}, kStart + 1);
    CHECK(s.phase() == Phase::Working && s.activity() == Activity::Busy);
    s.message(ChildAgents{2}, kStart + 1);
    CHECK(s.activeAgents() == 3 && s.activity() == Activity::Working);
    s.message(ChildAgents{0}, kStart + 2);
    CHECK(s.activeAgents() == 1);
    s.stop(kStart + 2);
    CHECK(s.phase() == Phase::Stopping && s.activity() == Activity::Busy);
    s.message(Done{1, Outcome::Stopped, std::nullopt, std::nullopt}, kStart + 3);
    CHECK(s.phase() == Phase::Idle && s.activity() == Activity::Idle);
    // A prompt queued while a turn is open: still Busy at the turn's end, since the queued one is taken at once.
    s.prompt("y", kStart + 4);
    s.queued("q", kStart + 5);
    s.message(Done{2, Outcome::Ok, std::nullopt, std::nullopt}, kStart + 6);
    CHECK(s.state().openTurn == 3 && s.activity() == Activity::Busy);
    s.message(Done{3, Outcome::Ok, std::nullopt, std::nullopt}, kStart + 7);
    CHECK(s.activity() == Activity::Idle);
    // A crash mid-turn: Down, while it is being ended and after; the next prompt is Busy again.
    s.prompt("z", kStart + 8);
    s.refused("bad line", kStart + 9);
    CHECK(s.phase() == Phase::Ending && s.activity() == Activity::Down);
    s.exited("exited with status 1", kStart + 10);
    CHECK(s.phase() == Phase::None && s.crashed() && s.activity() == Activity::Down);
    s.prompt("again", kStart + 11);
    CHECK(s.activity() == Activity::Busy);
    // A driver that says hello is up: no longer crashed, Idle once nothing runs (here the start is stopped).
    {
        Supervisor c = s;
        c.stop(kStart + 12);
        CHECK(c.state().waiting.empty() && c.phase() == Phase::Starting && c.activity() == Activity::Busy);
        c.message(Hello{1, "h"}, kStart + 13);
        CHECK(c.phase() == Phase::Idle && !c.crashed() && c.activity() == Activity::Idle);
    }
    // Failed starts in a row, then held: Down, with the prompt still waiting.
    for (Millis at = kStart + 12; !s.held(); ++at) {
        s.exited("exited with status 2", at);
    }
    CHECK(!s.state().waiting.empty() && s.activity() == Activity::Down);
    // No credential: Down at once, even while the turn it ends is still open.
    Supervisor n = working("w");
    n.message(Error{"not signed in", "sign in", 1, ErrorCode::NoCredential}, kStart + 3);
    CHECK(n.held() && n.state().openTurn == 1 && n.activity() == Activity::Down);
    // An account change ends an idle driver quietly: never Down.
    Supervisor a = working("w");
    a.message(Done{1, Outcome::Ok, std::nullopt, std::nullopt}, kStart + 3);
    a.setAccount("work", kStart + 4);
    CHECK(a.retiring() && a.activity() == Activity::Idle);
    a.exited("exited with status 0", kStart + 5);
    CHECK(a.activity() == Activity::Idle);
    // The server stopping is not the AI being down.
    Supervisor d = working("w");
    d.message(Done{1, Outcome::Ok, std::nullopt, std::nullopt}, kStart + 3);
    d.shutdown(kStart + 4);
    CHECK(d.phase() == Phase::Ending && d.activity() == Activity::Idle);
}

// ---- the session's model, effort and account ----

// The model and effort go to the driver as a settings line written just before the send that first runs with them
// (the driver applies it from its next send): a change applies from the next turn written, never to a turn already
// open, and writes and starts nothing when it is made. A new driver starts on the session's setting as it is then
// (--model, --effort), so a driver started again is told no model after its start, which Claude would show as the
// person's /model (Supervisor.tla StartsOnSetting). A change that puts a field back to the harness's default, which a
// settings line cannot say, ends the driver once no turn is open, quietly, and the next starts on the defaults.
void testSettings() {
    Supervisor s = make();
    CHECK(s.setOptions("opus", "high", kStart).commands.empty());
    Output o = s.prompt("one", kStart);
    CHECK(hasArgs(o, {"--model", "opus", "--effort", "high"}));
    o = s.message(Hello{1, "h"}, kStart + 1);
    CHECK((written(o) == std::vector<ServerMessage>{Send{1, "one"}}));

    // Mid-turn: nothing happens, and the open turn keeps what it was written with.
    o = s.setOptions("sonnet", "high", kStart + 2);
    CHECK(o.commands.empty() && o.effects.empty() && !o.durable);
    CHECK(s.phase() == Phase::Working && s.state().openTurn == 1);
    CHECK(s.model() == "sonnet" && s.effort() == "high");
    s.message(Done{1, Outcome::Ok, std::nullopt, std::nullopt}, kStart + 3);
    o = s.prompt("two", kStart + 4);
    CHECK((written(o) == std::vector<ServerMessage>{Settings{"sonnet", ""}, Send{2, "two"}}));

    // Unchanged: no settings line.
    s.message(Done{2, Outcome::Ok, std::nullopt, std::nullopt}, kStart + 5);
    o = s.prompt("three", kStart + 6);
    CHECK((written(o) == std::vector<ServerMessage>{Send{3, "three"}}));

    // Back to the harness's own effort: the idle driver is ended quietly, never a failed start, and the next one is
    // started on the model alone.
    s.message(Done{3, Outcome::Ok, std::nullopt, std::nullopt}, kStart + 7);
    o = s.setOptions("sonnet", "", kStart + 8);
    CHECK(ended(s, o) && o.effects.empty() && s.retiring());
    o = s.exited("exited with status 0", kStart + 9);
    CHECK(s.phase() == Phase::None && s.failedStarts() == 0 && o.effects.empty());
    o = s.prompt("four", kStart + 10);
    CHECK(hasArgs(o, {"--model", "sonnet"}) && !hasArgs(o, {"--effort"}));
    o = s.message(Hello{1, "h"}, kStart + 11);
    CHECK((written(o) == std::vector<ServerMessage>{Send{4, "four"}}));

    // Back to the defaults with a turn open: the turn runs to its end first.
    o = s.setOptions("", "", kStart + 12);
    CHECK(o.commands.empty() && s.phase() == Phase::Working);
    o = s.message(Done{4, Outcome::Ok, std::nullopt, std::nullopt}, kStart + 13);
    CHECK(ended(s, o) && s.retiring());
    s.exited("exited with status 0", kStart + 14);
    o = s.prompt("five", kStart + 15);
    CHECK(!hasArgs(o, {"--model"}) && !hasArgs(o, {"--effort"}));
    o = s.message(Hello{1, "h"}, kStart + 16);
    CHECK((written(o) == std::vector<ServerMessage>{Send{5, "five"}}));

    // A drivers file line that gives a model or effort of its own: the session's replaces it, never doubles it.
    Config lined = config();
    lined.command = {"drv", "--model", "line-model", "--effort", "max"};
    Output first;
    Supervisor u(lined, {}, kStart, &first);
    u.setOptions("opus", "", kStart);
    o = u.prompt("p", kStart + 1);
    CHECK((o.commands.size() == 1 && o.commands[0].argv ==
           std::vector<std::string>{"drv", "--model", "opus", "--effort", "max", "--cwd", "/w"}));

    // A prompt that waits while the driver starts goes with the setting as it is when it is written, not when it was
    // sent.
    Supervisor t = make();
    t.prompt("w", kStart);
    t.setOptions("haiku", "low", kStart + 1);
    o = t.message(Hello{1, "h"}, kStart + 2);
    CHECK((written(o) == std::vector<ServerMessage>{Settings{"haiku", "low"}, Send{1, "w"}}));
}

// A driver runs under the account it was started with. A change ends an idle driver quietly at once, and a busy one
// once its turn ends; the next starts under the new account. Ending it so is never a failed start.
void testAccount() {
    // Idle: ended at once, quietly.
    Supervisor s = make();
    s.prompt("one", kStart);
    s.message(Hello{1, "h"}, kStart + 1);
    s.message(Done{1, Outcome::Ok, std::nullopt, std::nullopt}, kStart + 2);
    CHECK(s.phase() == Phase::Idle && s.driverAccount().empty());
    Output o = s.setAccount("work", kStart + 3);
    CHECK(ended(s, o) && o.effects.empty() && s.retiring());
    CHECK(s.account() == "work");
    o = s.exited("exited with status 0", kStart + 4);
    CHECK(s.phase() == Phase::None && s.failedStarts() == 0 && !s.retiring() && o.effects.empty());
    o = s.prompt("two", kStart + 5);
    CHECK(kinds(o) == std::vector<Kind>{Kind::Start} && s.driverAccount() == "work");

    // The same account again changes nothing.
    s.message(Hello{1, "h"}, kStart + 6);
    s.message(Done{2, Outcome::Ok, std::nullopt, std::nullopt}, kStart + 7);
    o = s.setAccount("work", kStart + 8);
    CHECK(o.commands.empty() && s.phase() == Phase::Idle);

    // Working: the turn runs to its end; then the driver is ended, and a prompt queued meanwhile goes to the next.
    Supervisor t = working("first");
    o = t.setAccount("home", kStart + 2);
    CHECK(o.commands.empty() && o.effects.empty() && t.phase() == Phase::Working);
    // A late ID while that turn finishes still belongs to the running process, even though the user switched.
    t.message(Session{"from-previous"}, kStart + 2);
    CHECK(t.state().sessionAccount == "");
    t.queued("later", kStart + 3);
    o = t.message(Done{1, Outcome::Ok, std::nullopt, std::nullopt}, kStart + 4);
    CHECK(o.taken == 1 && ended(t, o) && t.state().waiting == std::vector<std::string>{"later"});
    CHECK(written(o).empty());     // never written to the driver under the old account
    o = t.exited("exited with status 0", kStart + 5);
    CHECK(kinds(o) == std::vector<Kind>{Kind::Start} && t.driverAccount() == "home" && t.failedStarts() == 0);
    CHECK(!hasArgs(o, {"--resume"}) && t.state().summary);
    o = t.message(Hello{1, "h"}, kStart + 6);
    CHECK((written(o) == std::vector<ServerMessage>{Send{2, "later"}}));

    // Starting: the driver says hello under the old account, so it is ended before it is given the prompt.
    Config c = config();
    c.command = {"driver", "--account", "placeholder"};
    c.account = "initial";
    Supervisor u(c, {}, kStart, &o);
    o = u.prompt("p", kStart);
    CHECK(hasArgs(o, {"--account", "initial"}));
    u.setAccount("other", kStart + 1);
    o = u.message(Hello{1, "h"}, kStart + 2);
    CHECK(ended(u, o) && written(o).empty() && u.state().waiting.size() == 1);
    o = u.exited("exited with status 0", kStart + 3);
    CHECK(kinds(o) == std::vector<Kind>{Kind::Start} && u.driverAccount() == "other" && u.failedStarts() == 0);
    CHECK(hasArgs(o, {"--account", "other"}));

    // A reload of the same named account starts queued work only with its new identity check. The turn running
    // on the old login is not stopped for it (Glenn, 2026-11-30: "We aim not to interrupt AIs"): it runs to its end.
    auto changed = c.command;
    changed.insert(changed.end(), {"--account-email", "new@example.test"});
    u.message(Hello{1, "h"}, kStart + 4);
    o = u.setAccount("other", kStart + 5, false, &changed);
    CHECK(u.phase() == Phase::Working && written(o).empty());
    u.queued("next", kStart + 6);
    o = u.message(Done{1, Outcome::Ok, std::nullopt, std::nullopt}, kStart + 7);
    CHECK(ended(u, o) && written(o).empty());
    o = u.exited("exited with status 0", kStart + 8);
    CHECK(hasArgs(o, {"--account-email", "new@example.test"}) && hasArgs(o, {"--account", "other"}));
}

bool resumes(const Output& o) {
    return hasArgs(o, {"--resume"});
}

void testPlace() {
    Config c = config();
    int summaries = 0;
    c.summarize = [&summaries](const std::string&) {
        ++summaries;
        return std::string("SUM ");
    };
    Output o;
    Supervisor s(c, {}, kStart, &o);
    // A driver in /w reports its harness session: kept with its directory.
    s.prompt("one", kStart);
    s.message(Hello{1, "h"}, kStart + 1);
    o = s.message(Session{"s-1"}, kStart + 2);
    CHECK(o.durable && s.state().session == "s-1" && s.state().sessionDir == "/w");
    s.message(Done{1, Outcome::Ok, std::nullopt, std::nullopt}, kStart + 3);
    CHECK(s.phase() == Phase::Idle && s.driverCwd() == "/w");

    // The same directory, still here: nothing changes.
    o = s.setPlace("/w", true, kStart + 4);
    CHECK(o.commands.empty() && o.effects.empty() && s.phase() == Phase::Idle);

    // Another directory: the idle driver is ended quietly, not counted as a failed start. The next starts there,
    // afresh (the harness session was made in /w), with a notice; its first send carries the summary, once.
    o = s.setPlace("/v", true, kStart + 5);
    CHECK(ended(s, o) && s.retiring() && o.effects.empty() && s.cwd() == "/v");
    o = s.exited("exited with status 0", kStart + 6);
    CHECK(s.phase() == Phase::None && s.failedStarts() == 0 && o.commands.empty());
    o = s.prompt("two", kStart + 7);
    CHECK(hasArgs(o, {"--cwd", "/v"}) && !resumes(o) && s.driverCwd() == "/v");
    CHECK(o.durable && s.state().session.empty() && s.state().sessionDir.empty() && s.state().summary);
    CHECK(o.effects.size() == 2 && o.effects[1].what == What::Notice);
    CHECK(contains(o.effects[1].text, "ada now works in /v, and the conversation so far was held in /w"));
    CHECK(contains(o.effects[1].text, "starts afresh, given a summary of it with the next prompt"));
    // Logged only, never shown to the person: red with logOnly taken off the notice in Supervisor (the owner,
    // 2026-12-04: "Plesae don't show me thing s like this").
    CHECK(o.effects[1].logOnly && !shownInTranscript(o.effects[1]));
    CHECK(summaries == 0);
    o = s.message(Hello{1, "h"}, kStart + 8);
    CHECK((written(o) == std::vector<ServerMessage>{Send{2, "SUM two"}}));
    CHECK(o.durable && !s.state().summary && summaries == 1);
    s.message(Session{"s-2"}, kStart + 9);
    CHECK(s.state().sessionDir == "/v");
    s.message(Done{2, Outcome::Ok, std::nullopt, std::nullopt}, kStart + 10);

    // A switch of account in the same directory also starts fresh and carries the transcript once.
    o = s.setAccount("work", kStart + 11);
    CHECK(ended(s, o));
    s.exited("exited with status 0", kStart + 12);
    o = s.prompt("three", kStart + 13);
    CHECK(!resumes(o) && o.effects.size() == 2 && s.state().summary);
    o = s.message(Hello{1, "h"}, kStart + 14);
    CHECK((written(o) == std::vector<ServerMessage>{Send{3, "SUM three"}}) && summaries == 2);

    // Working: a move waits for the turn's end; the driver is then ended, never given another prompt in /v.
    o = s.setPlace("/u", true, kStart + 15);
    CHECK(o.commands.empty() && s.phase() == Phase::Working);
    s.queued("later", kStart + 16);
    o = s.message(Done{3, Outcome::Ok, std::nullopt, std::nullopt}, kStart + 17);
    CHECK(o.taken == 1 && ended(s, o) && written(o).empty());

    // On another machine: the idle driver is ended, and no driver starts and nothing queued is taken until the
    // instance is here again.
    Supervisor u = make();
    u.prompt("one", kStart);
    u.message(Hello{1, "h"}, kStart + 1);
    u.message(Done{1, Outcome::Ok, std::nullopt, std::nullopt}, kStart + 2);
    o = u.setPlace("/w", false, kStart + 3);
    CHECK(ended(u, o) && !u.here());
    u.exited("exited with status 0", kStart + 4);
    o = u.queued("later", kStart + 5);
    CHECK(o.taken == 0 && o.commands.empty());
    o = u.setPlace("/w", true, kStart + 6);
    CHECK(o.taken == 1 && kinds(o) == std::vector<Kind>{Kind::Start});

    // An older harness ID with no recorded owner starts fresh. No summary or notice is needed without prior turns.
    sync::DriverState old;
    old.nextTurn = 3;
    old.session = "old";
    Supervisor v = make(old);
    o = v.prompt("p", kStart);
    CHECK(!resumes(o) && v.state().summary);
    Supervisor w = make();
    w.setPlace("/v", true, kStart);
    o = w.prompt("p", kStart + 1);
    CHECK(hasArgs(o, {"--cwd", "/v"}) && o.effects.size() == 1 && !w.state().summary);
}

// The session's limit (accounts::limitedFor, decided by the server): given to each driver as `--limit cwd` when it
// starts; a driver started under the other limit is ended quietly once no turn is open, never a failed start.
void testLimit() {
    Config c = config();
    c.limited = true;
    Output o;
    Supervisor s(c, {}, kStart, &o);
    o = s.prompt("one", kStart);
    CHECK(hasArgs(o, {"--cwd", "/w", "--limit", "cwd"}) && s.driverLimited());
    s.message(Hello{1, "h", {"limit"}}, kStart + 1);
    // Working: a change of limit waits for the turn's end; the turn finishes under the limit it started with.
    o = s.setLimited(false, kStart + 2);
    CHECK(o.commands.empty() && s.phase() == Phase::Working && s.driverLimited() && !s.limited());
    o = s.message(Done{1, Outcome::Ok, std::nullopt, std::nullopt}, kStart + 3);
    CHECK(ended(s, o) && s.retiring());
    o = s.exited("exited with status 0", kStart + 4);
    CHECK(s.phase() == Phase::None && s.failedStarts() == 0 && o.commands.empty());
    // The next starts unlimited: no --limit at all.
    o = s.prompt("two", kStart + 5);
    CHECK(kinds(o) == std::vector<Kind>{Kind::Start} && !s.driverLimited());
    CHECK(std::find(o.commands[0].argv.begin(), o.commands[0].argv.end(), "--limit") == o.commands[0].argv.end());
    s.message(Hello{1, "h"}, kStart + 6);
    s.message(Done{2, Outcome::Ok, std::nullopt, std::nullopt}, kStart + 7);
    // The same limit again: nothing changes. Limited again while idle: the driver is ended at once, the next limited.
    o = s.setLimited(false, kStart + 8);
    CHECK(o.commands.empty() && s.phase() == Phase::Idle);
    o = s.setLimited(true, kStart + 9);
    CHECK(ended(s, o));
    s.exited("exited with status 0", kStart + 10);
    o = s.prompt("three", kStart + 11);
    CHECK(hasArgs(o, {"--limit", "cwd"}) && s.driverLimited() && s.failedStarts() == 0);

    // ais.json's admin (accounts::adminFor): `--no-sandbox` at each start, never with a limit. Given while a turn runs,
    // the turn finishes as it started and the driver is ended; taken away, the turn is stopped now, as a tightening.
    {
        auto noSandbox = [](const Output& out) {
            return !out.commands.empty() && std::find(out.commands[0].argv.begin(), out.commands[0].argv.end(),
                                                      "--no-sandbox") != out.commands[0].argv.end();
        };
        Config ac = config();
        ac.admin = true;
        Output ao;
        Supervisor as(ac, {}, kStart, &ao);
        ao = as.prompt("one", kStart);
        CHECK(noSandbox(ao) && !hasArgs(ao, {"--limit", "cwd"}));
        as.message(Hello{1, "h"}, kStart + 1);
        ao = as.setAdmin(false, kStart + 2);
        CHECK(as.phase() == Phase::Stopping && ao.commands.size() == 1 &&
              contains(ao.commands[0].line, "\"kind\":\"stop\"") &&
              contains(ao.effects[0].text, "no longer admin in ais.json"));
        // The person is not shown it: the server log has it (AGENTS.md). Red with logOnly dropped in stopWeaker.
        CHECK(!ao.effects.empty() && ao.effects[0].logOnly && !shownInTranscript(ao.effects[0]));
        ao = as.message(Done{1, Outcome::Stopped, std::nullopt, std::nullopt}, kStart + 3);
        CHECK(ended(as, ao) && as.retiring());
        // The stop was the server's: the next driver starts sandboxed by itself, for the prompt to go on.
        ao = as.exited("exited with status 0", kStart + 4);
        CHECK(kinds(ao) == std::vector<Kind>{Kind::Start} && !noSandbox(ao));
        as.message(Hello{1, "h"}, kStart + 6);
        // Given while working: no stop; the driver is ended at the turn's end and the next has no sandbox.
        ao = as.setAdmin(true, kStart + 7);
        CHECK(ao.commands.empty() && as.phase() == Phase::Working);
        ao = as.message(Done{2, Outcome::Ok, std::nullopt, std::nullopt}, kStart + 8);
        CHECK(ended(as, ao) && as.retiring());
        as.exited("exited with status 0", kStart + 9);
        ao = as.prompt("three", kStart + 10);
        CHECK(noSandbox(ao));
        // A limited session is never started with no sandbox, whatever admin says.
        Config lc = config();
        lc.admin = true;
        lc.limited = true;
        Output lo;
        Supervisor ls(lc, {}, kStart, &lo);
        lo = ls.prompt("one", kStart);
        CHECK(!noSandbox(lo) && hasArgs(lo, {"--limit", "cwd"}));
        // Two AIs whose drivers lines both give --no-sandbox (owner, 2026-11-30: "Any AI can be set as admin (sandbox
        // disabled)" and "The rest should be sandboxed"): the one configured admin starts with no sandbox, the other
        // inside the wall, told why. The flag decides, never the line or a name.
        for (const bool flagged : {true, false}) {
            Config tc = config();
            tc.name = flagged ? "flagged" : "plain";
            tc.command = {"drv", "--no-sandbox", "--x"};
            tc.admin = flagged;
            Output to;
            Supervisor ts(tc, {}, kStart, &to);
            to = ts.prompt("one", kStart);
            const auto& argv = to.commands.at(0).argv;
            CHECK(std::count(argv.begin(), argv.end(), "--no-sandbox") == (flagged ? 1 : 0));
            CHECK(flagged || std::any_of(to.effects.begin(), to.effects.end(), [](const Effect& e) {
                return e.problemCode == "driver-line-no-sandbox" && contains(e.text, "starts inside it");
            }));
        }
    }
    // A Config is not admin unless the server says so.
    CHECK(!Config{}.admin);

    // A Config is limited unless the server says otherwise.
    CHECK(Config{}.limited);

    // Tightened while a turn runs unlimited: the turn is stopped now (the person's stop: Stop, then its deadline),
    // the transcript says why, and once it is done the driver is ended and the next starts limited.
    {
        Output to;
        Supervisor ts(config(), {}, kStart, &to);
        ts.prompt("one", kStart);
        ts.message(Hello{1, "h"}, kStart + 1);
        CHECK(ts.phase() == Phase::Working && !ts.driverLimited());
        to = ts.setLimited(true, kStart + 2);
        CHECK(ts.phase() == Phase::Stopping && to.commands.size() == 1 &&
              contains(to.commands[0].line, "\"kind\":\"stop\"") && whats(to) == std::vector<What>{What::Notice} &&
              contains(to.effects[0].text, "the turn that was running without the limit was stopped"));
        to = ts.message(Done{1, Outcome::Stopped, std::nullopt, std::nullopt}, kStart + 3);
        CHECK(ended(ts, to) && ts.retiring());
        // The stop was the server's: the next starts limited by itself, for the prompt to go on (server_stops).
        to = ts.exited("exited with status 0", kStart + 4);
        CHECK(hasArgs(to, {"--limit", "cwd"}) && ts.driverLimited());
        // A driver that ignores the stop is killed at the stop deadline, as for the person's stop.
        Output ko;
        Supervisor ks(config(), {}, kStart, &ko);
        ks.prompt("one", kStart);
        ks.message(Hello{1, "h"}, kStart + 1);
        ks.setLimited(true, kStart + 2);
        ko = ks.tick(kStart + 2 + config().timing.stop);
        CHECK(ks.phase() == Phase::Ending);
    }

    // A driver that does not list "limit" in its hello is never trusted with a limited session: ended, with why. An
    // unlimited session on it runs as before.
    {
        Config lc = config();
        lc.limited = true;
        Output lo;
        Supervisor ls(lc, {}, kStart, &lo);
        ls.prompt("one", kStart);
        lo = ls.message(Hello{1, "h"}, kStart + 1);
        // The refusal waits for the driver's next line, its exit, or the grace: nothing more arrives here.
        CHECK(ls.phase() == Phase::Starting && lo.effects.empty());
        lo = ls.tick(kStart + 1 + kLimitRefusalGrace);
        CHECK(ended(ls, lo) && ls.phase() == Phase::Ending);
        bool said = false;
        for (const auto& e : lo.effects) {
            said = said || contains(e.text, "does not support the limit to its directory");
        }
        CHECK(said);
        // A driver that exits after such a hello is refused for the limit too.
        Output xo;
        Supervisor xs(lc, {}, kStart, &xo);
        xs.prompt("one", kStart);
        xs.message(Hello{1, "h"}, kStart + 1);
        xo = xs.exited("exited with status 1", kStart + 2);
        said = false;
        for (const auto& e : xo.effects) said = said || contains(e.text, "does not support the limit to its directory");
        CHECK(said);
        // A launcher that could not start the real driver writes a stand-in hello with no features, then its error
        // (policy/nexus_policy.py): the error is what the session reads, and nothing points at the AI's limit.
        Output fo;
        Supervisor fs(lc, {}, kStart, &fo);
        fs.prompt("one", kStart);
        fs.message(Hello{1, "grok"}, kStart + 1);
        fo = fs.message(Error{"nexus driver policy: cy's home folder /Volumes/external/cy cannot be read",
            "Grant nexus-server Full Disk Access.", std::nullopt, ErrorCode::Other}, kStart + 1);
        CHECK(ended(fs, fo));
        bool real = false, limit = false;
        for (const auto& e : fo.effects) {
            real = real || contains(e.text, "cannot be read");
            limit = limit || contains(e.text, "limit");
        }
        CHECK(real && !limit);
        fo = fs.exited("exited with status 1", kStart + 2);
        for (const auto& e : fo.effects) CHECK(!contains(e.text, "limit"));
        Supervisor us(config(), {}, kStart, &lo);
        us.prompt("one", kStart);
        lo = us.message(Hello{1, "h"}, kStart + 1);
        CHECK(us.phase() == Phase::Working);
    }

    // The directories kept out (ais.json "limit_keeps_out"): each given to a limited driver as --keep-out, never
    // to an unlimited one. More kept out while a turn runs on a limited driver is a tightening (the turn is stopped
    // now); fewer, a loosening (the turn finishes, then the driver is ended).
    {
        Config kc = config();
        kc.limited = true;
        kc.keepsOut = {"/data"};
        Output ko;
        Supervisor ks(kc, {}, kStart, &ko);
        ko = ks.prompt("one", kStart);
        CHECK(hasArgs(ko, {"--limit", "cwd", "--keep-out", "/data"}));
        ks.message(Hello{1, "h", {"limit"}}, kStart + 1);
        ko = ks.setKeepsOut({"/data", "/net"}, kStart + 2);
        CHECK(ks.phase() == Phase::Stopping && ko.commands.size() == 1 &&
              contains(ko.commands[0].line, "\"kind\":\"stop\"") &&
              contains(ko.effects[0].text, "kept out of more directories"));
        CHECK(!ko.effects.empty() && !shownInTranscript(ko.effects[0]));
        ko = ks.message(Done{1, Outcome::Stopped, std::nullopt, std::nullopt}, kStart + 3);
        CHECK(ended(ks, ko));
        ko = ks.exited("exited with status 0", kStart + 4);     // started again for the prompt to go on
        CHECK(hasArgs(ko, {"--keep-out", "/data", "--keep-out", "/net"}));
        ks.message(Hello{1, "h", {"limit"}}, kStart + 6);
        ko = ks.setKeepsOut({"/net"}, kStart + 7);
        CHECK(ko.commands.empty() && ks.phase() == Phase::Working);
        ko = ks.message(Done{2, Outcome::Ok, std::nullopt, std::nullopt}, kStart + 8);
        CHECK(ended(ks, ko) && ks.retiring());

        Config uc = config();
        uc.keepsOut = {"/data"};
        Output uo;
        Supervisor us(uc, {}, kStart, &uo);
        uo = us.prompt("one", kStart);
        CHECK(kinds(uo) == std::vector<Kind>{Kind::Start});
        CHECK(std::find(uo.commands[0].argv.begin(), uo.commands[0].argv.end(), "--keep-out") ==
              uo.commands[0].argv.end());
        us.message(Hello{1, "h"}, kStart + 1);
        uo = us.setKeepsOut({"/data", "/net"}, kStart + 2);   // unlimited: nothing to tighten
        CHECK(uo.commands.empty() && us.phase() == Phase::Working);
    }

    // The old homes (ais.json "old_homes", docs/one-home.md): each given to a limited driver as --read-dir, never to an
    // unlimited one. One taken away while a turn runs is a tightening: the turn is stopped now, and the next starts
    // without it (models/OneHome.tla NeverWider). One added waits for the turn's end, then the driver is ended.
    {
        Config rc = config();
        rc.limited = true;
        rc.reads = {"/old/a", "/old/b"};
        Output ro;
        Supervisor rs(rc, {}, kStart, &ro);
        ro = rs.prompt("one", kStart);
        CHECK(hasArgs(ro, {"--limit", "cwd", "--read-dir", "/old/a", "--read-dir", "/old/b"}));
        rs.message(Hello{1, "h", {"limit"}}, kStart + 1);
        ro = rs.setReads({"/old/b"}, kStart + 2);
        CHECK(rs.phase() == Phase::Stopping && ro.commands.size() == 1 &&
              contains(ro.commands[0].line, "\"kind\":\"stop\"") && !ro.effects.empty() &&
              contains(ro.effects[0].text, "old homes"));
        CHECK(!ro.effects.empty() && !shownInTranscript(ro.effects[0]));
        ro = rs.message(Done{1, Outcome::Stopped, std::nullopt, std::nullopt}, kStart + 3);
        CHECK(ended(rs, ro));
        ro = rs.exited("exited with status 0", kStart + 4);     // started again for the prompt to go on
        CHECK(hasArgs(ro, {"--read-dir", "/old/b"}) && !ro.commands.empty());
        CHECK(!ro.commands.empty() &&
              std::find(ro.commands[0].argv.begin(), ro.commands[0].argv.end(), "/old/a") == ro.commands[0].argv.end());
        rs.message(Hello{1, "h", {"limit"}}, kStart + 6);
        ro = rs.setReads({"/old/b", "/old/c"}, kStart + 7);
        CHECK(ro.commands.empty() && rs.phase() == Phase::Working);
        ro = rs.message(Done{2, Outcome::Ok, std::nullopt, std::nullopt}, kStart + 8);
        CHECK(ended(rs, ro) && rs.retiring());

        Config uc = config();
        uc.reads = {"/old/a"};
        Output uo;
        Supervisor us(uc, {}, kStart, &uo);
        uo = us.prompt("one", kStart);
        CHECK(std::find(uo.commands[0].argv.begin(), uo.commands[0].argv.end(), "--read-dir") ==
              uo.commands[0].argv.end());
        us.message(Hello{1, "h"}, kStart + 1);
        uo = us.setReads({}, kStart + 2);    // unlimited: nothing was granted, nothing to tighten
        CHECK(uo.commands.empty() && us.phase() == Phase::Working);
    }
}

// ---- the credential, errors, the session ----

void testCredentialAndErrors() {
    {
        Supervisor s = working();
        Output o = s.message(Credential{Billing::Subscription, "max"}, kStart + 2);
        CHECK(o.credential && o.credential->plan == "max" && o.effects.empty() && s.phase() == Phase::Working);
    }
    for (Billing b : {Billing::ApiKey, Billing::None}) {
        Supervisor s = working();
        s.prompt("waits", kStart + 2);
        Output o = s.message(Credential{b, ""}, kStart + 3);
        CHECK(ended(s, o) && s.held() && (whats(o) == std::vector<What>{What::Notice, What::Cut}));
        CHECK(contains(o.effects[0].text, b == Billing::ApiKey ? "API key" : "no credential"));
        // An API key the harness found is no login fault: the account is not reported signed out, so no renewal and no
        // sign-in is asked for it (the 2026-12-03 loop: a refusal sign-in cannot fix taken as a refused token). No
        // credential at all is one.
        CHECK(b == Billing::ApiKey ? !o.signedIn.has_value() : o.signedIn == std::optional<bool>(false));
        o = s.exited("exited with status 0", kStart + 4);
        CHECK(o.commands.empty() && s.state().waiting.size() == 1 && s.failedStarts() == 0);  // held, not counted
        o = s.prompt("again", kStart + 5);
        CHECK(kinds(o) == std::vector<Kind>{Kind::Start});
    }
    {
        Supervisor s = working();
        Output o = s.message(Error{"unknown id", "none", std::nullopt, ErrorCode::SessionNotFound}, kStart + 2);
        CHECK(whats(o) == std::vector<What>{What::Notice} && contains(o.effects[0].text, "could not be resumed"));
        o = s.message(Error{"it broke", "send again", 1, ErrorCode::Harness}, kStart + 3);
        CHECK(whats(o) == std::vector<What>{What::Error} && o.effects[0].turn == 1);
        CHECK(o.effects[0].text == "ada's driver reports: it broke. send again.");
        o = s.message(Session{"s-9"}, kStart + 4);
        CHECK(o.durable && s.state().session == "s-9" && o.effects.empty());
        o = s.message(Session{"s-9"}, kStart + 5);
        CHECK(!o.durable);
        o = s.message(Done{1, Outcome::Error, std::nullopt, std::nullopt}, kStart + 6);
        CHECK(o.effects.empty() && s.phase() == Phase::Idle);
    }
    // No credential (protocol rule 11): the error and done of the open turn, then the driver exits. The prompt
    // waiting is never written to it: the driver is ended quietly once its turn is done, and none is started again
    // until the person's next prompt.
    {
        Supervisor s = working();
        s.prompt("waits", kStart + 2);
        Output o = s.message(Error{"not signed in", "sign in", 1, ErrorCode::NoCredential}, kStart + 3);
        CHECK(whats(o) == std::vector<What>{What::Error} && s.held() && s.phase() == Phase::Working);
        o = s.message(Done{1, Outcome::Error, std::nullopt, std::nullopt}, kStart + 4);
        CHECK(written(o).empty() && ended(s, o) && o.effects.empty());
        CHECK(s.state().openTurn == 0 && s.state().nextTurn == 2 && s.state().waiting.size() == 1);
        o = s.exited("exited with status 0", kStart + 5);
        CHECK(o.commands.empty() && o.effects.empty() && s.failedStarts() == 0 && s.phase() == Phase::None);
        o = s.prompt("again", kStart + 6);
        CHECK(kinds(o) == std::vector<Kind>{Kind::Start});
    }
    // ... and with no turn open: ended at once.
    {
        Supervisor s = working();
        s.message(Done{1, Outcome::Ok, std::nullopt, std::nullopt}, kStart + 2);
        Output o = s.message(Error{"not signed in", "sign in", std::nullopt, ErrorCode::NoCredential}, kStart + 3);
        CHECK(whats(o) == std::vector<What>{What::Notice} && ended(s, o) && s.held());
        o = s.prompt("waits", kStart + 4);
        CHECK(written(o).empty() && s.phase() == Phase::Ending && !s.held());
        o = s.exited("exited with status 0", kStart + 5);
        CHECK(kinds(o) == std::vector<Kind>{Kind::Start});
    }
    // A driver's cause and fix go into the tab cut to kReportBytes each, however long the line that carried them, and
    // so does the cause the failed-start notice repeats.
    {
        const std::string big(100000, 'c');
        Supervisor s = working();
        Output o = s.message(Error{big, big, 1, ErrorCode::Harness}, kStart + 2);
        CHECK(o.effects.size() == 1 && o.effects[0].text.size() < 2 * kReportBytes + 100);
        o = s.message(Error{big, "f", std::nullopt, ErrorCode::SessionNotFound}, kStart + 3);
        CHECK(o.effects.size() == 1 && o.effects[0].text.size() < kReportBytes + 100);
        s.message(Error{big, big, 1, ErrorCode::Harness}, kStart + 4);
        for (int i = 0; i < 3; ++i) {
            o = s.exited("exited with status 1", kStart + 5);
            CHECK(!o.effects.empty());
            for (const Effect& e : o.effects) {
                CHECK(e.text.size() < 2 * kReportBytes + 400);
            }
            if (i < 2) {
                CHECK(kinds(s.prompt("w", kStart + 5)) == std::vector<Kind>{Kind::Start});
                s.message(Hello{1, "h"}, kStart + 5);
                s.message(Error{big, big, std::nullopt, ErrorCode::Harness}, kStart + 5);
            }
        }
        CHECK(s.held() && contains(o.effects.back().text, "stopped starting"));
    }
}

// ---- stop ----

void testStop() {
    {
        Supervisor s = working();
        s.prompt("old waiting prompt", kStart + 2);
        s.queued("old queued prompt", kStart + 3);
        const Output o = s.resetContext(false, kStart + 4);
        CHECK(ended(s, o) && kinds(o) == (std::vector<Kind>{Kind::Write, Kind::CloseInput}));
        CHECK(s.queue().empty() && s.state().waiting.empty() && s.state().openTurn == 0);
        CHECK(s.state().nextTurn == 2);
        CHECK(s.message(Done{1, Outcome::Ok, std::nullopt, std::nullopt}, kStart + 5).effects.empty());
        CHECK(s.exited("ended", kStart + 6).commands.empty());
        s.prompt("fresh prompt", kStart + 7);
        CHECK(sends(s.message(Hello{1, "h"}, kStart + 8), 2, "fresh prompt"));
    }
    Supervisor none = make();
    CHECK(none.stop(kStart).commands.empty());
    {
        // A stop while the driver starts cancels the turn about to begin: its prompt is never written, and the turn
        // number is not used. The driver keeps starting; the next prompt waiting, or queued, goes once it is up.
        Supervisor starting = make();
        starting.prompt("x", kStart);
        starting.prompt("y", kStart);
        starting.queued("q", kStart);
        Output o = starting.stop(kStart + 1);
        CHECK(whats(o) == std::vector<What>{What::Stopped} && o.effects[0].turn == 0 && o.durable);
        CHECK(o.commands.empty() && starting.phase() == Phase::Starting);
        CHECK(starting.state().waiting == std::vector<std::string>{"y"} && starting.queue().size() == 1);
        o = starting.stop(kStart + 2);
        CHECK(whats(o) == std::vector<What>{What::Stopped} && starting.state().waiting.empty());
        o = starting.message(Hello{1, "h"}, kStart + 3);
        CHECK(o.taken == 1 && sends(o, 1, "q") && starting.queue().empty());
    }
    {
        // A stop while starting with nothing left waiting changes nothing; the cancelled prompt never comes back: not
        // when the start fails (a failed start, and no other started, as nothing waits), nor after a restart.
        Supervisor s = make();
        s.prompt("x", kStart);
        s.stop(kStart + 1);
        Output o = s.stop(kStart + 2);
        CHECK(o.effects.empty() && o.commands.empty() && !o.durable && s.phase() == Phase::Starting);
        o = s.exited("exited with status 1", kStart + 3);
        CHECK(s.failedStarts() == 1 && o.commands.empty() && s.phase() == Phase::None);
        Output first;
        Supervisor r(config(), s.state(), kStart + 4, &first);
        CHECK(first.effects.empty() && first.commands.empty() && r.state().waiting.empty());
    }
    {
        // Nothing running, with a prompt waiting: a driver being ended (a new one starts for it once it is gone), or
        // starting held back after failed starts. The stop changes nothing, and the prompt still goes.
        Supervisor ending = working();
        ending.prompt("b", kStart + 2);
        ending.refused("line 3: not JSON", kStart + 3);
        CHECK(ending.phase() == Phase::Ending);
        Output o = ending.stop(kStart + 4);
        CHECK(o.effects.empty() && o.commands.empty() && !o.durable);
        CHECK(ending.state().waiting == std::vector<std::string>{"b"});
        Supervisor held = make();
        held.prompt("x", kStart);
        for (int i = 0; i < 3; ++i) {
            held.exited("could not be started: no such file", kStart + 1);
        }
        CHECK(held.held() && held.phase() == Phase::None);
        o = held.stop(kStart + 2);
        CHECK(o.effects.empty() && o.commands.empty() && !o.durable);
        CHECK(held.state().waiting == std::vector<std::string>{"x"});
    }
    Supervisor s = working();
    Output o = s.stop(kStart + 2);
    CHECK(written(o) == std::vector<ServerMessage>{Stop{1}} && s.phase() == Phase::Stopping);
    CHECK(s.stop(kStart + 3).commands.empty());     // one stop out at a time
    s.message(Text{1, "so far"}, kStart + 4);
    o = s.message(Done{1, Outcome::Stopped, std::nullopt, std::nullopt}, kStart + 5);
    CHECK((whats(o) == std::vector<What>{What::Reply, What::Stopped}) && s.phase() == Phase::Idle && !s.deadline());
    Supervisor idle = working();
    idle.message(Done{1, Outcome::Ok, std::nullopt, std::nullopt}, kStart + 2);
    CHECK(idle.stop(kStart + 3).commands.empty());
}

// Stops hammered, in order, with prompts queued: each ends the turn running when it arrives, those that find the turn
// already stopping or nothing running change nothing, and none is kept for a later turn. Nothing queued is lost.
void testStopHammered() {
    Supervisor s = working("go");
    for (const char* q : {"q1", "q2", "q3"}) {
        s.queued(q, kStart + 2);
    }
    std::uint64_t turn = 1;
    for (int round = 0; round < 3; ++round) {
        Output o = s.stop(kStart + 3);
        CHECK(written(o) == std::vector<ServerMessage>{Stop{turn}});
        for (int i = 0; i < 4; ++i) {
            const sync::DriverState before = s.state();
            o = s.stop(kStart + 4);
            CHECK(o.effects.empty() && o.commands.empty() && !o.durable && s.state().waiting == before.waiting);
        }
        o = s.message(Done{turn, Outcome::Stopped, std::nullopt, std::nullopt}, kStart + 5);
        ++turn;
        CHECK(o.taken == 1 && sends(o, turn, "q" + std::to_string(round + 1)));
        CHECK(s.queue().size() == static_cast<std::size_t>(2 - round));
    }
    Output o = s.message(Done{turn, Outcome::Ok, std::nullopt, std::nullopt}, kStart + 6);
    CHECK(o.taken == 0 && s.phase() == Phase::Idle);
    for (int i = 0; i < 5; ++i) {
        o = s.stop(kStart + 7);
        CHECK(o.effects.empty() && o.commands.empty() && !o.durable);
    }
    o = s.prompt("last", kStart + 8);
    CHECK(sends(o, turn + 1, "last"));
    o = s.message(Done{turn + 1, Outcome::Ok, std::nullopt, std::nullopt}, kStart + 9);
    CHECK(whats(o).empty() && s.phase() == Phase::Idle && s.state().nextTurn == turn + 2);
}

// ---- native peer messaging: which bus-send is the live session's ----

// The open turn's send is taken, and so is one from a turn the harness began itself once the Nexus turn is done (a
// background agent's result, delivered with no Nexus turn open), naming the last turn. Refused: any other turn, a turn
// of an earlier driver, while a stop is written, while the driver starts or is being ended, and with no driver.
void testBusSend() {
    Supervisor s = working("one");
    CHECK(s.takesBusSend(1) && !s.takesBusSend(0) && !s.takesBusSend(2));
    s.message(Done{1, Outcome::Ok, std::nullopt, std::nullopt}, kStart + 2);
    CHECK(s.phase() == Phase::Idle && s.state().openTurn == 0);
    CHECK(s.takesBusSend(1));                       // the harness's own turn, after the nexus turn's done
    CHECK(!s.takesBusSend(0) && !s.takesBusSend(2));
    s.prompt("two", kStart + 3);
    CHECK(s.phase() == Phase::Working && s.takesBusSend(2) && !s.takesBusSend(1));
    s.stop(kStart + 4);
    CHECK(s.phase() == Phase::Stopping && !s.takesBusSend(2) && !s.takesBusSend(1));
    s.message(Done{2, Outcome::Stopped, std::nullopt, std::nullopt}, kStart + 5);
    CHECK(s.phase() == Phase::Idle && s.takesBusSend(2));
    // Being ended (a line it broke), then gone: nothing is taken.
    s.refused("line 9: not JSON", kStart + 6);
    CHECK(s.phase() == Phase::Ending && !s.takesBusSend(2));
    s.exited("exited with status 3", kStart + 7);
    CHECK(s.phase() == Phase::None && !s.takesBusSend(2));
    // A driver starting is not yet the session's: it was sent no turn.
    s.prompt("three", kStart + 8);
    CHECK(s.phase() == Phase::Starting && !s.takesBusSend(2) && !s.takesBusSend(3));

    // A driver started after a restart was sent turn 7 only: a send naming an earlier driver's turn is refused.
    sync::DriverState later;
    later.nextTurn = 7;
    Supervisor r = make(later);
    r.prompt("x", kStart);
    r.message(Hello{1, "h"}, kStart + 1);
    r.message(Done{7, Outcome::Ok, std::nullopt, std::nullopt}, kStart + 2);
    CHECK(r.phase() == Phase::Idle && r.takesBusSend(7) && !r.takesBusSend(6));
}

// ---- the AI taken out of ais.json, and added back ----

// A removal with a turn open stops it as the person's stop does (a stop line, then the turn ends at its done) and ends
// the driver once it is idle. While the AI is out nothing is taken from the queue and no driver starts; once it is
// added back the queue goes on. A removal while the driver starts ends it quietly and keeps what waits.
void testAIRemoved() {
    {
        Supervisor s = working("go");
        s.queued("q1", kStart + 2);
        s.queued("q2", kStart + 2);
        Output o = s.setPresent(false, kStart + 3);
        CHECK(written(o) == std::vector<ServerMessage>{Stop{1}} && s.phase() == Phase::Stopping && !s.present());
        CHECK(s.deadline() && *s.deadline() == kStart + 3 + 200);
        CHECK(s.activity() == sync::Activity::Busy);     // the turn runs until its done
        o = s.message(Done{1, Outcome::Stopped, std::nullopt, std::nullopt}, kStart + 4);
        CHECK(o.taken == 0 && whats(o) == std::vector<What>{What::Stopped} && ended(s, o));
        CHECK(s.activity() == sync::Activity::Down);
        CHECK(s.state().openTurn == 0 && (s.queue() == std::vector<std::string>{"q1", "q2"}));
        o = s.exited("exited with status 0", kStart + 5);
        CHECK(o.commands.empty() && o.taken == 0 && s.phase() == Phase::None && s.failedStarts() == 0);
        o = s.queued("q3", kStart + 6);
        CHECK(o.taken == 0 && o.commands.empty() && s.queue().size() == 3 && s.state().waiting.empty());
        CHECK(s.setPresent(false, kStart + 7).commands.empty());     // no change, nothing done
        o = s.setPresent(true, kStart + 8);
        CHECK(o.taken == 1 && kinds(o) == std::vector<Kind>{Kind::Start} && s.phase() == Phase::Starting);
        CHECK(s.state().waiting == std::vector<std::string>{"q1"} && (s.queue() == std::vector<std::string>{"q2", "q3"}));
        o = s.message(Hello{1, "h"}, kStart + 9);
        CHECK(sends(o, 2, "q1"));
    }
    {
        // The stop's deadline cuts a turn that does not end, as for the person's stop.
        Supervisor s = working("go");
        s.setPresent(false, kStart + 2);
        Output o = s.tick(kStart + 2 + 199);
        CHECK(o.commands.empty() && s.phase() == Phase::Stopping);
        o = s.tick(kStart + 2 + 200);
        CHECK(s.state().openTurn == 0 && s.phase() == Phase::Ending && !o.commands.empty());
    }
    {
        // Starting: ended quietly, the prompt kept waiting, no failed start counted; it goes once the AI is back.
        Supervisor s = make();
        s.prompt("x", kStart);
        Output o = s.setPresent(false, kStart + 1);
        CHECK(s.phase() == Phase::Ending && s.state().waiting == std::vector<std::string>{"x"});
        o = s.exited("exited with status 0", kStart + 2);
        CHECK(o.commands.empty() && s.phase() == Phase::None && s.failedStarts() == 0);
        o = s.setPresent(true, kStart + 3);
        CHECK(kinds(o) == std::vector<Kind>{Kind::Start});
    }
    {
        // Idle: the driver is ended; nothing else changes.
        Supervisor s = working("go");
        s.message(Done{1, Outcome::Ok, std::nullopt, std::nullopt}, kStart + 2);
        Output o = s.setPresent(false, kStart + 3);
        CHECK(ended(s, o) && o.effects.empty());
    }
}

// The hub's side of a removal, with one session's supervisor as its responder (as server/drivers.cpp runs one per
// session, without the process): the hub's reload gives the notice and tells the responder, which tells the
// supervisor. The queue is the store's and the supervisor's, both kept.
class OneDriver : public sync::Responder {
public:
    explicit OneDriver(Millis* now) : now_(now), sup(config(), {}, *now, &last) {}
    sync::SessionInfo defaults(const std::string& aiName) const override {
        sync::SessionInfo i;
        i.aiName = aiName;
        i.harness = "claude";
        return i;
    }
    std::vector<sync::SessionChange> send(sync::SessionId, const std::string& prompt) override {
        last = sup.prompt(prompt, *now_);
        return {};
    }
    std::vector<sync::SessionChange> queue(sync::SessionId, const std::string& prompt) override {
        last = sup.queued(prompt, *now_);
        sync::SessionChange c;
        c.prompt = prompt;
        return {c};
    }
    std::vector<sync::SessionChange> stop(sync::SessionId) override {
        last = sup.stop(*now_);
        return {};
    }
    std::vector<sync::SessionChange> takeQueue(sync::SessionId, const std::string& join) override {
        joins.push_back(join);
        last = sup.takeQueue(join, *now_);
        return {};
    }
    void sent(sync::SessionId, bool) override {}
    void configured(sync::SessionId, const sync::SessionInfo&) override {}
    void present(sync::SessionId, bool present) override {
        presents.push_back(present);
        last = sup.setPresent(present, *now_);
    }

private:
    Millis* now_;

public:
    Output last;    // declared before sup, which writes its first output here
    Supervisor sup;
    std::vector<bool> presents;
    std::vector<std::string> joins;     // each take-queue the hub passed on, by its join text
};

// A reload that drops the AI with a turn open: the turn is stopped by the stop line and ends at its done, the
// driver is ended, the session's transcript has the notice, its queue is kept, and nothing starts while the AI is
// out (a reload that keeps it out, a prompt queued meanwhile). A reload that adds it back lets the queue go on.
void testHubAIRemoved() {
    Millis now = kStart;
    sync::MemoryStore store;
    OneDriver responder(&now);
    sync::Hub hub(store, {}, &responder);
    accounts::Registry withAda;
    withAda.ais = {{"ada", {}, ""}};
    hub.useAccounts(withAda, nullptr);
    std::string why;
    CHECK(hub.apply(sync::Action{1, sync::ActionKind::Ensure, 0, "ada", "", ""}, &why, "w"));
    CHECK(store.find(1) != nullptr);
    responder.sup.prompt("go", now);
    responder.sup.message(Hello{1, "h"}, ++now);
    CHECK(responder.sup.phase() == Phase::Working);
    CHECK(hub.apply(sync::Action{2, sync::ActionKind::Queue, 1, "", "q1", ""}, &why, "w"));
    CHECK(hub.apply(sync::Action{3, sync::ActionKind::Queue, 1, "", "q2", ""}, &why, "w"));
    CHECK((store.find(1)->queue == std::vector<std::string>{"q1", "q2"}) && responder.sup.queue().size() == 2);

    std::vector<std::string> report;
    const std::size_t entries = store.find(1)->transcript.size();
    CHECK(hub.applyAccounts(accounts::Registry{}, "reload", &report));
    CHECK(responder.presents == std::vector<bool>{false});
    CHECK(written(responder.last) == std::vector<ServerMessage>{Stop{1}} && responder.sup.phase() == Phase::Stopping);
    // Nothing written into the conversation: the hub's server log has it (AGENTS.md).
    CHECK(store.find(1)->transcript.size() == entries);
    Output o = responder.sup.message(Done{1, Outcome::Stopped, std::nullopt, std::nullopt}, ++now);
    CHECK(o.taken == 0 && ended(responder.sup, o));
    o = responder.sup.exited("exited with status 0", ++now);
    CHECK(o.commands.empty() && responder.sup.phase() == Phase::None);
    // While out: a reload that keeps it out tells nobody; a prompt queued is kept, and starts nothing.
    CHECK(hub.applyAccounts(accounts::Registry{}, "reload again", &report));
    CHECK(responder.presents.size() == 1 && store.find(1)->transcript.size() == entries);
    CHECK(hub.apply(sync::Action{4, sync::ActionKind::Queue, 1, "", "q3", ""}, &why, "w"));
    CHECK(responder.last.commands.empty() && responder.last.taken == 0 && responder.sup.queue().size() == 3);
    CHECK((store.find(1)->queue == std::vector<std::string>{"q1", "q2", "q3"}));
    // Added back: the oldest queued prompt is taken and a driver starts for it.
    CHECK(hub.applyAccounts(withAda, "reload", &report));
    CHECK((responder.presents == std::vector<bool>{false, true}));
    CHECK(responder.last.taken == 1 && kinds(responder.last) == std::vector<Kind>{Kind::Start});
    CHECK(responder.sup.state().waiting == std::vector<std::string>{"q1"});
}

// ---- an empty Enter with prompts queued: the turn stopped, the queue the next turn's one prompt ----

void testTakeQueue() {
    const Done stopped{1, Outcome::Stopped, std::nullopt, std::nullopt};
    {
        // A turn open and three prompts queued: the turn is stopped as Command-Escape stops it, and at its done every
        // queued prompt, oldest first, goes as turn 2's one prompt, joined by the join text: one person's entry, one
        // send, each prompt once. Pressed again while the stop is out, nothing more is written.
        Supervisor s = working("go");
        for (const char* q : {"q1", "q2", "q3"}) {
            s.queued(q, kStart + 2);
        }
        Output o = s.takeQueue("\n\n", kStart + 3);
        CHECK(written(o) == std::vector<ServerMessage>{Stop{1}} && s.phase() == Phase::Stopping && s.joining());
        CHECK(o.taken == 0 && o.effects.empty() && s.queue().size() == 3);
        o = s.takeQueue("\n\n", kStart + 4);
        CHECK(o.commands.empty() && o.effects.empty() && s.phase() == Phase::Stopping);
        o = s.message(stopped, kStart + 5);
        CHECK((whats(o) == std::vector<What>{What::Stopped, What::Prompt}));
        CHECK(o.taken == 3 && o.effects.size() == 2 && o.effects[1].text == "q1\n\nq2\n\nq3");
        CHECK(sends(o, 2, "q1\n\nq2\n\nq3") && s.queue().empty() && !s.joining());
        CHECK(s.state().openTurn == 2 && s.state().waiting.empty());
        // The turn after it takes the queue one prompt per turn again.
        s.queued("q4", kStart + 6);
        s.queued("q5", kStart + 6);
        o = s.message(Done{2, Outcome::Ok, std::nullopt, std::nullopt}, kStart + 7);
        CHECK(o.taken == 1 && sends(o, 3, "q4") && s.queue() == std::vector<std::string>{"q5"});
    }
    {
        // A prompt queued after the Enter, before the stopped turn's done, goes with the rest.
        Supervisor s = working("go");
        s.queued("a", kStart + 2);
        s.takeQueue("+", kStart + 3);
        s.queued("b", kStart + 4);
        const Output o = s.message(stopped, kStart + 5);
        CHECK(o.taken == 2 && sends(o, 2, "a+b"));
    }
    {
        // The stop already out (Command-Escape first): no second stop, and the queue still goes as one prompt.
        Supervisor s = working("go");
        s.queued("a", kStart + 2);
        s.queued("b", kStart + 2);
        CHECK(written(s.stop(kStart + 3)) == std::vector<ServerMessage>{Stop{1}});
        Output o = s.takeQueue("\n\n", kStart + 4);
        CHECK(o.commands.empty() && s.joining());
        o = s.message(stopped, kStart + 5);
        CHECK(o.taken == 2 && sends(o, 2, "a\n\nb"));
    }
    {
        // Past the hub's text limit (this config's maxEntryBytes, 10) the rest waits, joined the same way next turn:
        // each prompt once, in order.
        Supervisor s = working("go");
        for (const char* q : {"1234", "5678", "9a"}) {
            s.queued(q, kStart + 2);
        }
        s.takeQueue("\n\n", kStart + 3);
        Output o = s.message(stopped, kStart + 4);
        CHECK(o.taken == 2 && sends(o, 2, "1234\n\n5678") && s.queue() == std::vector<std::string>{"9a"});
        CHECK(s.joining());
        o = s.message(Done{2, Outcome::Ok, std::nullopt, std::nullopt}, kStart + 5);
        CHECK(o.taken == 1 && sends(o, 3, "9a") && !s.joining());
    }
    {
        // A turn open with nothing queued: nothing is stopped, and a prompt queued later goes one per turn.
        Supervisor s = working("go");
        Output o = s.takeQueue("\n\n", kStart + 2);
        CHECK(o.commands.empty() && o.effects.empty() && !o.durable && s.phase() == Phase::Working && !s.joining());
        s.queued("q", kStart + 3);
        o = s.message(Done{1, Outcome::Ok, std::nullopt, std::nullopt}, kStart + 4);
        CHECK(o.taken == 1 && sends(o, 2, "q"));
        // Idle, nothing open: nothing to stop and nothing kept for later.
        s.message(Done{2, Outcome::Ok, std::nullopt, std::nullopt}, kStart + 5);
        CHECK(s.phase() == Phase::Idle);
        o = s.takeQueue("\n\n", kStart + 6);
        CHECK(o.commands.empty() && o.effects.empty() && !s.joining());
        // Starting, a prompt waiting and one queued: no turn is open, so nothing is cancelled or joined.
        Supervisor starting = make();
        starting.prompt("x", kStart);
        starting.queued("q", kStart);
        o = starting.takeQueue("\n\n", kStart + 1);
        CHECK(o.commands.empty() && o.effects.empty() && !starting.joining() &&
              starting.state().waiting == std::vector<std::string>{"x"});
    }
    {
        // A driver that exits instead: the stopped turn is cut, and the queue still goes as one prompt, to the next
        // driver.
        Supervisor s = working("go");
        s.queued("a", kStart + 2);
        s.queued("b", kStart + 2);
        s.takeQueue("\n\n", kStart + 3);
        Output o = s.exited("exited with status 1", kStart + 4);
        CHECK(o.taken == 2 && s.state().waiting == std::vector<std::string>{"a\n\nb"} && s.queue().empty());
    }
    {
        // /clear after the Enter discards the queue on purpose, and nothing is joined later.
        Supervisor s = working("go");
        s.queued("a", kStart + 2);
        s.takeQueue("\n\n", kStart + 3);
        s.resetContext(false, kStart + 4);
        CHECK(!s.joining() && s.queue().empty());
    }

    // Through the hub, with the shipped server policy deciding (policy/rules/server.star take_queue): with a turn open
    // and prompts queued the responder is told to take the queue, joined by a blank line; idle, or with nothing queued,
    // the action is counted and nothing is stopped.
    Millis now = kStart;
    sync::MemoryStore store;
    OneDriver responder(&now);
    sync::Hub hub(store, {}, &responder);
    std::string why;
    CHECK(hub.apply(sync::Action{1, sync::ActionKind::Ensure, 0, "ada", "", ""}, &why, "w"));
    const sync::SessionId id = 1;
    const auto take = [&](std::uint64_t num, const char* text = "") {
        why.clear();
        const bool ok = hub.apply(sync::Action{num, sync::ActionKind::TakeQueue, id, "", text, ""}, &why, "w");
        if (!ok && !why.empty())
            std::fprintf(stderr, "  take-queue %llu: %s\n", static_cast<unsigned long long>(num), why.c_str());
        return ok;
    };
    CHECK(take(2));
    CHECK(responder.joins.empty() && store.applied("w") == 2);   // idle: counted, nothing taken
    responder.sup.prompt("go", now);
    responder.sup.message(Hello{1, "h"}, ++now);
    // The store holds the open turn as the server's run of the driver's output commits it.
    CHECK(store.commit(id, {sync::SessionChange{nullptr, {}, responder.sup.state()}}, "", 0, nullptr));
    CHECK(take(3));
    CHECK(responder.joins.empty() && responder.sup.phase() == Phase::Working);   // nothing queued: the turn runs on
    CHECK(hub.apply(sync::Action{4, sync::ActionKind::Queue, id, "", "one", ""}, &why, "w"));
    CHECK(hub.apply(sync::Action{5, sync::ActionKind::Queue, id, "", "two", ""}, &why, "w"));
    CHECK(take(6));
    CHECK(responder.joins == std::vector<std::string>{"\n\n"} && store.applied("w") == 6);
    CHECK(written(responder.last) == std::vector<ServerMessage>{Stop{1}});
    const Output o = responder.sup.message(stopped, ++now);
    CHECK(o.taken == 2 && sends(o, 2, "one\n\ntwo"));
    // A take-queue that carries text is refused and counted.
    CHECK(!take(7, "text"));
    CHECK(store.applied("w") == 7 && responder.joins.size() == 1);
}

// ---- the queue: one per turn, at the turn's end, oldest first, each once ----

void testQueue() {
    const Done ok{1, Outcome::Ok, std::nullopt, std::nullopt};
    {
        // No turn open and nothing waiting: taken at once, and a driver started for it.
        Supervisor s = make();
        Output o = s.queued("q1", kStart);
        CHECK(o.taken == 1 && whats(o) == std::vector<What>{What::Prompt} && o.effects[0].text == "q1" && o.durable);
        CHECK(s.queue().empty() && s.state().waiting == std::vector<std::string>{"q1"});
        CHECK(kinds(o) == std::vector<Kind>{Kind::Start});
        o = s.message(Hello{1, "h"}, kStart + 1);
        CHECK(sends(o, 1, "q1") && o.taken == 0);
    }
    {
        // While a turn is open the queue holds; each turn's end takes the oldest, and writes it as the next turn.
        Supervisor s = working();
        Output o = s.queued("q1", kStart + 2);
        CHECK(o.taken == 0 && o.effects.empty() && o.commands.empty() && !o.durable);
        o = s.queued("q2", kStart + 3);
        CHECK(o.taken == 0 && (s.queue() == std::vector<std::string>{"q1", "q2"}));
        o = s.message(ok, kStart + 4);
        CHECK(o.taken == 1 && whats(o) == std::vector<What>{What::Prompt} && o.effects[0].text == "q1");
        CHECK(sends(o, 2, "q1") && s.state().openTurn == 2 && s.queue() == std::vector<std::string>{"q2"});
        o = s.message(Done{2, Outcome::Ok, std::nullopt, std::nullopt}, kStart + 5);
        CHECK(o.taken == 1 && sends(o, 3, "q2") && s.queue().empty());
        o = s.message(Done{3, Outcome::Ok, std::nullopt, std::nullopt}, kStart + 6);
        CHECK(o.taken == 0 && o.commands.empty() && s.phase() == Phase::Idle);
    }
    {
        // A prompt sent while a turn is open goes before the queue: it was sent, the queue is for later.
        Supervisor s = working();
        s.queued("q1", kStart + 2);
        s.prompt("s1", kStart + 3);
        Output o = s.message(ok, kStart + 4);
        CHECK(o.taken == 0 && sends(o, 2, "s1") && s.queue() == std::vector<std::string>{"q1"});
        o = s.message(Done{2, Outcome::Ok, std::nullopt, std::nullopt}, kStart + 5);
        CHECK(o.taken == 1 && sends(o, 3, "q1"));
    }
    {
        // A stopped turn is a turn's end: the next queued prompt goes.
        Supervisor s = working();
        s.queued("q1", kStart + 2);
        Output o = s.stop(kStart + 3);
        CHECK(o.taken == 0 && written(o) == std::vector<ServerMessage>{Stop{1}});
        o = s.message(Done{1, Outcome::Stopped, std::nullopt, std::nullopt}, kStart + 4);
        CHECK((whats(o) == std::vector<What>{What::Stopped, What::Prompt}) && o.taken == 1 && sends(o, 2, "q1"));
    }
    {
        // So is a turn cut by the driver's exit: the prompt waits for the next driver, which is started for it.
        Supervisor s = working();
        s.queued("q1", kStart + 2);
        Output o = s.exited("exited with status 1", kStart + 3);
        CHECK((whats(o) == std::vector<What>{What::Notice, What::Cut, What::Prompt}) && o.taken == 1);
        CHECK(s.state().waiting == std::vector<std::string>{"q1"} && kinds(o) == std::vector<Kind>{Kind::Start});
    }
    {
        // Queuing lifts the hold that failed starts put on starting drivers, as a prompt does.
        Supervisor s = make();
        s.prompt("x", kStart);
        for (int i = 0; i < 3; ++i) {
            s.exited("could not be started: no such file", kStart + 1);
        }
        CHECK(s.held() && s.state().waiting == std::vector<std::string>{"x"});
        Output o = s.queued("q1", kStart + 2);
        CHECK(!s.held() && s.failedStarts() == 0 && o.taken == 0 && kinds(o) == std::vector<Kind>{Kind::Start});
        CHECK(s.queue() == std::vector<std::string>{"q1"});     // "x" waits ahead of it
    }
    {
        // With no driver configured nothing is taken, at a turn's end or a restart, and the AI shows down once no
        // turn runs: the queue stays as it is until a driver is configured again, which takes the oldest. A prompt
        // still waiting fails its start, honestly.
        Supervisor s = working();
        Output o = s.configure({}, "/w", "the test's table", kStart + 1);
        CHECK(o.taken == 0 && o.commands.empty() && s.activity() == sync::Activity::Busy);
        s.queued("q1", kStart + 2);
        o = s.message(ok, kStart + 3);
        CHECK(o.taken == 0 && o.commands.empty() && s.queue() == std::vector<std::string>{"q1"});
        CHECK(s.activity() == sync::Activity::Down);
        o = s.configure({"drv"}, "/w", "the test's table", kStart + 4);
        CHECK(o.taken == 1 && sends(o, 2, "q1") && s.queue().empty() && s.activity() == sync::Activity::Busy);
        Config none = config();
        none.command.clear();
        sync::DriverState open;
        open.nextTurn = 4;
        open.openTurn = 3;
        Output first;
        Supervisor r(none, open, kStart, &first, {"q1"});
        // It was working: told to go on, which waits for a driver as the queue does (a start with no command, as a
        // prompt to an AI with no driver gives).
        CHECK((whats(first) == std::vector<What>{What::Cut}) && first.taken == 0);
        CHECK(kinds(first) == std::vector<Kind>{Kind::Start} && first.commands[0].argv.empty());
        CHECK(r.queue() == std::vector<std::string>{"q1"} &&
              r.state().waiting == std::vector<std::string>{kInterruptedPrompt});
        Output started;
        Supervisor w(none, sync::DriverState{}, kStart, &started);
        CHECK(w.activity() == sync::Activity::Down);     // no driver configured: down, not waiting for the person
        o = w.prompt("x", kStart);
        CHECK(kinds(o) == std::vector<Kind>{Kind::Start} && o.commands[0].argv.empty());
    }
    {
        // A server stopping takes nothing from the queue: it stays, durable, for the next server.
        Supervisor s = make();
        s.shutdown(kStart);
        Output o = s.queued("q1", kStart + 1);
        CHECK(o.taken == 0 && o.effects.empty() && o.commands.empty() && s.queue() == std::vector<std::string>{"q1"});
    }
    {
        // A restart cuts the open turn, and the AI, working, is told to go on first: the queue waits behind it, and
        // its oldest prompt is taken at that turn's end.
        sync::DriverState open;
        open.nextTurn = 4;
        open.openTurn = 3;
        Output first;
        Supervisor s(config(), open, kStart, &first, {"q1", "q2"});
        CHECK((whats(first) == std::vector<What>{What::Cut}) && first.taken == 0 && first.durable);
        CHECK((s.queue() == std::vector<std::string>{"q1", "q2"}) && kinds(first) == std::vector<Kind>{Kind::Start});
        Output o = s.message(Hello{1, "h"}, kStart + 1);
        CHECK(sends(o, 4, kInterruptedPrompt));
        o = s.message(Done{4, Outcome::Ok, std::nullopt, std::nullopt}, kStart + 2);
        CHECK(o.taken == 1 && sends(o, 5, "q1") && s.queue() == std::vector<std::string>{"q2"});
    }
    {
        // A queued prompt that cannot be written as a protocol line (not UTF-8) leaves the queue with a notice, and the
        // next is taken in its place.
        Supervisor s = working();
        s.queued("\xff", kStart + 2);
        s.queued("q2", kStart + 3);
        Output o = s.message(ok, kStart + 4);
        CHECK((whats(o) == std::vector<What>{What::Notice, What::Prompt}) && o.taken == 2 && sends(o, 2, "q2"));
        CHECK(contains(o.effects[0].text, "A queued prompt to ada was not sent") && s.queue().empty());
    }
}

// ---- shutdown, from every phase ----

void testShutdown() {
    {
        Supervisor s = make();
        Output o = s.shutdown(kStart);
        CHECK(o.effects.empty() && o.commands.empty() && s.shuttingDown());
        o = s.prompt("x", kStart);     // waits for the next server
        CHECK(o.commands.empty() && s.state().waiting.size() == 1);
        CHECK(s.shutdown(kStart).commands.empty());
    }
    auto quiet = [](Supervisor& s) {
        Output o = s.shutdown(kStart + 50);
        CHECK(o.effects.empty() && ended(s, o));
        o = s.exited("exited with status 0", kStart + 51);
        CHECK(o.effects.empty() && o.commands.empty() && s.phase() == Phase::None && s.failedStarts() == 0);
    };
    Supervisor starting = make();
    starting.prompt("x", kStart);
    quiet(starting);
    CHECK(starting.state().waiting.size() == 1);    // durable, for the next server
    Supervisor idle = working();
    idle.message(Done{1, Outcome::Ok, std::nullopt, std::nullopt}, kStart + 2);
    quiet(idle);
    for (bool stopping : {false, true}) {
        Supervisor s = working();
        if (stopping) {
            s.stop(kStart + 2);
        }
        s.prompt("waits", kStart + 3);
        Output o = s.shutdown(kStart + 4);
        CHECK(ended(s, o) && (whats(o) == std::vector<What>{What::Notice, What::Cut}));
        CHECK(contains(o.effects[0].text, "nexus-server is stopping"));
        o = s.exited("exited with status 0", kStart + 5);
        CHECK(o.commands.empty() && s.state().waiting.size() == 1);
    }
    {
        Supervisor s = working();
        s.refused("x", kStart + 2);
        Output o = s.shutdown(kStart + 3);
        CHECK(o.effects.empty() && o.commands.empty() && s.stage() == Stage::Closed);
        CHECK(s.tick(kStart + 52).commands.size() == 1);    // the grace periods still run
    }
}

// ---- restart: what the server finds ----

void testRestart() {
    sync::DriverState open;
    open.nextTurn = 5;
    open.openTurn = 4;
    open.session = "s";
    open.sessionAccount = std::string();    // the harness session is this account's: the start resumes it
    Output first;
    Supervisor s = make(open, &first);
    // A turn left open by a server from before the working mark: it was working, so it is told to go on, by a system
    // prompt that makes no effect.
    CHECK((whats(first) == std::vector<What>{What::Cut}) && first.effects[0].turn == 4 && first.durable);
    CHECK(s.state().waiting == std::vector<std::string>{kInterruptedPrompt});
    CHECK(contains(first.effects[0].text, "nexus-server restarted"));
    CHECK(s.state().openTurn == 0 && s.state().nextTurn == 5 && s.state().session == "s");
    CHECK(s.state().waiting == std::vector<std::string>{kInterruptedPrompt} && !s.state().working);
    CHECK(kinds(first) == std::vector<Kind>{Kind::Start});

    sync::DriverState waiting;
    waiting.nextTurn = 3;
    waiting.waiting = {"w1", "w2"};
    Supervisor w = make(waiting, &first);
    CHECK(first.effects.empty() && kinds(first) == std::vector<Kind>{Kind::Start});
    Output o = w.message(Hello{1, "h"}, kStart + 1);
    CHECK(sends(o, 3, "w1"));
}

// ---- interrupted: an AI working when the server stopped is told to go on, once ----

// The durable state a step left, as the store holds it for the next server.
sync::DriverState committed(const Supervisor& s) { return s.state(); }

void testInterrupted() {
    const std::string resume = kInterruptedPrompt;
    CHECK(resume == "The session was interrupted. Please continue");

    // The mark follows the work: a turn open marks it, its done clears it, each in the step that changes it.
    Supervisor s = working("build it");
    CHECK(s.state().working);
    Output o = s.message(Done{1, Outcome::Ok, std::nullopt, std::nullopt}, kStart + 2);
    CHECK(o.durable && !s.state().working);

    // A clean stop with a turn open: the stop cuts the turn, and keeps the mark for the next server.
    Supervisor w = working("build it");
    o = w.shutdown(kStart + 2);
    CHECK(o.durable && w.state().openTurn == 0 && w.state().working);
    o = w.exited("exited with status 0", kStart + 3);
    CHECK(w.state().working);
    Output first;
    Supervisor next = make(committed(w), &first);
    // A system prompt, as a wake is: it waits, durable, and nothing shows it (Glenn, 2026-11-30).
    CHECK(first.effects.empty() && first.durable);
    CHECK(next.state().waiting == std::vector<std::string>{resume} && !next.state().working);
    // Busy from the server's start: its driver starts for the prompt, and the prompt goes once it says hello.
    CHECK(next.activity() == sync::Activity::Busy && kinds(first) == std::vector<Kind>{Kind::Start});
    o = next.message(Hello{1, "h"}, kStart + 4);
    CHECK(sends(o, 2, resume) && next.state().waiting.empty() && next.state().working);
    // Once only: a server that starts again from the step that wrote the prompt, before it was sent, finds it
    // waiting, not owed again.
    sync::DriverState written = committed(w);
    written.working = false;
    written.waiting = {resume};
    Output second;
    Supervisor beforeSend = make(written, &second);
    CHECK(second.effects.empty() && beforeSend.state().waiting == std::vector<std::string>{resume});

    // A crash with a turn open: the store holds the open turn and the mark; the turn is cut and the AI told.
    Supervisor crashed = working("build it");
    Supervisor restarted = make(committed(crashed), &first);
    CHECK((whats(first) == std::vector<What>{What::Cut}) && !shownInTranscript(first.effects[0]));
    CHECK(restarted.state().waiting == std::vector<std::string>{resume});

    // Background agents with no turn open are work too: the mark stays while they run, and a stop then is told.
    Supervisor agents = working("spawn them");
    agents.message(ChildAgents{2}, kStart + 2);
    agents.message(Done{1, Outcome::Ok, std::nullopt, std::nullopt}, kStart + 3);
    CHECK(agents.state().openTurn == 0 && agents.state().working);
    Supervisor fromAgents = make(committed(agents), &first);
    CHECK(first.effects.empty() && fromAgents.state().waiting.front() == resume);
    agents.message(ChildAgents{0}, kStart + 4);
    CHECK(!agents.state().working);
    // So is the harness's own work with no turn open (busy): the mark follows it.
    Supervisor busy = working("work on");
    busy.message(Done{1, Outcome::Ok, std::nullopt, std::nullopt}, kStart + 2);
    CHECK(!busy.state().working);
    busy.message(Busy{true}, kStart + 3);
    CHECK(busy.state().working);
    Supervisor fromBusy = make(committed(busy), &first);
    CHECK(first.effects.empty() && fromBusy.state().waiting.front() == resume);
    busy.message(Busy{false}, kStart + 4);
    CHECK(!busy.state().working);

    // An idle AI gets nothing, after a clean stop or a crash.
    Supervisor idle = working("hi");
    idle.message(Done{1, Outcome::Ok, std::nullopt, std::nullopt}, kStart + 2);
    idle.shutdown(kStart + 3);
    // (No exit was seen for its driver here, so the next server owes it an "unknown" for that driver's work, a line
    // of its next send: no prompt, no effect, nothing started. Supervisor::noteEndedWork.)
    Supervisor fromIdle = make(committed(idle), &first);
    CHECK(first.effects.empty() && first.commands.empty() && fromIdle.state().waiting.empty());
    CHECK(fromIdle.state().endedWork.size() == 1 && !fromIdle.state().driverLive);

    // A driver that exits while the server runs (its own restart) cuts the turn and clears the mark: nothing is
    // written in, then or at the next server's start.
    Supervisor lone = working("hi");
    o = lone.exited("exited with status 1", kStart + 2);
    CHECK(!lone.state().working && lone.state().waiting.empty());
    make(committed(lone), &first);
    CHECK(std::none_of(first.effects.begin(), first.effects.end(),
        [&](const Effect& e) { return e.text == resume; }));

    // Prompts that waited behind the interrupted turn go after the prompt that tells the AI to go on.
    Supervisor behind = working("first");
    behind.prompt("second", kStart + 2);
    behind.shutdown(kStart + 3);
    Supervisor resumed = make(committed(behind), &first);
    CHECK((resumed.state().waiting == std::vector<std::string>{resume, "second"}));
}

// ---- system prompts: the server's "please continue" and a driver's wake are one mechanism ----

// Nothing a system prompt does shows in the transcript as the person's entry or as a notice: no effect it makes is
// shown (Glenn, 2026-11-30: "standardize this so it follows the other pass \"Please continue\""). The AI is sent the
// prompt as its next turn, so the AI's turn is what shows. Supervisor.tla NoSystemPromptAsPerson.
bool nothingShown(const Output& o) {
    return std::none_of(o.effects.begin(), o.effects.end(), [](const Effect& e) { return shownInTranscript(e); });
}

void testSystemPrompts() {
    // After a restart that cut a turn: the resume reaches the driver, and nothing is shown. The server's prompt is
    // never marked wake (sends: a plain send), since no harness of the driver's woke.
    sync::DriverState open;
    open.nextTurn = 4;
    open.openTurn = 3;
    open.working = true;
    Output first;
    Supervisor restarted(config(), open, kStart, &first);
    CHECK(nothingShown(first) && first.durable);
    Output o = restarted.message(Hello{1, "h"}, kStart + 1);
    CHECK(sends(o, 4, kInterruptedPrompt) && nothingShown(o));

    // After a stop that found the AI working with no turn open (its agents ran): the same.
    sync::DriverState marked;
    marked.nextTurn = 2;
    marked.working = true;
    Supervisor resumed(config(), marked, kStart, &first);
    CHECK(nothingShown(first) && first.effects.empty());
    o = resumed.message(Hello{1, "h"}, kStart + 1);
    CHECK(sends(o, 2, kInterruptedPrompt) && nothingShown(o));

    // A recovery of a broken session that was working: the same prompt, reaching the fresh driver, nothing shown.
    Config c = config();
    c.maxRecoveries = 2;
    Output made;
    Supervisor r(c, {}, kStart, &made);
    r.prompt("build it", kStart);
    r.message(Hello{1, "h"}, kStart + 1);
    r.message(Session{"h-1"}, kStart + 1);
    o = r.exited("was killed by signal 9", kStart + 2);
    CHECK(r.owed() && r.owedWork());
    const Millis due = *r.recoveryDue();
    o = r.tick(due);
    CHECK(nothingShown(o) && o.effects.empty() && r.state().waiting == std::vector<std::string>{kInterruptedPrompt});
    o = r.message(Hello{1, "h"}, due + 1);
    CHECK(sends(o, 2, kInterruptedPrompt) && nothingShown(o));

    // A driver's wake: its prompt reaches the driver as the next turn, marked wake, and nothing is shown.
    Supervisor w = working();
    w.message(Done{1, Outcome::Ok, std::nullopt, std::nullopt}, kStart + 2);
    o = w.message(Wake{"Sub-agents finished."}, kStart + 3);
    CHECK(o.effects.empty() && written(o).size() == 1 &&
          written(o)[0] == ServerMessage(Send{2, "Sub-agents finished.", true}));
}

// ---- recover: a session that breaks while the server runs recovers by itself, and shows red only after repeats ----

// A supervisor with recovery on, whose driver said hello, reported harness session "h-1", and holds turn 1 open.
Supervisor recovering(const std::string& prompt = "build it") {
    Config c = config();
    c.maxRecoveries = 2;
    Output o;
    Supervisor s(c, {}, kStart, &o);
    s.prompt(prompt, kStart);
    s.message(Hello{1, "h"}, kStart + 1);
    s.message(Session{"h-1"}, kStart + 1);
    CHECK(s.phase() == Phase::Working && s.state().session == "h-1");
    return s;
}

// The turn open ends in an error of its harness's, as Stella's did (2026-11-30): the error, then the done.
Output harnessFails(Supervisor& s, Millis now) {
    const std::uint64_t open = s.state().openTurn;
    s.message(Error{"The harness failed to start or returned an invalid or late RPC response.", "", open,
        ErrorCode::Harness}, now);
    return s.message(Done{open, Outcome::Error, std::nullopt, std::nullopt}, now);
}

bool argvHas(const Command& c, const std::string& a, const std::string& b) {
    for (std::size_t i = 0; i + 1 < c.argv.size(); ++i) {
        if (c.argv[i] == a && c.argv[i + 1] == b) {
            return true;
        }
    }
    return false;
}

// The server's own stops (Glenn, 2026-11-30: "We aim not to interrupt AIs, and when we do, ask them to please
// continue. It's not hard!"). A reload that does not weaken what a running turn may do never stops it: the change
// applies at the turn's end. A stop the server makes for its own reasons (a limit tightened under the turn, admin
// taken away) is followed by kInterruptedPrompt, the same system prompt a restart and a recovery send, with nobody's
// nudge. A turn the person stopped is never told to go on. models/ResumeInterrupted.tla ServerStopResumed,
// PersonStopNotResumed, ReloadStopsOnlyWeaker; Supervisor.tla LimitSet.
void testServerStops() {
    // Stella's limit, 2026-11-30: tightened by a reload while her turn ran unlimited. The turn is stopped, and once it
    // is done the next driver starts limited and is told to go on, as the next turn, with nothing from anyone.
    {
        Supervisor s = working("build it");
        CHECK(!s.driverLimited());
        Output o = s.setLimited(true, kStart + 2);
        CHECK(s.phase() == Phase::Stopping && written(o) == std::vector<ServerMessage>{Stop{1}});
        CHECK(s.state().waiting == std::vector<std::string>{kInterruptedPrompt} && o.durable);
        o = s.message(Done{1, Outcome::Stopped, std::nullopt, std::nullopt}, kStart + 3);
        CHECK(ended(s, o));
        o = s.exited("exited with status 0", kStart + 4);
        CHECK(kinds(o) == std::vector<Kind>{Kind::Start} && hasArgs(o, {"--limit", "cwd"}) && s.failedStarts() == 0);
        o = s.message(Hello{1, "h", {"limit"}}, kStart + 5);
        CHECK(sends(o, 2, kInterruptedPrompt) && nothingShown(o));
        CHECK(s.state().waiting.empty() && s.state().openTurn == 2);
    }
    // A driver that ignores the server's stop is ended at the stop's deadline, the turn cut: still told to go on.
    {
        Supervisor s = working("build it");
        s.setLimited(true, kStart + 2);
        Output o = s.tick(kStart + 2 + config().timing.stop);
        CHECK(s.phase() == Phase::Ending);
        CHECK(s.state().waiting == std::vector<std::string>{kInterruptedPrompt});
        o = s.exited("was killed by signal 9", kStart + 400);
        CHECK(kinds(o) == std::vector<Kind>{Kind::Start});
        o = s.message(Hello{1, "h", {"limit"}}, kStart + 401);
        CHECK(sends(o, 2, kInterruptedPrompt));
    }
    // Admin taken away under a turn with no sandbox: the same.
    {
        Config ac = config();
        ac.admin = true;
        Output ao;
        Supervisor s(ac, {}, kStart, &ao);
        s.prompt("one", kStart);
        s.message(Hello{1, "h"}, kStart + 1);
        ao = s.setAdmin(false, kStart + 2);
        CHECK(s.phase() == Phase::Stopping && s.state().waiting == std::vector<std::string>{kInterruptedPrompt});
        s.message(Done{1, Outcome::Stopped, std::nullopt, std::nullopt}, kStart + 3);
        ao = s.exited("exited with status 0", kStart + 4);
        CHECK(kinds(ao) == std::vector<Kind>{Kind::Start});
        ao = s.message(Hello{1, "h"}, kStart + 5);
        CHECK(sends(ao, 2, kInterruptedPrompt));
    }
    // The person's stop while the server's is out: the person's word wins, and nothing is told to go on.
    {
        Supervisor s = working("build it");
        s.setLimited(true, kStart + 2);
        Output o = s.stop(kStart + 3);
        CHECK(o.commands.empty() && s.state().waiting.empty() && o.durable);
        s.message(Done{1, Outcome::Stopped, std::nullopt, std::nullopt}, kStart + 4);
        o = s.exited("exited with status 0", kStart + 5);
        CHECK(o.commands.empty() && s.phase() == Phase::None);
    }
    // The person's own stop is never followed by the prompt.
    {
        Supervisor s = working("build it");
        s.stop(kStart + 2);
        Output o = s.message(Done{1, Outcome::Stopped, std::nullopt, std::nullopt}, kStart + 3);
        CHECK(s.phase() == Phase::Idle && s.state().waiting.empty() && written(o).empty());
    }
    // A server stop that a restart overtakes is told to go on once, not twice.
    {
        Supervisor s = working("build it");
        s.setLimited(true, kStart + 2);
        Output first;
        Supervisor r(config(), s.state(), kStart + 3, &first);
        CHECK(r.state().waiting == std::vector<std::string>{kInterruptedPrompt});
    }
    // A reload that changes the account's login (its email) while a turn runs: the turn is not stopped; it finishes on
    // the driver it started on, and the next driver starts with the new login.
    {
        Config c = config();
        c.command = {"driver", "--account", "work"};
        c.account = "work";
        Output o;
        Supervisor s(c, {}, kStart, &o);
        s.prompt("build it", kStart);
        s.message(Hello{1, "h"}, kStart + 1);
        CHECK(s.phase() == Phase::Working);
        auto changed = c.command;
        changed.insert(changed.end(), {"--account-email", "new@example.test"});
        o = s.setAccount("work", kStart + 2, false, &changed);
        CHECK(o.commands.empty() && s.phase() == Phase::Working);
        s.queued("next", kStart + 3);
        o = s.message(Done{1, Outcome::Ok, std::nullopt, std::nullopt}, kStart + 4);
        CHECK(ended(s, o) && written(o).empty());
        o = s.exited("exited with status 0", kStart + 5);
        CHECK(hasArgs(o, {"--account-email", "new@example.test"}));
        o = s.message(Hello{1, "h"}, kStart + 6);
        CHECK(sends(o, 2, "next"));
    }
    // A loosened limit, a model, an account and a place changed while a turn runs: none stops it.
    {
        Config c = config();
        c.limited = true;
        Output o;
        Supervisor s(c, {}, kStart, &o);
        s.prompt("build it", kStart);
        s.message(Hello{1, "h", {"limit"}}, kStart + 1);
        CHECK(s.setLimited(false, kStart + 2).commands.empty());
        CHECK(s.setOptions("opus", "high", kStart + 3).commands.empty());
        CHECK(s.setAccount("home", kStart + 4).commands.empty());
        CHECK(s.setPlace("/elsewhere", true, kStart + 5).commands.empty());
        CHECK(s.phase() == Phase::Working && s.state().waiting.empty());
    }
}

// A recovery wrote the prompt to go on and ended the idle driver, and the server stopped before the driver exited,
// with child agents still running, so the working mark was kept: the next server tells the AI to go on once, not twice
// (Supervisor.tla OneResumeAtATime).
void testRecoverThenRestart() {
    Supervisor s = recovering();
    s.message(ChildAgents{1}, kStart + 2);
    harnessFails(s, kStart + 3);
    s.tick(kStart + 13);
    CHECK(s.phase() == Phase::Ending && s.state().working);
    CHECK(s.state().waiting == std::vector<std::string>{kInterruptedPrompt});
    Supervisor r = make(committed(s));
    CHECK(r.state().waiting == std::vector<std::string>{kInterruptedPrompt} && !r.state().working);
}

// The policy's limits (policy/limits.h server_limits) adopted by a running supervisor: the next failure's recovery is at
// the new backoff, and 0 recoveries turns it off, with no restart. The clock is an argument; nothing runs.
void testRecoverLimitsAdopted() {
    Supervisor s = recovering();
    s.adopt(Timing{}, kMaxFailedStarts, 2, 1000, {50, 60});
    harnessFails(s, kStart + 2);
    CHECK(s.owed() && s.recoveryDue() == kStart + 2 + 50);
    Supervisor off = recovering();
    off.adopt(Timing{}, kMaxFailedStarts, 0, 1000, {50});
    harnessFails(off, kStart + 2);
    CHECK(!off.owed() && !off.recoveryDue());
}

// Why the AI is told to go on (rough edge 9, 2026-12-08: after a 401 auth expiry and after a driver's failure the next
// turn said only "The session was interrupted", with no cause): a recovery for work, and the end of a usage limit's
// wait, each say once what ended the turn, as nexus recorded it, for the hub's return summary (Config::interrupted,
// Hub::interrupted). A recovery for no work, and a turn the person stopped, say nothing.
void testRecoverSaysWhy() {
    std::vector<std::string> told;
    // As recovering(), with what the supervisor says kept in `told`.
    const auto telling = [&told] {
        Config c = config();
        c.maxRecoveries = 2;
        c.interrupted = [&told](const std::string& why) { told.push_back(why); };
        Output o;
        Supervisor s(c, {}, kStart, &o);
        s.prompt("build it", kStart);
        s.message(Hello{1, "h"}, kStart + 1);
        s.message(Session{"h-1"}, kStart + 1);
        CHECK(s.phase() == Phase::Working);
        return s;
    };
    const auto has = [](const std::string& text, const std::string& part) {
        return text.find(part) != std::string::npos;
    };
    {
        // The turn's error: its cause, said once, when the recovery tells the AI to go on.
        Supervisor s = telling();
        s.message(Error{"API Error: 401 {\"type\":\"authentication_error\",\"message\":\"OAuth token has expired\"}",
                        "sign in again", 1, ErrorCode::Harness}, kStart + 2);
        s.message(Done{1, Outcome::Error, std::nullopt, std::nullopt}, kStart + 2);
        CHECK(told.empty());
        s.tick(kStart + 12);
        CHECK(told.size() == 1 && s.state().waiting == std::vector<std::string>{kInterruptedPrompt});
        CHECK(told.size() == 1 &&
              has(told[0], "Your last turn ended in an error its driver reported: API Error: 401") &&
              has(told[0], "OAuth token has expired") && has(told[0], "restarted none of your background work"));
        s.exited("exited with status 0", kStart + 13);
        s.message(Hello{1, "h"}, kStart + 14);
        CHECK(told.size() == 1);
    }
    told.clear();
    {
        // The driver's failure with a turn open: why it ended.
        Supervisor s = telling();
        s.exited("was killed by signal 9", kStart + 2);
        s.tick(kStart + 12);
        CHECK(told.size() == 1 && has(told[0], "Your driver failed while you were working: ") &&
              has(told[0], "signal 9"));
    }
    told.clear();
    {
        // A driver that failed while idle, and a turn the person stopped: nobody is told to go on, nothing is said.
        Supervisor i = telling();
        i.message(Done{1, Outcome::Ok, std::nullopt, std::nullopt}, kStart + 2);
        i.exited("exited with status 1", kStart + 3);
        i.tick(kStart + 13);
        Supervisor st = telling();
        st.stop(kStart + 2);
        st.message(Error{"it failed", "", 1, ErrorCode::Harness}, kStart + 3);
        st.message(Done{1, Outcome::Error, std::nullopt, std::nullopt}, kStart + 3);
        st.tick(kStart + 13);
        CHECK(told.empty());
    }
    {
        // A recovery whose prompt is there already (the server's own, put first by its start before an adopted
        // recovery ran): no second prompt, and nothing said over the words that prompt came with.
        Supervisor s = telling();
        harnessFails(s, kStart + 2);
        CHECK(s.owed() && s.owedWork());
        Supervisor::Snapshot snap = s.snapshot();
        snap.state.waiting.insert(snap.state.waiting.begin(), kInterruptedPrompt);
        Config c = config();
        c.maxRecoveries = 2;
        c.interrupted = [&told](const std::string& why) { told.push_back(why); };
        Supervisor a = Supervisor::adopt(c, std::move(snap));
        a.tick(kStart + 12);
        CHECK(told.empty() && a.state().waiting == std::vector<std::string>{kInterruptedPrompt});
    }
    {
        // The end of a usage limit's wait: the limit, and when it reset.
        Config c = config();
        c.account = "first";
        c.maxRecoveries = 3;
        std::uint64_t wall = 1796090000ull * 1000;
        c.wallMs = [&wall] { return wall; };
        c.interrupted = [&told](const std::string& why) { told.push_back(why); };
        Output o;
        Supervisor s(c, {}, kStart, &o);
        s.prompt("ship it", kStart);
        s.message(Hello{1, "h"}, kStart);
        s.message(Error{"usage limit reached", "wait", 1, ErrorCode::UsageLimit, 1796090400}, kStart + 10);
        s.message(Done{1, Outcome::Error, std::nullopt, std::nullopt}, kStart + 11);
        s.rotationExhausted();
        CHECK(told.empty());
        wall = 1796090400ull * 1000;
        o = s.tick(kStart + 400'000);
        CHECK(sends(o, 2, kInterruptedPrompt));
        CHECK(told.size() == 1 && has(told[0], "Your last turn stopped at its account's usage limit, which reset at "
                                               "2026-12-01T02:00:00Z"));
    }
}

void testRecover() {
    const std::string resume = kInterruptedPrompt;

    // Stella's case: the turn's harness fails. Red in the same step (Glenn, 2026-11-29: "if the session is broken, just
    // make the cursor red. the end."), never busy, while a recovery is owed underneath, at the first backoff
    // (Supervisor.tla BrokenNeverBusy).
    Supervisor s = recovering();
    Output o = harnessFails(s, kStart + 2);
    CHECK(s.phase() == Phase::Idle && s.turnErrored() && s.owed() && s.owedWork());
    CHECK(s.activity() == sync::Activity::Down && s.shownActivity() == sync::Activity::Down);
    CHECK(s.recoveryDue() == kStart + 12 && s.deadline() == kStart + 12 && !s.phaseDeadline());
    // A millisecond before: nothing, and still red.
    o = s.tick(kStart + 11);
    CHECK(o.effects.empty() && o.commands.empty() && !o.durable && s.owed());
    CHECK(s.activity() == sync::Activity::Down);
    // At it: the AI is told to go on, by a system prompt that shows nothing, and the idle driver is ended (quietly,
    // never a failed start) so a fresh one resumes the harness session.
    o = s.tick(kStart + 12);
    CHECK(o.effects.empty() && o.durable);
    CHECK(kinds(o) == std::vector<Kind>{Kind::CloseInput} && s.phase() == Phase::Ending && s.retiring());
    CHECK(!s.owed() && s.recoveries() == 1 && s.state().waiting == std::vector<std::string>{resume});
    CHECK(s.activity() == sync::Activity::Busy);
    o = s.exited("exited with status 0", kStart + 13);
    CHECK(kinds(o) == std::vector<Kind>{Kind::Start} && argvHas(o.commands[0], "--resume", "h-1"));
    CHECK(s.failedStarts() == 0);
    o = s.message(Hello{1, "h"}, kStart + 14);
    CHECK(sends(o, 2, resume) && s.phase() == Phase::Working && !s.turnErrored());
    CHECK(s.activity() == sync::Activity::Busy);
    // It answers: the AI is idle, and once the window passes with the AI well, the count is forgotten.
    o = s.message(Done{2, Outcome::Ok, std::nullopt, std::nullopt}, kStart + 15);
    CHECK(s.activity() == sync::Activity::Idle && s.recoveries() == 1);
    CHECK(s.forgetDue() == kStart + 12 + 1000 && s.deadline() == kStart + 1012);
    o = s.tick(kStart + 1011);
    CHECK(s.recoveries() == 1);
    o = s.tick(kStart + 1012);
    CHECK(s.recoveries() == 0 && !s.deadline() && o.effects.empty() && o.commands.empty());

    // A harness that keeps failing: each failure is owed a recovery, at a longer backoff, until the window's
    // recoveries are spent; the next failure shows red, and stays red until the person's next prompt.
    Supervisor r = recovering();
    harnessFails(r, kStart + 2);
    CHECK(r.recoveryDue() == kStart + 12);
    r.tick(kStart + 12);
    r.exited("exited with status 0", kStart + 13);
    r.message(Hello{1, "h"}, kStart + 14);
    harnessFails(r, kStart + 15);
    CHECK(r.owed() && r.recoveryDue() == kStart + 45 && r.activity() == sync::Activity::Down);
    r.tick(kStart + 45);
    r.exited("exited with status 0", kStart + 46);
    r.message(Hello{1, "h"}, kStart + 47);
    CHECK(r.state().openTurn == 3 && r.recoveries() == 2);
    harnessFails(r, kStart + 48);
    CHECK(!r.owed() && r.turnErrored() && r.activity() == sync::Activity::Down);
    CHECK(!r.recoveryDue() && !r.forgetDue() && !r.deadline());
    o = r.tick(kStart + 5000);
    CHECK(o.effects.empty() && o.commands.empty() && r.activity() == sync::Activity::Down);
    o = r.prompt("try again", kStart + 5001);
    CHECK(sends(o, 4, "try again") && r.activity() == sync::Activity::Busy);

    // A driver that crashes with a turn open: the turn is cut, and the recovery starts a driver for the prompt.
    Supervisor c = recovering();
    o = c.exited("was killed by signal 9", kStart + 2);
    CHECK(c.phase() == Phase::None && c.owed() && c.owedWork() && c.activity() == sync::Activity::Down);
    CHECK(o.commands.empty());
    o = c.tick(kStart + 12);
    CHECK(o.effects.empty() && kinds(o) == std::vector<Kind>{Kind::Start});
    CHECK(argvHas(o.commands[0], "--resume", "h-1"));
    o = c.message(Hello{1, "h"}, kStart + 13);
    CHECK(sends(o, 2, resume));

    // A driver that crashes while idle: nothing to go on with; the red is cleared, and nothing starts until a prompt.
    Supervisor i = recovering();
    i.message(Done{1, Outcome::Ok, std::nullopt, std::nullopt}, kStart + 2);
    i.exited("exited with status 1", kStart + 3);
    CHECK(i.crashed() && i.owed() && !i.owedWork() && i.activity() == sync::Activity::Down);
    o = i.tick(kStart + 13);
    CHECK(o.effects.empty() && o.commands.empty() && !i.crashed() && i.activity() == sync::Activity::Idle);
    CHECK(i.recoveries() == 1);

    // A turn the person stopped that ends in an error: the red is cleared; the AI is not told to go on.
    Supervisor st = recovering();
    st.stop(kStart + 2);
    st.message(Error{"it failed", "", 1, ErrorCode::Harness}, kStart + 3);
    st.message(Done{1, Outcome::Error, std::nullopt, std::nullopt}, kStart + 3);
    CHECK(st.owed() && !st.owedWork());
    o = st.tick(kStart + 13);
    CHECK(o.effects.empty() && o.commands.empty() && !st.turnErrored() && st.activity() == sync::Activity::Idle);

    // The person's prompt while a recovery is owed is the turn that settles it: no prompt of the server's after it.
    Supervisor p = recovering();
    harnessFails(p, kStart + 2);
    o = p.prompt("next", kStart + 3);
    CHECK(sends(o, 2, "next") && !p.owed() && !p.recoveryDue());

    // A missing login: red while starting is held back, the recovery waiting for the sign-in, which recovers the
    // session by itself: its driver gone, the session stays red through the backoff, and is busy once the recovery
    // starts a driver. A usage limit has its own path: no recovery. Nor any once the server stops.
    Supervisor n = recovering();
    n.message(Error{"not signed in", "sign in", 1, ErrorCode::NoCredential}, kStart + 2);
    n.message(Done{1, Outcome::Error, std::nullopt, std::nullopt}, kStart + 2);
    CHECK(n.held() && n.owed() && n.activity() == sync::Activity::Down && !n.recoveryDue());
    n.exited("exited with status 0", kStart + 3);
    o = n.signedIn(kStart + 4);
    CHECK(n.activity() == sync::Activity::Down && n.recoveryDue() == kStart + 12);
    o = n.tick(kStart + 12);
    CHECK(o.effects.empty() && kinds(o) == std::vector<Kind>{Kind::Start} &&
          n.state().waiting == std::vector<std::string>{kInterruptedPrompt});
    CHECK(n.activity() == sync::Activity::Busy);
    Supervisor u = recovering();
    u.message(Error{"limit reached", "", 1, ErrorCode::UsageLimit}, kStart + 2);
    u.message(Done{1, Outcome::Error, std::nullopt, std::nullopt}, kStart + 2);
    CHECK(!u.owed() && u.activity() == sync::Activity::Down);
    Supervisor d = recovering();
    harnessFails(d, kStart + 2);
    d.shutdown(kStart + 3);
    CHECK(!d.owed() && !d.recoveryDue());

    // Failed starts held back: red, as the hold says, until the person's next prompt, which goes on as a turn.
    Supervisor h = recovering();
    harnessFails(h, kStart + 2);
    h.tick(kStart + 12);
    h.exited("exited with status 0", kStart + 13);     // retired: not a failed start
    for (int k = 0; k < 3; ++k) {
        h.exited("exited with status 1", kStart + 14 + k);  // each start fails before its hello
    }
    CHECK(h.held() && h.activity() == sync::Activity::Down && !h.recoveryDue());
    o = h.prompt("again", kStart + 20);
    CHECK(kinds(o) == std::vector<Kind>{Kind::Start} && h.activity() == sync::Activity::Busy);
    o = h.message(Hello{1, "h"}, kStart + 21);
    CHECK(sends(o, 2, resume) && !h.owed());

    // Turned off (no recoveries allowed), a failure shows red at once, as before.
    Supervisor off = working("build it");
    harnessFails(off, kStart + 2);
    CHECK(!off.owed() && off.activity() == sync::Activity::Down);
}


// A recovery owed when the server stops (found by the agents soak, tests/link/agents_soak.cpp): the AI was working,
// its driver failed, and the server stopped before the backoff ran the recovery. The recovery is in memory only, so
// the next server must know from the durable state that the AI was working and tell it to go on, once; an AI that
// failed while idle is told nothing. Before the fix the failure cleared the working mark, the owed recovery went with
// the server, and the AI sat grey with its work dropped (Glenn, 2026-11-30: "AIs should not go red cursor overnight").
// A rate limit or an overload is retried by the harness itself, as its provider asks: nexus owes it no recovery and
// sends nothing on top. The AI shows down until the person's next prompt (the owner, 2026-11-30: "without attempting
// to circumvent any limits or try to put any additional load onto anthropic's services"; Supervisor.tla
// NoRecoveryForThrottle).
// The Studio, 2026-12-03, at boot: no DNS yet, and agy answered "Authentication required" (the drivers' reach.py and
// reach.ts). A provider not reached is no lost login: never noCredential_, never signed out, never held; the turn is
// one more harness failure, owed its recovery at the backoff, and the account is unreachable() until a turn goes well.
void testUnreachable() {
    const std::string cause = "Can't reach Google (oauth2.googleapis.com: no DNS answer), so the login could not be "
        "checked. It is kept, and nexus tries again once Google answers.";
    Config c = config();
    c.maxRecoveries = 2;
    c.account = "antigravity-main";
    Output first;
    Supervisor s(c, {}, kStart, &first);
    s.prompt("build it", kStart);
    s.message(Hello{1, "h"}, kStart + 1);
    s.message(Session{"h-1"}, kStart + 1);
    Output e = s.message(Error{cause, "nothing to do", 1, ErrorCode::Unreachable}, kStart + 2);
    CHECK(!e.signedIn.has_value() && s.unreachable() == cause);
    Output o = s.message(Done{1, Outcome::Error, std::nullopt, std::nullopt}, kStart + 2);
    CHECK(!o.signedIn.has_value());
    CHECK(s.phase() == Phase::Idle && !s.held() && s.owed() && s.recoveryDue() == kStart + 12);
    // The driver goes on (not fatal): no exit, nothing held; at the backoff the recovery runs, and the prompt goes again.
    CHECK(s.failedStarts() == 0);
    o = s.tick(kStart + 12);
    CHECK(kinds(o) == std::vector<Kind>{Kind::CloseInput} && s.retiring());
    o = s.exited("exited with status 0", kStart + 13);
    CHECK(kinds(o) == std::vector<Kind>{Kind::Start} && s.failedStarts() == 0 && !s.held());
    CHECK(s.unreachable() == cause);    // still, until a turn reaches the provider
    s.message(Hello{1, "h"}, kStart + 14);
    const std::uint64_t open = s.state().openTurn;
    CHECK(open != 0);
    s.message(Done{open, Outcome::Ok, std::nullopt, std::nullopt}, kStart + 15);
    CHECK(s.unreachable().empty() && !s.turnErrored());
    // A lost login, for contrast: signed out and held.
    Supervisor n(c, {}, kStart, &first);
    n.prompt("build it", kStart);
    n.message(Hello{1, "h"}, kStart + 1);
    o = n.message(Error{"The harness refused session/new: Authentication required", "sign in", 1,
        ErrorCode::NoCredential}, kStart + 2);
    CHECK(o.signedIn == std::optional<bool>(false) && n.held() && n.unreachable().empty());
}

void testThrottleNotRecovered() {
    Supervisor s = recovering();
    const std::uint64_t open = s.state().openTurn;
    s.message(Error{"Claude reported a rate limit (rate_limit: Too many requests)", "wait", open, ErrorCode::RateLimit},
        kStart + 2);
    Output o = s.message(Done{open, Outcome::Error, std::nullopt, std::nullopt}, kStart + 2);
    CHECK(s.phase() == Phase::Idle && s.turnErrored() && !s.owed() && !s.recoveryDue());
    CHECK(s.activity() == sync::Activity::Down);
    o = s.tick(kStart + 100'000);
    CHECK(o.effects.empty() && o.commands.empty() && !s.owed() && s.state().openTurn == 0);
    o = s.prompt("try again", kStart + 100'001);
    CHECK(sends(o, open + 1, "try again") && s.activity() == sync::Activity::Busy);
    // The last error of the turn decides: a harness failure after the rate limit is owed its recovery.
    Supervisor h = recovering();
    const std::uint64_t t = h.state().openTurn;
    h.message(Error{"too many requests", "wait", t, ErrorCode::RateLimit}, kStart + 2);
    harnessFails(h, kStart + 3);
    CHECK(h.owed());
}

// An account its provider wants verified (Antigravity's VALIDATION_REQUIRED, 2026-12-09): every turn fails the same way
// until the person verifies it, so nothing is retried; the cursor is red and the person's next prompt goes as ever.
void testAccountVerificationNotRecovered() {
    Supervisor s = recovering();
    const std::uint64_t open = s.state().openTurn;
    Output o = s.message(Error{"Google requires this Antigravity account to be verified before it answers.",
        "Open the Verify your account link shown in this tab.", open, ErrorCode::AccountVerification}, kStart + 2);
    CHECK(o.signedIn == std::nullopt && !o.usageLimit && !s.held());
    s.message(Done{open, Outcome::Error, std::nullopt, std::nullopt}, kStart + 2);
    CHECK(s.phase() == Phase::Idle && s.turnErrored() && !s.owed() && !s.recoveryDue());
    o = s.tick(kStart + 100'000);
    CHECK(o.effects.empty() && o.commands.empty() && !s.owed());
    o = s.prompt("verified, go on", kStart + 100'001);
    CHECK(sends(o, open + 1, "verified, go on"));
}

void testRecoverAcrossRestart() {
    const std::string resume = kInterruptedPrompt;

    // The driver crashes with a turn open; the server stops before the recovery's backoff.
    Supervisor c = recovering();
    c.exited("was killed by signal 9", kStart + 2);
    CHECK(c.owed() && c.owedWork());
    CHECK(c.state().working);
    Output first;
    Supervisor next = make(committed(c), &first);
    CHECK(first.effects.empty() && first.durable);
    CHECK(next.state().waiting == std::vector<std::string>{resume} && !next.state().working);

    // The turn's harness fails (an error, then the done): the same.
    Supervisor h = recovering();
    harnessFails(h, kStart + 2);
    CHECK(h.owed() && h.owedWork() && h.state().working);
    Supervisor nextH = make(committed(h), &first);
    CHECK(nextH.state().waiting == std::vector<std::string>{resume});

    // The recovery ran before the stop: its prompt waits, durable, and the next server sends it once, adding none.
    Supervisor r = recovering();
    harnessFails(r, kStart + 2);
    r.tick(kStart + 12);
    CHECK(!r.owed() && r.state().waiting == std::vector<std::string>{resume} && !r.state().working);
    Supervisor nextR = make(committed(r), &first);
    CHECK(nextR.state().waiting == std::vector<std::string>{resume});

    // A driver that crashes idle: nothing was working, so the next server says nothing.
    Supervisor i = recovering();
    i.message(Done{1, Outcome::Ok, std::nullopt, std::nullopt}, kStart + 2);
    i.exited("exited with status 1", kStart + 3);
    CHECK(i.owed() && !i.owedWork() && !i.state().working);
    Supervisor nextI = make(committed(i), &first);
    CHECK(first.effects.empty() && nextI.state().waiting.empty());

    // The person's prompt settles the owed recovery: the mark follows that turn, and goes when it is answered.
    Supervisor p = recovering();
    harnessFails(p, kStart + 2);
    p.prompt("something else", kStart + 3);
    CHECK(!p.owed() && p.state().working);
    p.message(Done{2, Outcome::Ok, std::nullopt, std::nullopt}, kStart + 4);
    CHECK(!p.state().working);
}
// Out of credits (Glenn, 2026-11-30; server/credits.h, models/OutOfCredits.tla): a usage limit with no account to take
// the work puts the AI out of credits, once, with when they reset as the harness said it; nothing of it reaches the
// transcript; the cursor is red at rest and the next turn is the check; a turn answered brings the credits back. A
// restart forgets it, as it forgets the error.
void testOutOfCredits() {
    Config c = config();
    c.account = "first";
    c.autoAccount = false;
    Output o;
    Supervisor s(c, {}, kStart, &o);
    const auto told = [](const Output& out) {
        for (const Effect& e : out.effects)
            if (shownInTranscript(e) && e.problemCode == "usage-limit") return true;
        return false;
    };
    CHECK(!s.credits().out);
    s.prompt("go", kStart);
    s.message(Hello{1, "h"}, kStart);
    o = s.message(Error{"usage limit reached", "wait", 1, ErrorCode::UsageLimit, 1796090400}, kStart);
    CHECK(o.usageLimit && !told(o));
    // For what the hub knows of the account (Hub::reportLimit, sync/credit_checks.h): the account and the reset time.
    CHECK(o.account == "first" && o.limitResetAt == 1796090400 && !o.answeredOn);
    CHECK(!s.credits().out);                // not yet: another account may take the work (Drivers rotates first)
    o = s.message(Done{1, Outcome::Error, std::nullopt, std::nullopt}, kStart);
    CHECK(!told(o));
    o = s.rotationExhausted();
    CHECK(!told(o));
    CHECK(s.credits() == (sync::Credits{true, 1796090400, "first"}));
    CHECK(s.shownActivity() == sync::Activity::Idle);
    // The check: a prompt opens a turn while out (the window pulses the cursor red); still out, nothing more is said
    // and there is still one state, out, its reset time kept though the harness gave none this time (ResetKept).
    s.prompt("again", kStart);
    CHECK(s.state().openTurn == 2 && s.credits().out && s.shownActivity() == sync::Activity::Busy);
    o = s.message(Error{"usage limit reached", "wait", 2, ErrorCode::UsageLimit}, kStart);
    CHECK(!told(o) && o.usageLimit && o.limitResetAt == 0);     // no time given: none passed on
    o = s.message(Done{2, Outcome::Error, std::nullopt, std::nullopt}, kStart);
    CHECK(!o.answeredOn);                                       // ended in the limit's error: not answered
    o = s.rotationExhausted();
    CHECK(!told(o) && o.effects.empty());
    CHECK(s.credits() == (sync::Credits{true, 1796090400, "first"}));
    CHECK(s.shownActivity() == sync::Activity::Idle);
    // An error that is no limit, and a stop, leave the credits out.
    s.prompt("third", kStart);
    s.message(Error{"it broke", "again", 3, ErrorCode::Harness}, kStart);
    s.message(Done{3, Outcome::Error, std::nullopt, std::nullopt}, kStart);
    CHECK(s.credits().out && s.shownActivity() == sync::Activity::Down);     // a break besides the limit: red
    s.prompt("fourth", kStart);
    s.stop(kStart);
    s.message(Done{4, Outcome::Stopped, std::nullopt, std::nullopt}, kStart);
    CHECK(s.credits().out && s.shownActivity() == sync::Activity::Idle);
    // Credits back: a turn answered with no error, and the bubble goes.
    s.prompt("fifth", kStart);
    s.message(Text{5, "Back."}, kStart);
    o = s.message(Done{5, Outcome::Ok, std::nullopt, std::nullopt}, kStart);
    CHECK(o.answeredOn && *o.answeredOn == "first");            // the account has credits (Hub::reportAnswered)
    CHECK(!s.credits().out && s.credits() == sync::Credits{});
    CHECK(s.shownActivity() == sync::Activity::Idle);
    // Another session on the same account answered (creditsAvailable): clears this session's bubble and credit hold,
    // while leaving another account's untouched.
    {
        std::uint64_t wall = 1796090000ull * 1000;
        Config sibCfg = c;
        sibCfg.wallMs = [&wall] { return wall; };
        Output so;
        Supervisor sib(sibCfg, {}, kStart, &so);
        sib.prompt("go", kStart);
        sib.message(Hello{1, "h"}, kStart);
        sib.message(Error{"usage limit reached", "wait", 1, ErrorCode::UsageLimit, 1796090400}, kStart);
        sib.message(Done{1, Outcome::Error, std::nullopt, std::nullopt}, kStart);
        sib.rotationExhausted();
        sib.message(Wake{"agents finished"}, kStart);
        CHECK(sib.credits().out && sib.creditsHeld() && sib.wakeHeld());
        sib.creditsAvailable("second", kStart + 1);
        CHECK(sib.credits().out && sib.creditsHeld() && sib.wakeHeld());
        sib.creditsAvailable("first", kStart + 2);
        CHECK(!sib.credits().out && !sib.creditsHeld() && !sib.held() && !sib.wakeHeld() && sib.state().openTurn == 2);
    }
    // Stopping a check turn before UsageLimit arrives leaves credits_.out() set with held_ cleared; a subsequent idle
    // wake kept in heldWake_ behind outHeld() must not mark shownActivity() Busy while out of credits at rest.
    {
        std::uint64_t wall = 1796090000ull * 1000;
        Config stopCfg = c;
        stopCfg.wallMs = [&wall] { return wall; };
        Output so;
        Supervisor stopped(stopCfg, {}, kStart, &so);
        stopped.prompt("go", kStart);
        stopped.message(Hello{1, "h"}, kStart);
        stopped.message(Error{"usage limit reached", "wait", 1, ErrorCode::UsageLimit, 1796090400}, kStart);
        stopped.message(Done{1, Outcome::Error, std::nullopt, std::nullopt}, kStart);
        stopped.rotationExhausted();
        CHECK(stopped.credits().out && stopped.shownActivity() == sync::Activity::Idle);
        stopped.prompt("retry then cancel", kStart + 1);
        CHECK(stopped.shownActivity() == sync::Activity::Busy);
        stopped.stop(kStart + 2);
        stopped.message(Done{2, Outcome::Stopped, std::nullopt, std::nullopt}, kStart + 3);
        CHECK(stopped.credits().out && stopped.shownActivity() == sync::Activity::Idle);
        stopped.message(Wake{"agents finished"}, kStart + 4);
        CHECK(stopped.wakeHeld() && stopped.credits().out);
        CHECK(stopped.shownActivity() == sync::Activity::Idle);
    }
    // A wake kept through the hold, then the person's stop with no turn open: the stop ends the host and the results
    // it held, so the wake goes no more (else, sent later with friend notes ready, its turn would carry the notes alone
    // and say nothing of the results it named; models/RpcWake.tla GivenOnce).
    {
        std::uint64_t wall = 1796090000ull * 1000;
        Config keptCfg = c;
        keptCfg.wallMs = [&wall] { return wall; };
        Output ko;
        Supervisor kept(keptCfg, {}, kStart, &ko);
        kept.prompt("go", kStart);
        kept.message(Hello{1, "h"}, kStart);
        kept.message(Busy{true}, kStart);
        kept.message(Error{"usage limit reached", "wait", 1, ErrorCode::UsageLimit, 1796090400}, kStart);
        kept.message(Done{1, Outcome::Error, std::nullopt, std::nullopt}, kStart);
        kept.rotationExhausted();
        kept.message(Wake{"1 sub-agent finished:\n- a: done"}, kStart + 1);
        CHECK(kept.wakeHeld() && kept.creditsHeld());
        const Output stopOut = kept.stop(kStart + 2);
        CHECK(written(stopOut) == std::vector<ServerMessage>{ServerMessage(Stop{1})});
        CHECK(!kept.wakeHeld());
    }
    // Out again, then the server restarts: in memory only, it is gone.
    s.prompt("sixth", kStart);
    s.message(Error{"usage limit reached", "wait", 6, ErrorCode::UsageLimit, 1796090400}, kStart);
    s.message(Done{6, Outcome::Error, std::nullopt, std::nullopt}, kStart);
    s.rotationExhausted();
    CHECK(s.credits().out);
    Supervisor restarted(c, s.state(), kStart, &o);
    CHECK(!restarted.credits().out);
    // A model limit puts nothing out of credits.
    Supervisor fable(c, {}, kStart, &o);
    fable.prompt("go", kStart);
    fable.message(Hello{1, "h"}, kStart);
    fable.message(Error{"Fable limit", "choose", 1, ErrorCode::ModelLimit, 1796090400}, kStart);
    CHECK(!fable.credits().out);
}

// A nexus tool called from the open turn is progress (rough edge 21, 2026-12-08: inside a live working turn of an
// Antigravity AI, whose driver writes no tool lines, `who` still said "out of credits"): the credits are back mid-turn,
// as with text, a tool line or a child agent. Not from another turn, not after the turn ended in an error, and not
// while the turn is not open.
void testCreditsProgressedByCall() {
    Config c = config();
    c.account = "first";
    c.autoAccount = false;
    Output o;
    Supervisor s(c, {}, kStart, &o);
    s.prompt("go", kStart);
    s.message(Hello{1, "h"}, kStart);
    s.message(Error{"usage limit reached", "wait", 1, ErrorCode::UsageLimit}, kStart);
    s.message(Done{1, Outcome::Error, std::nullopt, std::nullopt}, kStart);
    s.rotationExhausted();
    CHECK(s.credits().out);
    o = s.progressed(1, kStart + 1);                // the turn that ended: no progress of anything open
    CHECK(s.credits().out && !o.answeredOn);
    s.prompt("again", kStart + 2);
    CHECK(s.state().openTurn == 2 && s.credits().out);
    o = s.progressed(1, kStart + 3);                // an older turn's call: nothing
    CHECK(s.credits().out && !o.answeredOn);
    o = s.progressed(0, kStart + 3);
    CHECK(s.credits().out && !o.answeredOn);
    o = s.progressed(2, kStart + 4);                // the open turn's call: the credits are back, mid-turn
    CHECK(!s.credits().out && o.answeredOn && *o.answeredOn == "first");
    CHECK(s.state().openTurn == 2);
    o = s.message(Done{2, Outcome::Ok, std::nullopt, std::nullopt}, kStart + 5);
    CHECK(!s.credits().out);
}

// Out of credits across a restart (server/credits_book.h, Config::outAtStart; Studio, 2026-12-03): emma's account ran
// out with a reset time days ahead, the machine restarted, and the server, knowing nothing of it, started her driver at
// once for the work it owed; with no network yet, that start ended in the harness's "Authentication required", and the
// account read as signed out. Out at the start instead: the bubble with its reset time, nothing started for the owed
// work, nothing of the server's taken, no red; the person's own prompt goes. Only the session's own account's entry is
// taken, and one whose reset time has passed holds nothing.
void testCreditsAtStart() {
    Config c = config();
    c.account = "first";
    c.autoAccount = false;
    std::uint64_t wall = 1796090000ull * 1000;
    c.wallMs = [&wall] { return wall; };
    sync::DriverState was;
    was.nextTurn = 5;
    was.working = true;     // working when the server stopped: it is owed the prompt that tells it to go on
    // Nothing kept: the driver starts at once (the start that found no network).
    Output o;
    Supervisor plain(c, was, kStart, &o);
    CHECK(kinds(o) == std::vector<Kind>{Kind::Start} && !plain.credits().out);
    // Out when the server stopped, until a time still ahead: out from the start, held, nothing started.
    c.outAtStart = sync::Credits{true, 1796090400, "first"};
    Supervisor s(c, was, kStart, &o);
    CHECK(s.credits() == (sync::Credits{true, 1796090400, "first"}));
    CHECK(s.creditsHeld() && s.held() && o.commands.empty());
    CHECK(s.state().waiting == std::vector<std::string>{kInterruptedPrompt});
    CHECK(s.shownActivity() == sync::Activity::Idle);  // the bubble is the one status: no red (GreyWhileOut)
    // A prompt of the server's (a bus message): not taken.
    o = s.prompt("from the bus", kStart + 1, false);
    CHECK(o.effects.empty() && o.commands.empty());
    // The person's own prompt goes: the driver starts.
    o = s.prompt("hello", kStart + 2);
    CHECK(kinds(o) == std::vector<Kind>{Kind::Start} && !s.held());
    // Another account's entry is not this session's.
    c.outAtStart = sync::Credits{true, 1796090400, "other"};
    Supervisor other(c, was, kStart, &o);
    CHECK(!other.credits().out && kinds(o) == std::vector<Kind>{Kind::Start});
    // A reset time that has come holds nothing: the bubble shows until a turn is the check, and the owed work starts.
    c.outAtStart = sync::Credits{true, 1796090400, "first"};
    wall = 1796090400ull * 1000;
    Supervisor past(c, was, kStart, &o);
    CHECK(past.credits().out && !past.creditsHeld() && !past.held() && kinds(o) == std::vector<Kind>{Kind::Start});
    // Out at start with future resetAt wakes automatically at `resetAt` via `tick()` and `deadline()`.
    wall = 1796090000ull * 1000;
    c.outAtStart = sync::Credits{true, 1796090400, "first"};
    Supervisor autoStart(c, was, kStart, &o);
    CHECK(autoStart.creditsHeld() && autoStart.creditsHold() && autoStart.limitWake());
    CHECK(autoStart.deadline() == kStart + 400'000);
    wall = 1796090400ull * 1000;
    o = autoStart.tick(kStart + 400'000);
    CHECK(!autoStart.creditsHeld() && !autoStart.creditsHold() && !autoStart.limitWake() && !autoStart.held());
    CHECK(kinds(o) == std::vector<Kind>{Kind::Start});
}

// Automatic wakeup & continuation when a 5-hour / quota limit expires (Glenn, 2026-12-05):
// - Both `autoAccount == false` and exhausted `autoAccount == true` rotations set `creditsHold_` and `limitWake_` when
//   `resetAt` is ahead (`deadline()` includes the wait).
// - Once `wallMs >= resetAt * 1000`, `tick()` lifts `creditsHold_` and injects `kInterruptedPrompt` (or delivers a held
//   `Wake` from finished sub-agents).
// - Anti-spin: re-hitting the same `resetAt` does not immediately fire again (`lastWokeResetAt_`).
// - `stop()`, `setAccount()`, and `resetContext(false)` clear `limitWake_`.
void testCreditsResetAutoWake() {
    Config c = config();
    c.account = "first";
    c.autoAccount = false;
    c.maxRecoveries = 3;
    std::uint64_t wall = 1796090000ull * 1000;
    c.wallMs = [&wall] { return wall; };
    Output o;

    // 1. Auto-wake after usage-limit with future resetAt, plus anti-spin on identical resetAt.
    {
        Supervisor s(c, {}, kStart, &o);
        s.prompt("ship v1.0.31", kStart);
        s.message(Hello{1, "h"}, kStart);
        s.message(Error{"usage limit reached", "wait", 1, ErrorCode::UsageLimit, 1796090400}, kStart + 10);
        s.message(Done{1, Outcome::Error, std::nullopt, std::nullopt}, kStart + 11);
        s.rotationExhausted();
        CHECK(s.creditsHold() && s.limitWake() && s.held());
        CHECK(s.deadline() == kStart + 11 + 400'000);

        wall = 1796090399ull * 1000;
        o = s.tick(kStart + 399'000);
        CHECK(o.commands.empty() && s.creditsHold() && s.limitWake());

        wall = 1796090400ull * 1000;
        o = s.tick(kStart + 400'000);
        CHECK(!s.creditsHold() && !s.limitWake() && !s.held());
        CHECK(sends(o, 2, kInterruptedPrompt));
        CHECK(s.credits().out);   // bubble stays until Done(Ok)

        // Same resetAt returned again while wall == 1796090400: anti-spin refuses to arm limitWake_ for <= lastWokeResetAt_.
        s.message(Error{"usage limit reached", "wait", 2, ErrorCode::UsageLimit, 1796090400}, kStart + 400'001);
        s.message(Done{2, Outcome::Error, std::nullopt, std::nullopt}, kStart + 400'002);
        s.rotationExhausted();
        CHECK(!s.limitWake());

        // Later future resetAt arms again, and Done(Ok) clears everything.
        s.prompt("retry", kStart + 400'010);
        s.message(Error{"usage limit reached", "wait", 3, ErrorCode::UsageLimit, 1796091000}, kStart + 400'011);
        s.message(Done{3, Outcome::Error, std::nullopt, std::nullopt}, kStart + 400'012);
        s.rotationExhausted();
        CHECK(s.creditsHold() && s.limitWake());
        wall = 1796091000ull * 1000;
        o = s.tick(kStart + 1'000'000);
        CHECK(sends(o, 4, kInterruptedPrompt));
        s.message(Done{4, Outcome::Ok, std::nullopt, std::nullopt}, kStart + 1'000'005);
        CHECK(!s.credits().out && !s.creditsHold() && !s.limitWake());
    }

    // 2. Held Wake during `outHeld()` stays queued until `resetAt`, then fires cleanly.
    {
        wall = 1796090000ull * 1000;
        Supervisor s(c, {}, kStart, &o);
        s.prompt("subagents running", kStart);
        s.message(Hello{1, "h"}, kStart);
        s.message(Error{"usage limit reached", "wait", 1, ErrorCode::UsageLimit, 1796090400}, kStart + 10);
        s.message(Done{1, Outcome::Error, std::nullopt, std::nullopt}, kStart + 11);
        s.rotationExhausted();
        CHECK(s.creditsHold() && s.limitWake());
        o = s.message(Wake{"2 sub-agents finished."}, kStart + 20);
        CHECK(s.wakeHeld() && written(o).empty());
        wall = 1796090400ull * 1000;
        o = s.tick(kStart + 400'000);
        CHECK(!s.creditsHold() && !s.limitWake() && !s.wakeHeld());
        CHECK(written(o) == std::vector<ServerMessage>{ServerMessage(Send{2, "2 sub-agents finished.", true})});
    }

    // 3. `stop()`, `setAccount()`, and `resetContext(false)` clear `limitWake_`.
    {
        auto hitLimit = [&](Supervisor& s) {
            s.prompt("work", kStart);
            s.message(Hello{1, "h"}, kStart);
            s.message(Error{"usage limit reached", "wait", 1, ErrorCode::UsageLimit, 1796090400}, kStart + 10);
            s.message(Done{1, Outcome::Error, std::nullopt, std::nullopt}, kStart + 11);
            s.rotationExhausted();
            CHECK(s.creditsHold() && s.limitWake());
        };
        wall = 1796090000ull * 1000;
        Supervisor s1(c, {}, kStart, &o);
        hitLimit(s1);
        s1.stop(kStart + 12);
        CHECK(!s1.limitWake());

        Supervisor s2(c, {}, kStart, &o);
        hitLimit(s2);
        s2.setAccount("second", kStart + 12, true);
        CHECK(!s2.creditsHold() && !s2.limitWake());

        Supervisor s3(c, {}, kStart, &o);
        hitLimit(s3);
        s3.resetContext(false, kStart + 12);
        CHECK(!s3.limitWake());
    }

    // 4. Server prompt arriving right at resetAt before tick() does not stack ahead of or behind limitWake_.
    {
        wall = 1796090000ull * 1000;
        Supervisor s(c, {}, kStart, &o);
        s.prompt("work", kStart);
        s.message(Hello{1, "h"}, kStart);
        s.message(Error{"usage limit reached", "wait", 1, ErrorCode::UsageLimit, 1796090400}, kStart + 10);
        s.message(Done{1, Outcome::Error, std::nullopt, std::nullopt}, kStart + 11);
        s.rotationExhausted();
        wall = 1796090400ull * 1000;
        o = s.prompt("from the bus", kStart + 400'000, false);
        CHECK(o.effects.empty() && o.commands.empty() && s.state().waiting.empty() && s.limitWake());
        o = s.tick(kStart + 400'001);
        CHECK(!s.limitWake() && sends(o, 2, kInterruptedPrompt) && s.state().waiting.empty());
        s.message(Done{2, Outcome::Ok, std::nullopt, std::nullopt}, kStart + 400'002);
        o = s.prompt("from the bus", kStart + 400'003, false);
        CHECK(sends(o, 3, "from the bus"));
    }

    // 5. Mid-turn progress (Text, Tool, or ChildAgents) immediately clears `credits().out` while the turn remains open
    //    (e.g. Antigravity holding `session/prompt` open while sub-agents run), emits `answeredOn` once on first
    //    progress rather than on every streamed token delta, and cleanly re-exhausts + re-arms `limitWake_` if a
    //    subsequent model call in the same open turn hits `UsageLimit` again.
    {
        for (int variant = 0; variant < 3; ++variant) {
            wall = 1796090000ull * 1000;
            Supervisor s(c, {}, kStart, &o);
            s.prompt("work", kStart);
            s.message(Hello{1, "h"}, kStart);
            s.message(Error{"usage limit reached", "wait", 1, ErrorCode::UsageLimit, 1796090400}, kStart + 10);
            s.message(Done{1, Outcome::Error, std::nullopt, std::nullopt}, kStart + 11);
            s.rotationExhausted();
            CHECK(s.credits().out && s.creditsHold() && s.limitWake());

            wall = 1796090400ull * 1000;
            o = s.tick(kStart + 400'000);
            CHECK(sends(o, 2, kInterruptedPrompt) && s.state().openTurn == 2 && s.credits().out);

            if (variant == 0) {
                o = s.message(Text{2, "Hello! Quota just reset."}, kStart + 400'001);
            } else if (variant == 1) {
                o = s.message(Tool{2, "Bash", "echo ok"}, kStart + 400'001);
            } else {
                o = s.message(ChildAgents{2, {"Worker 1", "Worker 2"}}, kStart + 400'001);
            }
            CHECK(!s.credits().out && s.credits() == sync::Credits{});
            CHECK(s.state().openTurn == 2 &&
                  (s.shownActivity() == sync::Activity::Busy || s.shownActivity() == sync::Activity::Working));
            CHECK(o.answeredOn && *o.answeredOn == "first");

            // Subsequent streaming deltas in the same open turn do not re-emit `answeredOn`.
            o = s.message(Text{2, " Still working with sub-agents..."}, kStart + 400'002);
            CHECK(!o.answeredOn && !s.credits().out);

            // If a later step in that same open turn hits UsageLimit again (even at the same or later resetAt, since
            // real progress reset `lastWokeResetAt_`), out-of-credits and `limitWake_` re-arm cleanly without stale time.
            o = s.message(Error{"usage limit reached", "wait", 2, ErrorCode::UsageLimit, 1796090800}, kStart + 400'003);
            CHECK(o.usageLimit && o.limitResetAt == 1796090800);
            s.message(Done{2, Outcome::Error, std::nullopt, std::nullopt}, kStart + 400'004);
            s.rotationExhausted();
            CHECK(s.credits() == (sync::Credits{true, 1796090800, "first"}));
            CHECK(s.creditsHold() && s.limitWake());
        }
    }
}

// Held (the owner, 2026-11-30; Supervisor::creditsHeld, models/OutOfCredits.tla NothingSentWhileHeld): out of credits
// with a reset time the harness gave still ahead, no turn opens on the account but the person's own prompt. A wake is
// dropped, a prompt of the server's (a bus message, a goal reminder) is not taken, a queued prompt stays queued and
// lifts no hold, and a recovery owed waits; once the reset time comes they go on. With no reset time nothing is held:
// a prompt or a wake is the check, as before.
void testCreditsHeld() {
    Config c = config();
    c.account = "first";
    c.autoAccount = false;
    c.maxRecoveries = 3;
    std::uint64_t wall = 1796090000ull * 1000;
    c.wallMs = [&wall] { return wall; };
    Output o;
    Supervisor s(c, {}, kStart, &o);
    s.prompt("go", kStart);
    s.message(Hello{1, "h"}, kStart);
    s.message(Error{"usage limit reached", "wait", 1, ErrorCode::UsageLimit, 1796090400}, kStart);
    s.message(Done{1, Outcome::Error, std::nullopt, std::nullopt}, kStart);
    s.rotationExhausted();
    CHECK(s.credits().out && s.creditsHeld());
    // The person's own prompt is the check, held or not; here it ends in an error that is no limit, so the credits
    // stay out and held, starting is not held back, and a recovery is owed.
    o = s.prompt("check", kStart + 1);
    CHECK(s.phase() == Phase::Idle ? sends(o, 2, "check") : true);
    if (s.phase() == Phase::Starting) s.message(Hello{1, "h"}, kStart + 1);
    CHECK(s.state().openTurn == 2);
    s.message(Error{"it broke", "again", 2, ErrorCode::Harness}, kStart + 2);
    s.message(Done{2, Outcome::Error, std::nullopt, std::nullopt}, kStart + 2);
    CHECK(s.credits().out && s.creditsHeld() && !s.held() && s.owed());
    CHECK(s.shownActivity() == sync::Activity::Down);
    // A wake: kept during outHeld(), so finished sub-agents deliver when `resetAt` expires!
    o = s.message(Wake{"Sub-agents finished."}, kStart + 3);
    CHECK(written(o).empty() && s.state().openTurn == 0 && s.state().waiting.empty() && s.wakeHeld());
    // A prompt of the server's: not taken, nothing changes.
    o = s.prompt("from the bus", kStart + 4, false);
    CHECK(o.effects.empty() && o.commands.empty() && s.state().waiting.empty());
    // The recovery owed waits, long past its backoff.
    CHECK(!s.recoveryDue());
    o = s.tick(kStart + 100'000);
    CHECK(o.commands.empty() && s.owed() && s.state().openTurn == 0);
    // The reset time comes: the hold lifts, recovery runs, and the kept wake delivers!
    wall = 1796090400ull * 1000;
    CHECK(!s.creditsHeld() && s.credits().out);
    o = s.tick(kStart + 100'001);
    CHECK(!o.commands.empty() && !s.owed());
    // No reset time: nothing is held, and a prompt of the server's is the check.
    Supervisor none(c, {}, kStart, &o);
    none.prompt("go", kStart);
    none.message(Hello{1, "h"}, kStart);
    none.message(Error{"usage limit reached", "wait", 1, ErrorCode::UsageLimit}, kStart);
    none.message(Done{1, Outcome::Error, std::nullopt, std::nullopt}, kStart);
    none.rotationExhausted();
    CHECK(none.credits().out && !none.creditsHeld());
    o = none.prompt("from the bus", kStart + 1, false);
    CHECK(sends(o, 2, "from the bus") && none.state().openTurn == 2);
    // A reset time already passed holds nothing either.
    Supervisor passed(c, {}, kStart, &o);
    passed.prompt("go", kStart);
    passed.message(Hello{1, "h"}, kStart);
    passed.message(Error{"usage limit reached", "wait", 1, ErrorCode::UsageLimit, 1796090000}, kStart);
    passed.message(Done{1, Outcome::Error, std::nullopt, std::nullopt}, kStart);
    passed.rotationExhausted();
    CHECK(passed.credits().out && !passed.creditsHeld());
}

// The reset time kept (Glenn, 2026-11-30: the bubble "initially had the resets at, but then it went away"; models/
// OutOfCredits.tla ResetKept, witness WCreditsResetLost): once the harness gave when the credits come back, a later
// usage limit that gives no time (the person's next prompt, the check, reaching the limit again) keeps it, and so does
// the hold: before it, the report with no time wrote 0 over the known time, the bubble lost its "Resets at" line and
// wakes and bus messages went to the account again. A newer report that gives a time replaces it; credits back, it
// goes.
// Fable's own limit is the model's, never the account's (Glenn, 2026-12-02: "seeing as in this session YOU ARE THE SAME
// ACCOUNT"; OutOfCredits.tla NoAccountOutForModel): a usage-limit error while the driver's own reading shows Fable alone
// used up holds the work for a choice of model and marks nothing of the account (no usage limit to the hub, no bubble,
// no rotation). The account's own windows used up, or a driver told another model, keep the account's limit.
void testFableOnlyLimit() {
    Config c = config();
    c.account = "first";
    c.autoAccount = false;
    struct Case {
        const char* name;
        std::vector<Quota> readings;
        std::string model;
        bool modelLimit;
    };
    const std::vector<Case> cases = {
        {"fable alone", {{10080, 40, ""}, {300, 10, ""}, {10080, 100, "Fable"}}, "", true},
        {"fable alone, on fable", {{10080, 40, ""}, {10080, 100, "Fable"}}, "fable", true},
        {"the week used up", {{10080, 100, ""}, {10080, 100, "Fable"}}, "", false},
        {"the short window used up", {{10080, 40, ""}, {300, 100, ""}, {10080, 100, "Fable"}}, "", false},
        {"no reading of the week", {{10080, 100, "Fable"}}, "", false},
        {"fable not used up", {{10080, 40, ""}, {10080, 80, "Fable"}}, "", false},
        {"on opus", {{10080, 40, ""}, {10080, 100, "Fable"}}, "opus", false},
    };
    for (const Case& k : cases) {
        Output o;
        Config here = c;
        here.model = k.model;
        Supervisor s(here, {}, kStart, &o);
        s.prompt("go", kStart);
        s.message(Hello{1, "h"}, kStart);
        for (const Quota& q : k.readings) s.message(q, kStart);
        const Output limit = s.message(Error{"out of usage credits", "switch", 1, ErrorCode::UsageLimit}, kStart);
        if (k.modelLimit) {
            CHECK(!limit.usageLimit && s.state().modelLimitPending && !s.awaitingRotation());
            CHECK(!s.limitErrored() && s.state().continuationPrompt == "go");
        } else {
            CHECK(limit.usageLimit && !s.state().modelLimitPending);
        }
        if (limit.usageLimit) s.rotationExhausted();     // as Drivers does, on the account's limit alone
        if (k.modelLimit != !s.credits().out) std::fprintf(stderr, "fable_only_limit: case %s\n", k.name);
        CHECK(k.modelLimit == !s.credits().out);
    }
    // A reading from an earlier driver is not this one's: a new driver starts with none.
    Output o;
    Supervisor s(c, {}, kStart, &o);
    s.prompt("go", kStart);
    s.message(Hello{1, "h"}, kStart);
    s.message(Quota{10080, 40, ""}, kStart);
    s.message(Quota{10080, 100, "Fable"}, kStart);
    s.message(Done{1, Outcome::Ok, std::nullopt, std::nullopt}, kStart);
    s.setAccount("second", kStart);       // the idle driver is ended: the next starts afresh
    s.exited("exited with status 0", kStart);
    s.setAccount("first", kStart);
    s.prompt("again", kStart);
    s.message(Hello{1, "h"}, kStart);
    const std::uint64_t open = s.state().openTurn;
    CHECK(open != 0);
    CHECK(s.message(Error{"out of usage credits", "wait", open, ErrorCode::UsageLimit}, kStart).usageLimit);
}

void testCreditsKept() {
    Config c = config();
    c.account = "first";
    c.autoAccount = false;
    std::uint64_t wall = 1796090000ull * 1000;
    c.wallMs = [&wall] { return wall; };
    Output o;
    Supervisor s(c, {}, kStart, &o);
    const auto limit = [&](std::uint64_t turn, std::optional<std::uint64_t> resetAt, Millis at) {
        s.message(Error{"usage limit reached", "wait", turn, ErrorCode::UsageLimit, resetAt}, at);
        s.message(Done{turn, Outcome::Error, std::nullopt, std::nullopt}, at);
        s.rotationExhausted();
    };
    s.prompt("go", kStart);
    s.message(Hello{1, "h"}, kStart);
    limit(1, 1796090400, kStart);
    CHECK(s.credits() == (sync::Credits{true, 1796090400, "first"}) && s.creditsHeld());
    // The check reaches the limit again, and this time the harness says no time: the time known stays.
    s.prompt("check", kStart + 1);
    CHECK(s.state().openTurn == 2);
    limit(2, std::nullopt, kStart + 1);
    CHECK(s.credits().out && s.credits().resetAt == 1796090400);
    CHECK(s.creditsHeld());
    // Still held: a wake is dropped and a prompt of the server's is not taken.
    s.message(Wake{"Sub-agents finished."}, kStart + 2);
    CHECK(s.state().openTurn == 0 && s.state().waiting.empty());
    o = s.prompt("from the bus", kStart + 3, false);
    CHECK(o.effects.empty() && o.commands.empty() && s.state().waiting.empty());
    // A newer report that gives a time replaces it.
    s.prompt("check again", kStart + 4);
    limit(3, 1796093000, kStart + 4);
    CHECK(s.credits().out && s.credits().resetAt == 1796093000 && s.creditsHeld());
    // Credits back: the time goes with them, and a limit after that with no time shows none.
    s.prompt("back?", kStart + 5);
    s.message(Done{4, Outcome::Ok, std::nullopt, std::nullopt}, kStart + 5);
    CHECK(!s.credits().out && s.credits().resetAt == 0);
    s.prompt("again", kStart + 6);
    limit(5, std::nullopt, kStart + 6);
    CHECK(s.credits().out && s.credits().resetAt == 0 && !s.creditsHeld());
}

// A switch of account takes the red away (Glenn, 2026-11-30; models/OutOfCredits.tla Switch, witness WCreditsSwitch):
// the credits that ran out were the old account's. When the session's account changes, the bubble and its hold go,
// the cursor is no longer red for them, a hold the limit put on starting is lifted, and the prompts the person queued
// go on the new account. Nothing new is sent that the person did not ask for.
// Out of credits is no break (Glenn, 2026-11-30: "I don't need to see a red cursor when out of credits. No cursor is
// fine." and "red prompt is just a convenient way to signal ai is broken somehow"): while out, the supervisor shows
// the AI idle or busy, never Down for the credits, and the window draws no cursor (sync::withCredits); the bubble is
// the one status. A break while out is still Down, so still red: here, the AI's place gone. Plant: shownActivity
// turning Down while out, as it did.
void testCreditsCursor() {
    Config c = config();
    c.account = "first";
    c.autoAccount = false;
    Output o;
    Supervisor s(c, {}, kStart, &o);
    s.prompt("go", kStart);
    s.message(Hello{1, "h"}, kStart);
    s.message(Error{"usage limit reached", "wait", 1, ErrorCode::UsageLimit, 1796090400}, kStart);
    s.message(Done{1, Outcome::Error, std::nullopt, std::nullopt}, kStart);
    s.rotationExhausted();
    CHECK(s.credits().out && s.shownActivity() == sync::Activity::Idle);
    s.setPresent(false, kStart + 1);
    CHECK(s.credits().out && s.shownActivity() == sync::Activity::Down);
    s.setPresent(true, kStart + 2);
    CHECK(s.credits().out && s.shownActivity() != sync::Activity::Down);
    // /clear while out (Glenn, 2026-11-30: "If I go "/clear" it should clear everything, but then put the "Out of
    // credits" bubble there"): the conversation starts over, the state, and so the bubble, stays.
    const sync::Credits before = s.credits();
    s.resetContext(false, kStart + 3);
    CHECK(s.credits() == before && s.credits().out && s.shownActivity() != sync::Activity::Down);
}

// Tabula rasa (Glenn, 2026-12-10, ~05:05 ET: "stop clears queued prompts" / "its a blank slate. tabula rasa." / "It
// means stop everything. The only thing not done is clearing the context."), which supersedes #1272's "the person's
// plain stop drops no wake": every stop of the person's is the blank slate, and a wake kept through a credits hold and
// a limit's wake are cancelled by it (blankSlate), past the reset time too; nothing opens a turn by itself. A session's
// own stop (an archive's) drops them as before #1272, stopped or not. The person's prompt then opens the next turn with
// their words alone (models/StopGrey.tla BlankSlateEmpty, NoTurnWhileStopped).
void testStopDropsWakes() {
    std::uint64_t wall = 1796090000ull * 1000;
    bool stopped = false;
    Config c = config();
    c.account = "first";
    c.autoAccount = false;
    c.wallMs = [&wall] { return wall; };
    c.stopped = [&stopped] { return stopped; };
    const auto heldWakeOf = [&](Output& o) {
        auto s = std::make_unique<Supervisor>(c, sync::DriverState{}, kStart, &o);
        s->prompt("go", kStart);
        s->message(Hello{1, "h"}, kStart);
        s->message(Busy{true}, kStart);
        s->message(Error{"usage limit reached", "wait", 1, ErrorCode::UsageLimit, 1796090400}, kStart);
        s->message(Done{1, Outcome::Error, std::nullopt, std::nullopt}, kStart);
        s->rotationExhausted();
        s->message(Wake{"1 sub-agent finished:\n- a: done"}, kStart + 1);
        CHECK(s->wakeHeld() && s->creditsHeld());
        return s;
    };
    // The blank slate, with no turn open and the harness's work still running: the held wake is cancelled, the work
    // stopped; past the reset time nothing opens a turn; the person's prompt opens one with their words alone.
    for (const bool blank : {true, false}) {
        wall = 1796090000ull * 1000;
        stopped = false;
        Output o;
        auto kept = heldWakeOf(o);
        stopped = true;     // the hub's stop comes first (Hub::blankSlate), then the supervisor's
        const Output stopOut = blank ? kept->blankSlate(kStart + 2) : kept->stop(kStart + 2);
        CHECK(written(stopOut) == std::vector<ServerMessage>{ServerMessage(Stop{1})});
        CHECK(!kept->wakeHeld());
        // The blank slate also ends the harness at once, idle as it is (blank_slate_ends_the_harness).
        if (blank) {
            CHECK(ended(*kept, stopOut));
            kept->exited("exited with status 0", kStart + 2);
        }
        wall = 1796090500ull * 1000;
        kept->message(Busy{false}, kStart + 3);
        const Output tick = kept->tick(kStart + 4);
        CHECK(written(tick).empty());
        CHECK(kept->state().openTurn == 0 && !kept->wakeHeld());
        CHECK(kept->shownActivity() == sync::Activity::Idle);
        stopped = false;
        Output back = kept->prompt("back", kStart + 5);
        if (blank) {
            CHECK(kinds(back) == std::vector<Kind>{Kind::Start});
            back = kept->message(Hello{1, "h"}, kStart + 6);
        }
        CHECK(kept->state().openTurn == 2);
        std::vector<std::string> prompts;
        for (const ServerMessage& m : written(back))
            if (const auto* send = std::get_if<driver::Send>(&m)) prompts.push_back(send->prompt);
        CHECK(prompts == std::vector<std::string>{"back"});
    }
    // A limit's wake pending (work the limit interrupted, out at the start): the stop cancels it, blank slate or not.
    for (const bool blank : {true, false}) {
        wall = 1796090000ull * 1000;
        stopped = false;
        sync::DriverState was;
        was.nextTurn = 5;
        was.working = true;
        Config at = c;
        at.outAtStart = sync::Credits{true, 1796090400, "first"};
        Output o;
        Supervisor s(at, was, kStart, &o);
        CHECK(s.limitWake() && s.held());
        stopped = true;
        if (blank) s.blankSlate(kStart + 1);
        else s.stop(kStart + 1);
        CHECK(!s.limitWake());
        wall = 1796090500ull * 1000;
        o = s.tick(kStart + 2);
        CHECK(o.commands.empty() && s.state().openTurn == 0 && !s.limitWake());
        CHECK(s.shownActivity() == sync::Activity::Idle);
        stopped = false;
        o = s.prompt("hello", kStart + 3);
        CHECK(kinds(o) == std::vector<Kind>{Kind::Start});
        CHECK(s.state().waiting == std::vector<std::string>{"hello"});
    }
}

// The person's prompt is never stranded (Johnny's walk of #1272): one that finds the AI still stopped (the hub could not
// end the stop) still opens its turn; nothing held is dropped for it, the limit's wake and a held "go on" kept until the
// stop has really ended, then superseded together.
void testPersonPromptWhileStopped() {
    bool stopped = true;
    Config c = config();
    c.stopped = [&stopped] { return stopped; };
    sync::DriverState was;
    was.nextTurn = 5;
    was.working = true;          // a "go on" owed since the restart, held while stopped
    Output o;
    Supervisor s(c, was, kStart, &o);
    CHECK(o.commands.empty() && s.state().waiting == std::vector<std::string>{kInterruptedPrompt});
    o = s.prompt("hello", kStart + 1);
    CHECK(kinds(o) == std::vector<Kind>{Kind::Start});
    s.message(Hello{1, "h"}, kStart + 2);
    CHECK(s.state().openTurn == 5);
    // The person's words opened it; the "go on" still waits, kept while the stop holds.
    CHECK(s.state().waiting == std::vector<std::string>{kInterruptedPrompt});
}

// What a stopped turn gives back (Johnny's walk of #1272): written into the turn and never taken in, then the person's
// stop. Only what is positively the person's (typed or queued in their tab) goes, at the front, in its own order, and
// opens the next turn; another AI's message and a goal's command stay held behind it while the AI is stopped
// (models/StopGrey.tla NoTurnWhileStopped, witness WStopGreyPeerGivenBack).
void testStopGivesBackThePersonsOnly() {
    bool stopped = false;
    Config c = config();
    c.stopped = [&stopped] { return stopped; };
    const auto sentPrompt = [](const Output& o) {
        std::string prompt;
        for (const ServerMessage& m : written(o))
            if (const auto* send = std::get_if<driver::Send>(&m)) prompt = send->prompt;
        return prompt;
    };
    // Another AI's message, then the person's, both written into the turn; the stop lands before either is taken.
    {
        Output o;
        Supervisor s(c, {}, kStart, &o);
        s.prompt("go", kStart);
        s.message(Hello{1, "h", {"steer", "settled"}}, kStart + 1);
        s.bus("Nexus message from bo (id nx-9-00000000000000000000000000000001)\nbo's note", kStart + 2);
        s.steer("the person's words", kStart + 3);
        s.message(driver::Queue{1, {1, 2}, {}}, kStart + 3);     // both answered: queued, neither taken in
        stopped = true;
        s.stop(kStart + 4);
        s.message(Settled{1, false}, kStart + 5);
        o = s.message(Done{1, Outcome::Stopped, std::nullopt, std::nullopt}, kStart + 5);
        CHECK(s.state().openTurn == 2);
        CHECK(sentPrompt(o) == "the person's words");
        CHECK(s.state().waiting.size() == 1 && sync::busPrompt(s.state().waiting.front()));
        // The next turn's end: bo's message stays held, the AI still stopped.
        o = s.message(Done{2, Outcome::Ok, std::nullopt, std::nullopt}, kStart + 6);
        CHECK(s.state().openTurn == 0 && s.state().waiting.size() == 1);
        stopped = false;
    }
    // A goal's command written into the turn, given back while stopped: held, no turn.
    {
        Output o;
        Supervisor s(c, {}, kStart, &o);
        s.prompt("go", kStart);
        s.message(Hello{1, "h", {"steer", "settled"}}, kStart + 1);
        s.steer("/goal finish the port", kStart + 2, true);
        s.message(driver::Queue{1, {1}, {}}, kStart + 2);
        stopped = true;
        s.stop(kStart + 3);
        s.message(Settled{1, false}, kStart + 4);
        s.message(Done{1, Outcome::Stopped, std::nullopt, std::nullopt}, kStart + 4);
        CHECK(s.state().openTurn == 0);
        CHECK(s.state().waiting == std::vector<std::string>{"/goal finish the port"});
        stopped = false;
    }
}

// The blank slate's stopped turn (Glenn, 2026-12-10: "stop clears queued prompts" / "its a blank slate. tabula rasa."):
// what was written into it and never taken in is dropped as the queue is, the person's words and a goal's command
// with it, and another AI's message too, handed to the hub in Output::peerDropped so its sender is told (the owner,
// 2026-12-11: "both should clear everything"; sync::keptByStop false). No turn opens; the person's next prompt goes
// alone (models/StopGrey.tla StopClearsQueue, DroppedTold).
void testBlankSlateDropsGivenBackSteers() {
    bool stopped = false;
    Config c = config();
    c.stopped = [&stopped] { return stopped; };
    Output o;
    Supervisor s(c, {}, kStart, &o);
    s.prompt("go", kStart);
    s.message(Hello{1, "h", {"steer", "settled"}}, kStart + 1);
    s.bus("Nexus message from bo (id nx-9-00000000000000000000000000000001)\nbo's note", kStart + 2);
    s.steer("the person's words", kStart + 3);
    s.steer("/goal finish the port", kStart + 3, true);
    s.message(driver::Queue{1, {1, 2, 3}, {}}, kStart + 3);     // all answered: queued, none taken in
    s.queued("queued for later", kStart + 3);
    stopped = true;
    s.blankSlate(kStart + 4);
    s.message(Settled{1, false}, kStart + 5);
    o = s.message(Done{1, Outcome::Stopped, std::nullopt, std::nullopt}, kStart + 5);
    CHECK(s.state().openTurn == 0);
    CHECK(written(o).empty() || std::none_of(written(o).begin(), written(o).end(), [](const ServerMessage& m) {
        return std::holds_alternative<driver::Send>(m);
    }));
    CHECK(s.state().waiting.empty());
    CHECK(o.peerDropped.size() == 1 && sync::busPrompt(o.peerDropped.front()));
    CHECK(s.queue().empty());
    // The harness is ended at the stopped turn's done (blank_slate_ends_the_harness).
    CHECK(ended(s, o));
    s.exited("exited with status 0", kStart + 5);
    CHECK(s.shownActivity() == sync::Activity::Idle);
    // The person types again: their words alone open the turn, in a fresh harness; bo's message follows it.
    stopped = false;
    o = s.prompt("fresh", kStart + 6);
    CHECK(kinds(o) == std::vector<Kind>{Kind::Start});
    o = s.message(Hello{1, "h", {"steer", "settled"}}, kStart + 7);
    std::vector<std::string> prompts;
    for (const ServerMessage& m : written(o))
        if (const auto* send = std::get_if<driver::Send>(&m)) prompts.push_back(send->prompt);
    CHECK(prompts == std::vector<std::string>{"fresh"});
    CHECK(s.state().waiting.empty());
}

// The blank slate drops another AI's message waiting for the next turn too, also when it is all that waits (the owner,
// 2026-12-11: "both should clear everything"): the hub tells its sender (Hub::blankSession, Hub::dropMail). Before, it
// was kept whole (a bug then: kept prompts moved out of a list that stayed gave them to the AI as empty prompts).
void testBlankSlateKeepsPeerMessagesWhole() {
    bool stopped = false;
    Config c = config();
    c.stopped = [&stopped] { return stopped; };
    Output o;
    Supervisor s(c, {}, kStart, &o);
    s.prompt("go", kStart);
    s.message(Hello{1, "h"}, kStart + 1);
    const std::string note = "Nexus message from bo (id nx-9-00000000000000000000000000000001)\nbo's note";
    s.bus(note, kStart + 2);
    CHECK(s.state().waiting == std::vector<std::string>{note});
    stopped = true;
    s.blankSlate(kStart + 3);
    CHECK(s.state().waiting.empty());
}

// The harness's own later work (Glenn, 2026-12-10: "If the AI has any tasks or timers set in their own harness for the
// session being stopped, they are cleared on /stop"; "It means stop everything. The only thing not done is clearing
// the context."): what a harness schedules or keeps running in its own process (Claude Code's session crons, /loop
// wakeups, background tasks; the rpc harnesses' own) ends with that process. So the blank slate ends the driver at its
// first idle point, quietly (no failed start, no notice), and the next prompt starts a fresh one with --resume of the
// same harness session: the context survives. Idle at the stop: ended at once. Working: ended at the stopped turn's
// done. A prompt the person typed after the stop goes to the fresh driver, never the old one. Nothing to end with no
// driver running.
void testBlankSlateEndsTheHarness() {
    bool stopped = false;
    Config c = config();
    c.stopped = [&stopped] { return stopped; };
    const auto session = [&](Supervisor& s) {
        s.prompt("one", kStart);
        s.message(Hello{1, "h"}, kStart + 1);
        s.message(Session{"s-1"}, kStart + 2);
    };
    // Idle.
    {
        Output o;
        Supervisor s(c, {}, kStart, &o);
        session(s);
        s.message(Done{1, Outcome::Ok, std::nullopt, std::nullopt}, kStart + 3);
        CHECK(s.phase() == Phase::Idle);
        stopped = true;
        o = s.blankSlate(kStart + 4);
        CHECK(ended(s, o) && s.retiring() && o.effects.empty());
        o = s.exited("exited with status 0", kStart + 5);
        CHECK(s.phase() == Phase::None && s.failedStarts() == 0 && o.commands.empty());
        stopped = false;
        o = s.prompt("two", kStart + 6);
        CHECK(kinds(o) == std::vector<Kind>{Kind::Start});
        CHECK(hasArgs(o, {"--resume", "s-1"}));
        o = s.message(Hello{1, "h"}, kStart + 7);
        CHECK(sends(o, 2, "two"));
    }
    // Working: the stopped turn's done ends it; the person's prompt typed meanwhile waits for the fresh driver.
    {
        Output o;
        Supervisor s(c, {}, kStart, &o);
        session(s);
        stopped = true;
        o = s.blankSlate(kStart + 3);
        CHECK(written(o) == std::vector<ServerMessage>{ServerMessage(Stop{1})});
        CHECK(s.phase() == Phase::Stopping);
        stopped = false;
        s.prompt("after", kStart + 4);
        o = s.message(Done{1, Outcome::Stopped, std::nullopt, std::nullopt}, kStart + 5);
        CHECK(ended(s, o) && s.retiring());
        CHECK(written(o).empty());                       // nothing written to the old harness
        o = s.exited("exited with status 0", kStart + 6);
        CHECK(kinds(o) == std::vector<Kind>{Kind::Start});
        CHECK(hasArgs(o, {"--resume", "s-1"}));
        o = s.message(Hello{1, "h"}, kStart + 7);
        CHECK(sends(o, 2, "after"));
    }
    // No driver: nothing to end; the next start is as ever.
    {
        sync::DriverState known;
        known.session = "s-1";
        known.sessionAccount = "";
        Output o;
        Supervisor s(c, known, kStart, &o);
        stopped = true;
        o = s.blankSlate(kStart + 1);
        CHECK(o.commands.empty() && s.phase() == Phase::None);
        stopped = false;
        o = s.prompt("x", kStart + 2);
        CHECK(kinds(o) == std::vector<Kind>{Kind::Start} && hasArgs(o, {"--resume", "s-1"}));
        o = s.message(Hello{1, "h"}, kStart + 3);
        CHECK(sends(o, 1, "x"));                         // a fresh harness is never ended for an old stop
    }
}

// The person's prompt leads after a stop (#1272: "Their prompt goes first and the held messages and wakes come after
// it"), also when it arrives while the stopped turn still ends, and also when a step comes between the hub's end of the
// stop and the prompt (writeNext waits for it): bo's message, held, follows it.
void testPersonLeadsAfterStop() {
    bool stopped = false;
    Config c = config();
    c.stopped = [&stopped] { return stopped; };
    const auto sentPrompt = [](const Output& o) {
        std::string prompt;
        for (const ServerMessage& m : written(o))
            if (const auto* send = std::get_if<driver::Send>(&m)) prompt = send->prompt;
        return prompt;
    };
    const std::string note = "Nexus message from bo (id nx-9-00000000000000000000000000000001)\nbo's note";
    // Typed while the stopped turn still ends.
    {
        Output o;
        Supervisor s(c, {}, kStart, &o);
        s.prompt("go", kStart);
        s.message(Hello{1, "h"}, kStart + 1);
        s.bus(note, kStart + 2);
        stopped = true;
        s.blankSlate(kStart + 3);
        stopped = false;
        s.prompt("me first", kStart + 4);
        o = s.message(Done{1, Outcome::Stopped, std::nullopt, std::nullopt}, kStart + 5);
        // The stop ends the driver at the done (blank_slate_ends_the_harness); the fresh one takes the person's first.
        CHECK(ended(s, o));
        s.exited("exited with status 0", kStart + 5);
        o = s.message(Hello{1, "h"}, kStart + 6);
        CHECK(sentPrompt(o) == "me first");
        CHECK(s.state().waiting.empty());       // bo's note dropped by the stop, its sender told (the hub)
    }
    // Idle, with a step between the end of the stop and the prompt.
    {
        stopped = false;
        Output o;
        Supervisor s(c, {}, kStart, &o);
        s.prompt("go", kStart);
        s.message(Hello{1, "h"}, kStart + 1);
        s.message(Done{1, Outcome::Ok, std::nullopt, std::nullopt}, kStart + 2);
        stopped = true;
        s.blankSlate(kStart + 2);
        s.exited("exited with status 0", kStart + 2);   // ended at once, idle (blank_slate_ends_the_harness)
        s.bus(note, kStart + 3);                // held: the AI is stopped
        CHECK(s.state().waiting == std::vector<std::string>{note});
        stopped = false;
        // The hub ended the stop; the person's prompt is still on its way, and the drivers' sync of the slot comes first.
        o = s.configure(c.command, c.cwd, c.configured, kStart + 4);
        CHECK(sentPrompt(o).empty());
        // A fresh driver started for what waits says hello: it is given nothing until the person's prompt.
        if (s.phase() == Phase::Starting) o = s.message(Hello{1, "h"}, kStart + 4);
        CHECK(sentPrompt(o).empty());
        o = s.prompt("me first", kStart + 5);
        if (s.phase() == Phase::Starting) o = s.message(Hello{1, "h"}, kStart + 6);
        CHECK(sentPrompt(o) == "me first");
    }
}

// The stop clears a native goal in the harness, and opens no turn for it (the coordinator's ruling of 2026-12-10,
// against Glenn's "It means stop everything." and stay-stopped): the stop only records the clear, first in what waits,
// where it survives a restart. It goes to the harness right before the person's next prompt, as its own command, with
// nothing put before it (marked as a goal command for Codex, the typed /goal clear for Claude and Grok), and what the
// harness says of it is not a reply. It never goes while the AI is stopped, nor ahead of another AI's message or a wake.
void testBlankSlateClearsTheGoal() {
    bool stopped = false;
    Config c = config();
    c.maxEntryBytes = 100;
    c.stopped = [&stopped] { return stopped; };
    const auto sent = [](const Output& o) {
        std::vector<std::pair<std::string, bool>> out;
        for (const ServerMessage& m : written(o))
            if (const auto* send = std::get_if<driver::Send>(&m)) out.emplace_back(send->prompt, send->goalCommand);
        return out;
    };
    const auto replies = [](const Output& o) {
        std::size_t n = 0;
        for (const Effect& e : o.effects) n += e.what == What::Reply ? 1 : 0;
        return n;
    };
    const std::string note = "Nexus message from bo (id nx-9-00000000000000000000000000000001)\nbo's note";
    for (const bool codex : {false, true}) {
        // A turn open at the stop: no turn opens for the clear, the driver ends at idle, the pip goes grey.
        stopped = false;
        Output o;
        Supervisor s(c, {}, kStart, &o);
        s.prompt("go", kStart);
        s.message(Hello{1, "h"}, kStart + 1);
        stopped = true;
        o = s.blankSlate(kStart + 2, "/goal clear", codex);
        CHECK(sent(o).empty());
        o = s.message(Done{1, Outcome::Stopped, std::nullopt, std::nullopt}, kStart + 3);
        CHECK(sent(o).empty() && ended(s, o));
        s.exited("exited with status 0", kStart + 4);
        o = s.tick(kStart + 5);
        CHECK(o.commands.empty() && s.state().openTurn == 0);
        CHECK(s.shownActivity() == sync::Activity::Idle);
        // Another AI's message after the stop, once the stop has ended elsewhere: it goes, the clear does not.
        s.bus(note, kStart + 6);
        stopped = false;
        o = s.stoppedSeen(kStart + 7);
        if (s.phase() == Phase::Starting) o = s.message(Hello{1, "h"}, kStart + 8);
        CHECK((sent(o) == std::vector<std::pair<std::string, bool>>{{note, false}}));
        o = s.message(Done{2, Outcome::Ok, std::nullopt, std::nullopt}, kStart + 9);
        CHECK(sent(o).empty());
        // The person's next prompt: the clear first, its words not a reply, then the prompt.
        o = s.prompt("next", kStart + 10);
        CHECK((sent(o) == std::vector<std::pair<std::string, bool>>{{"/goal clear", codex}}));
        o = s.message(Text{3, "Goal cleared."}, kStart + 11);
        o = s.message(TextEnd{3}, kStart + 11);
        CHECK(replies(o) == 0);
        o = s.message(Done{3, Outcome::Ok, std::nullopt, std::nullopt}, kStart + 12);
        CHECK(replies(o) == 0);
        CHECK((sent(o) == std::vector<std::pair<std::string, bool>>{{"next", false}}));
        o = s.message(Done{4, Outcome::Ok, std::nullopt, std::nullopt}, kStart + 13);
        CHECK(sent(o).empty());                                     // exactly one clear
    }
    // A restart between the stop and the prompt: the pending clear is in the stored state, and still goes first.
    {
        stopped = true;
        Output o;
        Supervisor s(c, {}, kStart, &o);
        s.blankSlate(kStart + 1, "/goal clear", false);
        const sync::DriverState stored = s.state();
        Supervisor again(c, stored, kStart + 2, &o);
        o = again.tick(kStart + 3);
        CHECK(o.commands.empty());
        stopped = false;
        o = again.prompt("hello", kStart + 4);
        CHECK(kinds(o) == std::vector<Kind>{Kind::Start});
        o = again.message(Hello{1, "h"}, kStart + 5);
        CHECK((sent(o) == std::vector<std::pair<std::string, bool>>{{"/goal clear", false}}));
        o = again.message(Done{1, Outcome::Ok, std::nullopt, std::nullopt}, kStart + 6);
        CHECK((sent(o) == std::vector<std::pair<std::string, bool>>{{"hello", false}}));
    }
}

// The person's prompt is never stranded (#1272), a pending goal clear notwithstanding: the stop flag still on when it
// comes (the hub could not end the stop: a failed store write), the person's prompt makes the clear and then itself
// deliverable at once, in that order. It is what ends the stop.
void testPersonPromptWhileStoppedWithGoalClear() {
    Config c = config();
    c.maxEntryBytes = 100;
    c.stopped = [] { return true; };            // forced on: the store did not take the stop's end
    const auto sent = [](const Output& o) {
        std::vector<std::string> out;
        for (const ServerMessage& m : written(o))
            if (const auto* send = std::get_if<driver::Send>(&m)) out.push_back(send->prompt);
        return out;
    };
    sync::DriverState pending;
    pending.waiting = {std::string(kPendingGoalClear) + "/goal clear"};
    Output o;
    Supervisor s(c, pending, kStart, &o);
    CHECK(o.commands.empty());
    o = s.prompt("hello", kStart + 1);
    CHECK(kinds(o) == std::vector<Kind>{Kind::Start});
    o = s.message(Hello{1, "h"}, kStart + 2);
    CHECK((sent(o) == std::vector<std::string>{"/goal clear"}));
    o = s.message(Done{1, Outcome::Ok, std::nullopt, std::nullopt}, kStart + 3);
    CHECK((sent(o) == std::vector<std::string>{"hello"}));
    CHECK(s.state().waiting.empty());
}

void testCreditsSwitch() {
    std::uint64_t wall = 1796090000ull * 1000;
    // Pinned: out with a reset time ahead, then the person selects another account.
    {
        Config c = config();
        c.account = "first";
        c.autoAccount = false;
        c.wallMs = [&wall] { return wall; };
        Output o;
        Supervisor s(c, {}, kStart, &o);
        s.prompt("go", kStart);
        s.message(Hello{1, "h"}, kStart);
        s.message(Error{"usage limit reached", "wait", 1, ErrorCode::UsageLimit, 1796090400}, kStart);
        s.message(Done{1, Outcome::Error, std::nullopt, std::nullopt}, kStart);
        s.rotationExhausted();
        CHECK(s.credits().out && s.creditsHeld() && s.shownActivity() == sync::Activity::Idle);
        o = s.setAccount("second", kStart + 1, false);
        CHECK(!s.credits().out && s.credits() == sync::Credits{});
        CHECK(!s.creditsHeld());
        CHECK(s.shownActivity() != sync::Activity::Down);
        CHECK(written(o).empty() && s.state().waiting.empty());       // setAccount sends nothing (accountSwitched does)
        // The new account runs out in turn: the bubble names it, with the time its harness gave.
        s.prompt("on second", kStart + 2);
        if (s.phase() == Phase::Ending) s.exited("exited with status 0", kStart + 2);
        if (s.phase() == Phase::Starting) s.message(Hello{1, "h"}, kStart + 2);
        CHECK(s.state().openTurn == 2);
        s.message(Error{"usage limit reached", "wait", 2, ErrorCode::UsageLimit}, kStart + 3);
        s.message(Done{2, Outcome::Error, std::nullopt, std::nullopt}, kStart + 3);
        s.rotationExhausted();
        CHECK(s.credits() == (sync::Credits{true, 0, "second"}));      // the first account's time is not the second's
        // The same account again changes nothing: out stays out.
        Supervisor same(c, {}, kStart, &o);
        same.prompt("go", kStart);
        same.message(Hello{1, "h"}, kStart);
        same.message(Error{"usage limit reached", "wait", 1, ErrorCode::UsageLimit, 1796090400}, kStart);
        same.message(Done{1, Outcome::Error, std::nullopt, std::nullopt}, kStart);
        same.rotationExhausted();
        same.setAccount("first", kStart + 1, false);
        CHECK(same.credits().out && same.creditsHeld());
    }
    // Rotating: the limit stopped the work and no account could take it, so starting was held; the person's queued
    // prompt waits behind it. They select another account: the hold goes and the queued prompt runs there.
    {
        Config c = config();
        c.account = "first";
        c.autoAccount = true;
        c.wallMs = [&wall] { return wall; };
        Output o;
        Supervisor s(c, {}, kStart, &o);
        s.prompt("go", kStart);
        s.message(Hello{1, "h"}, kStart);
        s.queued("later", kStart);
        CHECK(s.queue() == std::vector<std::string>{"later"});
        s.message(Error{"usage limit reached", "wait", 1, ErrorCode::UsageLimit, 1796090400}, kStart);
        s.exited("exited with status 0", kStart + 1);
        s.rotationExhausted();
        CHECK(s.credits().out && s.held() && s.queue() == std::vector<std::string>{"later"});
        CHECK(s.shownActivity() == sync::Activity::Idle);
        o = s.setAccount("second", kStart + 2, false);
        CHECK(!s.credits().out && !s.creditsHeld());
        CHECK(!s.held());
        CHECK(kinds(o) == std::vector<Kind>{Kind::Start});
        o = s.message(Hello{1, "h"}, kStart + 3);
        CHECK(sends(o, 2, "later"));
    }
}

// The person's switch of account tells the AI to go on (Glenn, 2026-12-04: "I would like you to push an implicit
// \"Please continue\" after I switch to a new account"; Supervisor::accountSwitched, Supervisor.tla Switched and
// SwitchContinues): out of credits on one account, the switch to another puts kSwitchedPrompt first among the waiting
// prompts, and the next driver, under the new account, is sent it as its first turn, shown as nobody's entry. Once per
// switch, never into an open turn, never past a prompt already waiting (the person's or the server's own), never with
// the server stopping or the AI out of ais.json. Plants: drop the putFirst in accountSwitched (the first case goes red);
// drop its openTurn guard (the open-turn case); drop isServerPrompt from the constructor's `told` (the restart case).
void testAccountSwitched() {
    const auto personEntries = [](const Output& o) {
        return std::count_if(o.effects.begin(), o.effects.end(),
                             [](const Effect& e) { return e.what == What::Prompt; });
    };
    // The common case: the AI ran out of credits mid-work, and the person switched.
    {
        Config c = config();
        c.account = "first";
        Output o;
        Supervisor s(c, {}, kStart, &o);
        s.prompt("go", kStart);
        s.message(Hello{1, "h"}, kStart);
        s.message(Error{"usage limit reached", "wait", 1, ErrorCode::UsageLimit, 0}, kStart);
        s.message(Done{1, Outcome::Error, std::nullopt, std::nullopt}, kStart);
        s.rotationExhausted();
        CHECK(s.credits().out && s.state().openTurn == 0 && s.state().waiting.empty());
        o = s.setAccount("second", kStart + 1, false);
        CHECK(written(o).empty() && s.state().waiting.empty());       // setAccount alone sends nothing
        o = s.accountSwitched(kStart + 1);
        CHECK(s.state().waiting == std::vector<std::string>{kSwitchedPrompt} && o.durable && personEntries(o) == 0);
        CHECK(written(o).empty());                                    // the old driver is ended first, never sent it
        if (s.phase() == Phase::Ending) o = s.exited("exited with status 0", kStart + 2);
        CHECK(s.phase() == Phase::Starting && s.driverAccount() == "second");
        o = s.message(Hello{1, "h"}, kStart + 3);
        CHECK(sends(o, 2, kSwitchedPrompt) && personEntries(o) == 0);
        CHECK(s.state().waiting.empty() && s.state().openTurn == 2);
        // A second switch while the AI works on it: the turn is open, so nothing more.
        o = s.setAccount("third", kStart + 4, false);
        o = s.accountSwitched(kStart + 4);
        CHECK(s.state().waiting.empty() && written(o).empty());
    }
    // A turn running: it finishes on the old account and is never told again after it.
    {
        Supervisor s = working("build it");
        s.setAccount("second", kStart + 2, false);
        Output o = s.accountSwitched(kStart + 2);
        CHECK(s.state().waiting.empty() && written(o).empty() && personEntries(o) == 0);
        o = s.message(Done{1, Outcome::Ok, std::nullopt, std::nullopt}, kStart + 3);
        CHECK(s.state().waiting.empty());
        for (const auto& m : written(o)) CHECK(!(m == ServerMessage(Send{2, kSwitchedPrompt})));
    }
    // The person's prompt already waiting goes first and alone: it is enough.
    {
        Supervisor s = make();
        s.prompt("hi", kStart);
        CHECK(s.state().waiting == std::vector<std::string>{"hi"});
        s.setAccount("second", kStart + 1, false);
        s.accountSwitched(kStart + 1);
        CHECK(s.state().waiting == std::vector<std::string>{"hi"});
    }
    // The server's own prompt to go on already waiting (a restart that cut a turn): one is enough.
    {
        sync::DriverState open;
        open.nextTurn = 4;
        open.openTurn = 3;
        open.working = true;
        Output first;
        Supervisor s(config(), open, kStart, &first);
        CHECK(s.state().waiting == std::vector<std::string>{kInterruptedPrompt});
        s.setAccount("second", kStart + 1, false);
        s.accountSwitched(kStart + 1);
        CHECK(s.state().waiting == std::vector<std::string>{kInterruptedPrompt});
    }
    // Two switches in a row with nothing running: the second finds the first's prompt waiting, so still one.
    {
        Supervisor s = make();
        s.setAccount("second", kStart, false);
        s.accountSwitched(kStart);
        s.setAccount("third", kStart + 1, false);
        s.accountSwitched(kStart + 1);
        CHECK(s.state().waiting == std::vector<std::string>{kSwitchedPrompt});
    }
    // A restart with the switch's prompt waiting and the AI marked working: it is the server's prompt, so the restart
    // writes no second one (Supervisor.tla Resumed, FirstIsServers).
    {
        sync::DriverState marked;
        marked.nextTurn = 3;
        marked.working = true;
        marked.waiting = {kSwitchedPrompt};
        Output first;
        Supervisor s(config(), marked, kStart, &first);
        CHECK(s.state().waiting == std::vector<std::string>{kSwitchedPrompt});
    }
    // The server stopping, or the AI out of ais.json: nothing.
    {
        Supervisor s = make();
        s.shutdown(kStart);
        s.setAccount("second", kStart + 1, false);
        s.accountSwitched(kStart + 1);
        CHECK(s.state().waiting.empty());
        Supervisor out = make();
        out.setPresent(false, kStart);
        out.setAccount("second", kStart + 1, false);
        out.accountSwitched(kStart + 1);
        CHECK(out.state().waiting.empty());
    }
}

// A provider's stated wait (the owner, 2026-11-30: "without attempting to circumvent any limits or try to put any
// additional load onto anthropic's services"; Credits::throttled, OutOfCredits.tla Throttle and NothingSentWhileHeld): a
// turn that ends in a rate limit or an overload with a time to come back holds what the person did not ask for until
// then: a wake is kept, a prompt of the server's is not taken (its bus message stays in its inbox). No bubble shows and
// nothing is owed; the person's own prompt goes, and takes the kept wake. Once the time passes, or a turn is answered,
// nothing is held, and the kept wake goes at the next pass (OutOfCredits.tla Deliver, HeldDeliversAfterWait). A wait
// not stated holds nothing. Time is an argument: the wall clock is the test's.
void testThrottleHeld() {
    Config c = config();
    c.maxRecoveries = 3;
    std::uint64_t wall = 1796090000ull * 1000;
    c.wallMs = [&wall] { return wall; };
    Output o;
    Supervisor s(c, {}, kStart, &o);
    s.prompt("go", kStart);
    s.message(Hello{1, "h"}, kStart);
    s.message(Error{"Claude reported a rate limit", "wait", 1, ErrorCode::RateLimit, 1796090300}, kStart);
    s.message(Done{1, Outcome::Error, std::nullopt, std::nullopt}, kStart);
    CHECK(s.creditsHeld() && s.throttleHeld() && !s.outHeld() && !s.credits().out && !s.owed());
    CHECK(s.shownActivity() == sync::Activity::Down);
    // A wake: kept, nothing sent. A prompt of the server's: not taken.
    o = s.message(Wake{"Sub-agents finished."}, kStart + 1);
    CHECK(written(o).empty() && s.state().openTurn == 0 && s.state().waiting.empty() && s.wakeHeld());
    o = s.prompt("from the bus", kStart + 2, false);
    CHECK(o.effects.empty() && o.commands.empty() && s.state().waiting.empty());
    // Nothing retried, long past any backoff.
    o = s.tick(kStart + 600'000);
    CHECK(o.commands.empty() && s.state().openTurn == 0);
    CHECK(s.wakeHeld());
    // A later wait stated stands over an earlier one; an earlier one does not shorten it.
    // The person's own prompt goes, held or not, and its answer ends the hold.
    o = s.prompt("try again", kStart + 600'001);
    if (s.phase() == Phase::Starting) s.message(Hello{1, "h"}, kStart + 600'001);
    CHECK(s.state().openTurn == 2);
    CHECK(!s.wakeHeld());    // the person's turn took it: the driver gives that turn what it held
    s.message(Error{"overloaded", "wait", 2, ErrorCode::RateLimit, 1796090100}, kStart + 600'002);
    s.message(Done{2, Outcome::Error, std::nullopt, std::nullopt}, kStart + 600'002);
    CHECK(s.throttledUntil() == 1796090300);
    o = s.prompt("once more", kStart + 600'003);
    if (s.phase() == Phase::Starting) s.message(Hello{1, "h"}, kStart + 600'003);
    CHECK(s.state().openTurn == 3);
    s.message(Done{3, Outcome::Ok, std::nullopt, std::nullopt}, kStart + 600'004);
    CHECK(!s.creditsHeld() && !s.throttleHeld());
    o = s.prompt("from the bus", kStart + 600'005, false);
    CHECK(s.state().openTurn == 4 || !s.state().waiting.empty());
    // A switch of account ends a wait the provider stated for the account before (the switch is the person's or the
    // rotation's; the wait was the old account's).
    Supervisor switched(c, {}, kStart, &o);
    switched.prompt("go", kStart);
    switched.message(Hello{1, "h"}, kStart);
    switched.message(Error{"too many requests", "wait", 1, ErrorCode::RateLimit, 1796090300}, kStart);
    switched.message(Done{1, Outcome::Error, std::nullopt, std::nullopt}, kStart);
    CHECK(switched.throttleHeld());
    switched.setAccount("second", kStart + 1, false);
    CHECK(!switched.throttleHeld() && !switched.creditsHeld());
    // The time passes: nothing is held.
    Supervisor passes(c, {}, kStart, &o);
    passes.prompt("go", kStart);
    passes.message(Hello{1, "h"}, kStart);
    passes.message(Error{"too many requests", "wait", 1, ErrorCode::RateLimit, 1796090300}, kStart);
    passes.message(Done{1, Outcome::Error, std::nullopt, std::nullopt}, kStart);
    CHECK(passes.creditsHeld());
    passes.message(Wake{"Sub-agents finished."}, kStart + 1);
    CHECK(passes.wakeHeld());
    // Not before the wait: a pass a second short of it sends nothing.
    wall = 1796090299ull * 1000;
    o = passes.tick(kStart + 2);
    CHECK(written(o).empty() && passes.wakeHeld() && passes.state().openTurn == 0);
    wall = 1796090300ull * 1000;
    CHECK(!passes.creditsHeld());
    // After it: the next pass sends the kept wake as the driver's wake, and nothing shows in the transcript.
    o = passes.tick(kStart + 3);
    const auto sentAfter = written(o);
    CHECK(sentAfter.size() == 1 && sentAfter[0] == ServerMessage(Send{2, "Sub-agents finished.", true}));
    CHECK(!passes.wakeHeld() && passes.state().openTurn == 2 && o.effects.empty());
    // No wait stated: nothing is held, and nothing is owed either.
    wall = 1796090000ull * 1000;
    Supervisor none(c, {}, kStart, &o);
    none.prompt("go", kStart);
    none.message(Hello{1, "h"}, kStart);
    none.message(Error{"too many requests", "wait", 1, ErrorCode::RateLimit}, kStart);
    none.message(Done{1, Outcome::Error, std::nullopt, std::nullopt}, kStart);
    CHECK(!none.creditsHeld() && !none.owed() && !none.credits().out);
}

// A reported quota is a known turn boundary. Only that boundary licenses a fresh continuation.
void testContinuation() {
    Config c = config();
    c.account = "first";
    c.autoAccount = true;
    Output o;
    Supervisor s(c, {}, kStart, &o);
    s.prompt("original task", kStart);
    s.message(Hello{1, "h"}, kStart);
    s.prompt("later task", kStart);
    s.message(Text{1, "partial"}, kStart);
    auto limit = Error{"out of credits", "wait", 1, ErrorCode::UsageLimit};
    auto stale = limit;
    stale.turn = 42;
    CHECK(!s.message(stale, kStart).usageLimit);
    CHECK(s.state().openTurn == 1 && s.state().continuationPrompt.empty());
    auto other = limit;
    other.code = ErrorCode::Harness;
    CHECK(!s.message(other, kStart).usageLimit && s.state().continuationPrompt.empty());
    o = s.message(limit, kStart);
    CHECK(o.usageLimit && o.durable && ended(s, o));
    CHECK((whats(o) == std::vector<What>{What::Reply, What::Error}));
    CHECK(s.state().openTurn == 0 && s.state().continuationPrompt == "original task" && s.awaitingRotation());

    // A named pin committed while auto is handing off must consume the same pending request as
    // recovery from that selection. Later work stays queued behind it in both cases.
    for (const bool restartAfterPin : {false, true}) {
        Config pinned = c;
        if (restartAfterPin) {
            pinned.autoAccount = false;
            pinned.account = "second";
        }
        Supervisor switched(pinned, s.state(), kStart, &o);
        if (!restartAfterPin) {
            CHECK(o.commands.empty());
            o = switched.setAccount("second", kStart, false);
        }
        CHECK(kinds(o) == std::vector<Kind>{Kind::Start});
        o = switched.message(Hello{1, "h"}, kStart);
        const auto lines = written(o);
        CHECK(lines.size() == 1 && std::holds_alternative<Send>(lines.front()) &&
              std::get<Send>(lines.front()).turn == 2 &&
              std::get<Send>(lines.front()).prompt.ends_with("original task"));
        CHECK(switched.state().waiting == std::vector<std::string>{"later task"});
    }
    // The same selection may arrive just before the old payer reports its cap. Its report
    // is valid for the open turn even though the session already records the new payer.
    for (const auto cap : {ErrorCode::UsageLimit, ErrorCode::ModelLimit}) {
        Supervisor finishing(c, {}, kStart, &o);
        finishing.prompt("finish this", kStart);
        finishing.message(Hello{1, "h"}, kStart);
        finishing.setAccount("second", kStart, false);
        CHECK(finishing.state().openTurn == 1);
        const auto oldPayerLimit = Error{"out of credits", "wait", 1, cap};
        o = finishing.message(oldPayerLimit, kStart);
        CHECK(o.durable && ended(finishing, o));
        CHECK(!finishing.state().modelLimitPending && !finishing.awaitingRotation());
        CHECK(finishing.state().continuationPrompt == "finish this");
        CHECK(kinds(finishing.exited("finished", kStart)) == std::vector<Kind>{Kind::Start});
        const auto lines = written(finishing.message(Hello{1, "h"}, kStart));
        CHECK(lines.size() == 1 && std::holds_alternative<Send>(lines.front()) &&
              std::get<Send>(lines.front()).turn == 2 &&
              std::get<Send>(lines.front()).prompt.ends_with("finish this"));
    }
    Supervisor unchanged(c, s.state(), kStart, &o);
    CHECK(unchanged.setAccount("first", kStart, false).commands.empty() && unchanged.awaitingRotation());
    o = unchanged.rotationExhausted();
    CHECK(o.durable && whats(o) == std::vector<What>{What::Notice} && unchanged.held());
    CHECK(unchanged.state().waiting == std::vector<std::string>{"later task"});

    // The checkpoint before a move survives a restart. No work goes back to an exhausted payer.
    Supervisor recovered(c, s.state(), kStart, &o);
    CHECK(o.commands.empty() && recovered.awaitingRotation());
    o = recovered.setAccount("second", kStart, true);
    CHECK(kinds(o) == std::vector<Kind>{Kind::Start});
    o = recovered.message(Hello{1, "h"}, kStart);
    const auto writes = written(o);
    CHECK(writes.size() == 1 && std::holds_alternative<Send>(writes.front()));
    if (writes.size() == 1 && std::holds_alternative<Send>(writes.front())) {
        const auto& send = std::get<Send>(writes.front());
        CHECK(send.turn == 2 && send.prompt.ends_with("original task") && !contains(send.prompt, "later task"));
    }
    CHECK(recovered.state().waiting == std::vector<std::string>{"later task"});
    // If a sent continuation crashes at an ambiguous point, it is cut, never replayed.
    c.account = "second";
    Supervisor ambiguous(c, recovered.state(), kStart, &o);
    CHECK((whats(o) == std::vector<What>{What::Cut}) && ambiguous.state().continuationPrompt.empty());
    CHECK(ambiguous.state().waiting.front() == kInterruptedPrompt);
    limit.turn = 2;
    recovered.message(limit, kStart);
    CHECK(recovered.state().exhaustedAccounts == std::vector<std::string>({"first", "second"}));
    Supervisor all(c, recovered.state(), kStart, &o);
    CHECK(all.awaitingRotation() && all.rotationExhausted().durable && all.held());
    CHECK(!all.awaitingRotation() && all.state().waiting == std::vector<std::string>{"later task"});

    Supervisor stopped(c, recovered.state(), kStart, &o);
    CHECK(stopped.stop(kStart).durable && stopped.state().continuationPrompt.empty());
    CHECK(stopped.state().waiting == std::vector<std::string>{"later task"});

    // A model-specific limit waits for a choice even on a pinned subscription. Fallback keeps that payer.
    c.autoAccount = false;
    Supervisor choice(c, {}, kStart, &o);
    choice.prompt("choose the artwork", kStart);
    choice.message(Hello{1, "h"}, kStart);
    limit.turn = 1;
    limit.code = ErrorCode::ModelLimit;
    CHECK(!choice.message(limit, kStart).usageLimit);
    CHECK(choice.state().modelLimitPending && !choice.awaitingRotation());
    // Interrupted work waiting on the person's choice is never grey (Idle: stopped, nothing pending), with a prompt
    // waiting behind it or not, and after a restart, when the turn's error is no longer held (GreyCursor.tla
    // IdleMeansStopped).
    CHECK(choice.activity() == sync::Activity::Down);
    {
        Supervisor probe = choice;
        probe.prompt("and then this", kStart);
        CHECK(probe.state().waiting.size() == 1 && probe.activity() == sync::Activity::Down);
        Supervisor after(c, probe.state(), kStart, &o);
        CHECK(!after.turnErrored() && after.state().modelLimitPending && after.activity() == sync::Activity::Down);
        // The person's stop ends the interrupted work: the prompt behind it goes on, so it is busy, never grey.
        probe.stop(kStart);
        CHECK(!probe.state().modelLimitPending && probe.activity() == sync::Activity::Busy);
    }
    auto selected = choice.state();
    selected.modelLimitPending = false;
    selected.exhaustedAccounts.clear();
    Supervisor restored(c, choice.state(), kStart, &o);
    CHECK(o.commands.empty());
    restored.acceptModelChoice(selected);
    restored.setOptions("fallback", "", kStart);
    // The fallback model goes with the start (--model), so the continuation's send comes with no settings line.
    const Output started = restored.setAccount("second", kStart);
    CHECK(kinds(started) == std::vector<Kind>{Kind::Start} && hasArgs(started, {"--model", "fallback"}));
    CHECK(written(restored.message(Hello{1, "h"}, kStart)).size() == 1);
}

struct Group {
    const char* name;
    void (*run)();
};

// ---- steering (docs/driver-protocol.md, "Steering a turn"; models/Steering.tla) ----

const std::vector<std::string> kSteering = {"steer", "follow-up", "settled"};

// A supervisor whose driver named `features` and holds turn 1 of "hi" open.
Supervisor steered(const std::vector<std::string>& features = kSteering) {
    Supervisor s = make();
    s.prompt("hi", kStart);
    s.message(Hello{1, "h", features}, kStart + 1);
    CHECK(s.phase() == Phase::Working && s.state().openTurn == 1);
    return s;
}

Done doneOf(std::uint64_t turn, Outcome outcome = Outcome::Ok) {
    return Done{turn, outcome, std::nullopt, std::nullopt};
}

// ---- other AIs' messages: a backlog in one turn, oldest first, and never one ahead of an older one (Emma, 2026-12-01:
// "Waiting 27" took 27 turns, and reply_to messages jumped ahead of older broadcasts; models/BusMail.tla) ----

std::string busMessage(const std::string& id, const std::string& body) {
    return "Nexus message from bo (id " + id + ")\nSent: 2026-12-01T10:00:00Z\nSubject: s\n\n" + body;
}

Supervisor wide(const std::vector<std::string>& features = {}) {
    Config c = config();
    c.maxEntryBytes = 32 * 1024;
    Output o;
    Supervisor s(c, {}, kStart, &o);
    s.prompt("hi", kStart);
    s.message(Hello{1, "h", features}, kStart + 1);
    CHECK(s.phase() == Phase::Working && s.state().openTurn == 1);
    return s;
}

void testBusBacklog() {
    const auto a = busMessage("nx-1-a", "one"), b = busMessage("nx-1-b", "two"), c = busMessage("nx-1-c", "three");
    {
        // Three wait while a turn runs: the next turn gives all three, oldest first, saying so.
        Supervisor s = wide();
        for (const auto* m : {&a, &b, &c}) s.prompt(*m, kStart + 2, false);
        CHECK(s.state().waiting.size() == 3);
        Output o = s.message(doneOf(1), kStart + 3);
        const auto w = written(o);
        CHECK(w.size() == 1 && std::holds_alternative<Send>(w[0]));
        if (w.size() == 1 && std::holds_alternative<Send>(w[0])) {
            const std::string& p = std::get<Send>(w[0]).prompt;
            CHECK(std::get<Send>(w[0]).turn == 2);
            CHECK(contains(p, "3 messages from other AIs waited for you") && contains(p, "oldest first"));
            CHECK(contains(p, "nexus does not decide whether a later one replaces an earlier one"));
            const auto ia = p.find("[1 of 3]\n" + a), ib = p.find("[2 of 3]\n" + b), ic = p.find("[3 of 3]\n" + c);
            CHECK(ia != p.npos && ib != p.npos && ic != p.npos && ia < ib && ib < ic);
        }
        CHECK(s.state().waiting.empty());
    }
    {
        // The person's prompt between them ends the batch: nothing is taken out of order.
        Supervisor s = wide();
        s.prompt(a, kStart + 2, false);
        s.prompt(b, kStart + 2, false);
        s.prompt("person", kStart + 2);
        s.prompt(c, kStart + 2, false);
        Output o = s.message(doneOf(1), kStart + 3);
        auto w = written(o);
        CHECK(w.size() == 1 && std::holds_alternative<Send>(w[0]) &&
              contains(std::get<Send>(w[0]).prompt, "[2 of 2]\n" + b));
        o = s.message(doneOf(2), kStart + 4);
        CHECK(sends(o, 3, "person"));
        o = s.message(doneOf(3), kStart + 5);
        CHECK(sends(o, 4, c));      // one alone goes as it came
    }
    {
        // What does not fit within four of the hub's text limit goes in the next turn, still in order: five of
        // 30,000 bytes are four, then one.
        Supervisor s = wide();
        std::vector<std::string> big;
        for (char x : std::string("vwxyz")) big.push_back(busMessage(std::string("nx-1-") + x, std::string(30000, x)));
        for (const auto& m : big) s.prompt(m, kStart + 2, false);
        Output o = s.message(doneOf(1), kStart + 3);
        auto w = written(o);
        CHECK(w.size() == 1 && std::holds_alternative<Send>(w[0]) &&
              contains(std::get<Send>(w[0]).prompt, "[4 of 4]\n" + big[3]));
        o = s.message(doneOf(2), kStart + 4);
        CHECK(sends(o, 3, big[4]));
    }
    {
        // A steering driver: a message into the running turn when nothing waits; behind an older one when one does.
        Supervisor s = wide(kSteering);
        Output o = s.bus(a, kStart + 2);
        CHECK(written(o).size() == 1 && std::holds_alternative<Steer>(written(o)[0]) && s.state().waiting.empty());

        Output first;
        Config cfg = config();
        cfg.maxEntryBytes = 32 * 1024;
        Supervisor t(cfg, {}, kStart, &first);
        t.prompt("hi", kStart);
        t.bus(a, kStart);                   // while the driver starts: it waits
        t.message(Hello{1, "h", kSteering}, kStart + 1);
        CHECK(t.phase() == Phase::Working && t.state().waiting == std::vector<std::string>{a});
        o = t.bus(b, kStart + 2);           // a is older and waits: b waits behind it, never into the turn ahead of it
        CHECK(written(o).empty() && (t.state().waiting == std::vector<std::string>{a, b}));
        t.message(Settled{1, false}, kStart + 3);
        o = t.message(doneOf(1), kStart + 3);
        const auto w = written(o);
        CHECK(w.size() == 1 && std::holds_alternative<Send>(w[0]) &&
              std::get<Send>(w[0]).prompt.find("[1 of 2]\n" + a) < std::get<Send>(w[0]).prompt.find("[2 of 2]\n" + b));
    }
    {
        // What is another AI's message: the two headers the server writes, and nothing else.
        CHECK(sync::busPrompt(a) && sync::busPrompt("Message from cy on the message bus (id 1-0)\nSent: x\n\nhi") &&
              !sync::busPrompt("Message from cy\n\nhi") && !sync::busPrompt("Nexus message from bo"));
    }
}

// ---- coming back (docs/coming-back.md; models/Ledger.tla): presence and the return summary ----

// A supervisor whose presence is `duty` and whose return summary is `owed` (taken when a turn's prompt is written), with
// a steering driver holding turn 1 of "hi" open.
Supervisor present(const sync::Duty& duty, std::string& owed, std::vector<std::string> features = kSteering) {
    Config c = config();
    c.maxEntryBytes = 32 * 1024;
    c.presence = [&duty] { return duty; };
    c.returnSummary = [&owed](const std::vector<std::string>&) { return std::exchange(owed, std::string()); };
    Output o;
    Supervisor s(c, {}, kStart, &o);
    s.prompt("hi", kStart);
    s.message(Hello{1, "h", std::move(features)}, kStart + 1);
    CHECK(s.phase() == Phase::Working && s.state().openTurn == 1);
    return s;
}

void testComingBack() {
    const auto a = busMessage("nx-1-a", "one"), b = busMessage("nx-1-b", "two");
    {
        // Available: another AI's message never goes into the running turn (AvailableNoSteer); it opens the next.
        sync::Duty duty = sync::Duty::Available;
        std::string owed;
        Supervisor s = present(duty, owed);
        Output o = s.bus(a, kStart + 2);
        CHECK(written(o).empty() && s.state().waiting == std::vector<std::string>{a});
        s.message(Settled{1, false}, kStart + 3);
        o = s.message(doneOf(1), kStart + 3);
        CHECK((written(o) == std::vector<ServerMessage>{Send{2, a, false, false, true}}));  // peer talk (rough edge 27)
        // On duty again: into the running turn, as always.
        duty = sync::Duty::On;
        o = s.bus(b, kStart + 4);
        CHECK(written(o).size() == 1 && std::holds_alternative<Steer>(written(o)[0]));
    }
    {
        // Off duty: a message that waits is not written; the person's prompt behind it goes first (PersonAlwaysGoes,
        // NoneWhileOff), and with only the message left the AI shows stopped, grey, never busy.
        sync::Duty duty = sync::Duty::Off;
        std::string owed;
        Supervisor s = present(duty, owed);
        s.bus(a, kStart + 2);
        s.prompt("person", kStart + 2);
        s.message(Settled{1, false}, kStart + 3);
        Output o = s.message(doneOf(1), kStart + 3);
        CHECK(sends(o, 2, "person"));
        CHECK(s.state().waiting == std::vector<std::string>{a});
        s.message(Settled{2, false}, kStart + 4);
        o = s.message(doneOf(2), kStart + 4);
        CHECK(written(o).empty() && s.state().openTurn == 0 && s.activity() == sync::Activity::Idle);
        o = s.presenceSeen(kStart + 5);
        CHECK(written(o).empty());
        // Back on duty: what waited goes at the next look, with the summary owed before it.
        duty = sync::Duty::On;
        owed = "[nexus: since you were last here]\nYour presence: on duty.\n\n";
        const std::string back = owed;
        o = s.presenceSeen(kStart + 6);
        CHECK((written(o) == std::vector<ServerMessage>{Send{3, back + a, false, false, true}}));  // a peer turn behind a summary
        CHECK(owed.empty() && s.state().waiting.empty());
        o = s.presenceSeen(kStart + 7);
        CHECK(written(o).empty());
    }
    {
        // Off duty: the person's native command that goes ahead of a waiting message keeps its goal mark, and the
        // message behind it never takes the mark (a bus prompt cannot become a native operation).
        sync::Duty duty = sync::Duty::Off;
        std::string owed;
        Supervisor s = present(duty, owed);
        s.bus(a, kStart + 2);
        s.prompt("/goal clear", kStart + 2, true, true);
        CHECK((s.state().waiting == std::vector<std::string>{a, "/goal clear"}));
        s.message(Settled{1, false}, kStart + 3);
        Output o = s.message(doneOf(1), kStart + 3);
        CHECK((written(o) == std::vector<ServerMessage>{Send{2, "/goal clear", false, true}}));
        CHECK(s.state().waiting == std::vector<std::string>{a} && s.state().waitingGoals.empty());
        s.message(Settled{2, false}, kStart + 4);
        o = s.message(doneOf(2), kStart + 4);
        CHECK(written(o).empty());
        CHECK(written(s.presenceSeen(kStart + 5)).empty());
        duty = sync::Duty::On;
        o = s.presenceSeen(kStart + 6);
        CHECK((written(o) == std::vector<ServerMessage>{Send{3, a, false, false, true}}));  // a plain peer turn
    }
    {
        // The summary opens the next turn's prompt, before anything else, once; a turn the harness woke itself for
        // carries none, and leaves it for the next.
        sync::Duty duty = sync::Duty::On;
        const std::string summary = "[nexus: since you were last here]\nNothing is in flight.\n\n";
        std::string owed;
        Supervisor s = present(duty, owed, {});
        owed = summary;
        s.message(Done{1, Outcome::Ok, std::nullopt, std::nullopt}, kStart + 2);
        Output o = s.message(Wake{"Sub-agents finished."}, kStart + 3);
        CHECK(written(o).size() == 1 && written(o)[0] == ServerMessage(Send{2, "Sub-agents finished.", true}));
        CHECK(owed == summary);
        s.message(Done{2, Outcome::Ok, std::nullopt, std::nullopt}, kStart + 4);
        o = s.prompt("back", kStart + 5);
        CHECK(sends(o, 3, summary + "back"));
        CHECK(owed.empty());
        s.message(Done{3, Outcome::Ok, std::nullopt, std::nullopt}, kStart + 6);
        o = s.prompt("again", kStart + 7);
        CHECK(sends(o, 4, "again"));
    }
}

// ---- a message steered into the running turn stands where it was taken in (Glenn, 2026-11-30: "Ignore the CLA should
// have been below all that."; models/SteerPlace.tla Placed) ----

void testSteerPlace() {
    {
        // Text of a background turn that began before the person's message: the AI's reply, and no notice of the
        // server's own (Glenn, 2026-12-07, of "This reply arrived while your latest message was still awaiting
        // confirmation.": "I don't want to see this").
        Supervisor s = steered();
        CHECK(s.message(Text{1, "previous"}, kStart + 2).effects.empty());
        const Output ended = s.message(TextEnd{1}, kStart + 3);
        CHECK(ended.effects.size() == 1 && ended.effects.front().what == Effect::What::Reply &&
              ended.effects.front().text == "previous");
        CHECK(s.message(Text{1, "current"}, kStart + 4).effects.empty());
    }
    {
        Supervisor s = steered({"steer", "settled"});
        s.queued("low", kStart + 2);
        s.queued("high", kStart + 3);
        s.message(Settled{1, false}, kStart + 4);
        const Output o = s.message(doneOf(1), kStart + 5);
        CHECK(sends(o, 2, "low\n\nhigh") && o.taken == 2 && s.queue().empty());
    }
    for (bool accepted : {false, true}) {
        Supervisor s = steered({"steer", "settled"});
        s.steer("high", kStart + 2);
        s.message(driver::Queue{1, {1}, {}}, kStart + 3);
        if (accepted) s.message(driver::Queue{1, {}, {}}, kStart + 4);
        // A reply while the steer is still unconfirmed gathers as the AI's text, with no notice before it.
        CHECK(s.message(Text{1, "Reply"}, kStart + 5).effects.empty());
        CHECK(s.message(Text{1, "."}, kStart + 6).effects.empty());
        s.message(Settled{1, false}, kStart + 7);
        const Output finished = s.message(doneOf(1), kStart + 8);
        CHECK(sends(finished, 2, "high") == !accepted);
    }
    {
        // The AI's text streams, the person steers, the text streams on: the reply so far goes into the session first,
        // then the person's entry, then the rest, which gathers afresh.
        Supervisor s = steered({"steer", "settled"});
        s.message(Text{1, "Rea"}, kStart + 2);      // make() keeps entries to 10 bytes
        s.message(Text{1, "ding"}, kStart + 3);
        Output o = s.steer("Ignore it", kStart + 4);
        CHECK((whats(o) == std::vector<What>{What::Reply, What::Prompt}));
        CHECK(o.effects[0].text == "Reading" && o.effects[1].text == "Ignore it" && o.effects[1].turn == 1);
        CHECK(!s.gathering());
        s.message(Text{1, " After."}, kStart + 5);
        CHECK(s.gathered() == " After.");
        o = s.message(TextEnd{1}, kStart + 6);
        CHECK(whats(o) == std::vector<What>{What::Reply} && o.effects[0].text == " After.");
    }
    {
        // The same for an empty Enter that takes the queue into the turn, and for a follow-up.
        Supervisor s = steered();
        s.message(Text{1, "Working"}, kStart + 2);
        s.queued("q1", kStart + 2);
        Output o = s.takeQueue("\n\n", kStart + 3);
        CHECK((whats(o) == std::vector<What>{What::Reply, What::Prompt}) && o.effects[0].text == "Working");
        s.message(Text{1, "more"}, kStart + 4);
        o = s.followUp("then this", kStart + 5);
        CHECK((whats(o) == std::vector<What>{What::Reply, What::Prompt}) && o.effects[0].text == "more");
    }
    {
        // Nothing growing: only the person's entry.
        Supervisor s = steered({"steer", "settled"});
        const Output o = s.steer("go", kStart + 2);
        CHECK(whats(o) == std::vector<What>{What::Prompt});
    }
    {
        // The text after the cut goes on the block the cut closed mid-way (Effect::continues), open and closed, so a
        // window that hides the message draws one text: a link the cut fell inside draws whole. The reply before the cut
        // goes on nothing; a block the driver ends goes on nothing after it.
        Supervisor s = steered({"steer", "settled"});
        s.message(Text{1, "in [b.sh"}, kStart + 2);
        Output o = s.steer("note", kStart + 3);
        CHECK(!o.effects[0].continues && s.continuing());     // what comes next goes on this block
        s.message(Text{1, "](f)"}, kStart + 4);
        CHECK(s.gathered() == "](f)" && s.continuing());
        o = s.steer("again", kStart + 5);     // cut again mid-block: still the same block
        CHECK((whats(o) == std::vector<What>{What::Reply, What::Prompt}) && o.effects[0].continues);
        s.message(Text{1, ", done."}, kStart + 6);
        o = s.message(TextEnd{1}, kStart + 7);
        CHECK(whats(o) == std::vector<What>{What::Reply} && o.effects[0].continues && !s.continuing());
        s.message(Text{1, "Next."}, kStart + 8);
        CHECK(!s.continuing());
        o = s.message(TextEnd{1}, kStart + 9);
        CHECK(!o.effects[0].continues);
    }
    {
        // A message taken in after the block ended (nothing growing) cuts nothing: the next text is a block of its own.
        Supervisor s = steered({"steer", "settled"});
        s.message(Text{1, "Done."}, kStart + 2);
        s.message(TextEnd{1}, kStart + 3);
        s.steer("go", kStart + 4);
        s.message(Text{1, "Then."}, kStart + 5);
        CHECK(!s.continuing());
        const Output o = s.message(doneOf(1), kStart + 6);
        CHECK(!o.effects.empty() && o.effects[0].what == What::Reply && !o.effects[0].continues);
    }
    {
        // Text past the entry limit (10 bytes here): each piece after the first goes on the block.
        Supervisor s = steered({"steer", "settled"});
        const Output o = s.message(Text{1, "0123456789abcdefghijKL"}, kStart + 2);
        CHECK((whats(o) == std::vector<What>{What::Reply, What::Reply}));
        CHECK(!o.effects[0].continues && o.effects[1].continues && s.continuing() && s.gathered() == "KL");
    }
}

// ---- peer talk: a turn another AI's message opens is marked, a turn the person opens never is (docs/peer-talk.md;
// models/PeerTalk.tla PersonNeverPeer, JoinedIsPerson) ----

std::vector<bool> peers(const Output& o) {
    std::vector<bool> p;
    for (const Effect& e : o.effects) p.push_back(e.peer);
    return p;
}

void testPeerTalk() {
    {
        // Another AI's message opens the turn: its Prompt says so, and the AI's text and tool lines in it are peer talk.
        Supervisor s = make();
        Output o = s.prompt("Message from stella", kStart, false, false, true);
        CHECK(whats(o) == std::vector<What>{What::Prompt} && o.effects[0].peer);
        s.message(Hello{1, "h", {"steer", "settled"}}, kStart + 1);
        CHECK(s.phase() == Phase::Working && s.peerTurn());
        s.message(Text{1, "Noted"}, kStart + 2);
        CHECK(s.gathered() == "Noted");     // growing, and folded as it grows (Hub::setOpen's peer)
        o = s.message(driver::Tool{1, "nexus_bus_send", "to stella"}, kStart + 3);
        CHECK((whats(o) == std::vector<What>{What::Reply, What::Tool}) && (peers(o) == std::vector<bool>{true, true}));
        // The person writes into it: the reply so far stays peer talk, the person's entry and all after it do not.
        s.message(Text{1, "More"}, kStart + 4);
        o = s.steer("what are you two doing?", kStart + 5);
        CHECK((whats(o) == std::vector<What>{What::Reply, What::Prompt}) && (peers(o) == std::vector<bool>{true, false}));
        CHECK(!s.peerTurn());
        s.message(Text{1, "Telling"}, kStart + 6);
        o = s.message(TextEnd{1}, kStart + 7);
        CHECK(whats(o) == std::vector<What>{What::Reply} && !o.effects[0].peer);
    }
    {
        // The person's turn: another AI's message steered into it is not peer talk, nor is anything of the turn.
        Supervisor s = steered({"steer", "settled"});
        Output o = s.bus("Message from emma", kStart + 2);
        CHECK(whats(o) == std::vector<What>{What::Prompt} && !o.effects[0].peer && !s.peerTurn());
        s.message(Text{1, "Hello"}, kStart + 3);
        o = s.message(TextEnd{1}, kStart + 4);
        CHECK(whats(o) == std::vector<What>{What::Reply} && !o.effects[0].peer);
    }
    {
        // Another AI's message waits behind the person's turn (a driver that takes no steer): the person's turn stays
        // the person's, and the message's own turn after it is peer talk; a goal reminder's turn after that is not.
        Supervisor s = steered({});
        Output o = s.bus("Message from emma", kStart + 2);
        CHECK(o.effects.back().what == What::Prompt && o.effects.back().peer && !s.peerTurn());
        s.prompt("goal: keep going", kStart + 2, false);
        o = s.message(Text{1, "Mine"}, kStart + 3);
        o = s.message(TextEnd{1}, kStart + 4);
        CHECK(!o.effects[0].peer);
        o = s.message(doneOf(1), kStart + 5);
        CHECK(s.state().openTurn == 2 && s.peerTurn());
        // The driver is told the turn is peer talk (send's peer; rough edge 27), and only that turn.
        CHECK((written(o) == std::vector<ServerMessage>{Send{2, "Message from emma", false, false, true}}));
        s.message(Text{2, "Peer"}, kStart + 6);
        o = s.message(doneOf(2), kStart + 7);
        CHECK(o.effects[0].what == What::Reply && o.effects[0].peer);
        CHECK(s.state().openTurn == 3 && !s.peerTurn());
        CHECK((written(o) == std::vector<ServerMessage>{Send{3, "goal: keep going"}}));
        o = s.message(Text{3, "Goal"}, kStart + 8);
        o = s.message(TextEnd{3}, kStart + 9);
        CHECK(!o.effects[0].peer);
    }
    {
        // A failure or a stop in a peer turn is never peer talk: what went wrong always shows.
        Supervisor s = make();
        s.prompt("Message from stella", kStart, false, false, true);
        s.message(Hello{1, "h", {}}, kStart + 1);
        s.message(Text{1, "Half"}, kStart + 2);
        const Output o = s.message(doneOf(1, Outcome::Stopped), kStart + 3);
        CHECK((whats(o) == std::vector<What>{What::Reply, What::Stopped}) && (peers(o) == std::vector<bool>{true, false}));
    }
    {
        // The person's queue taken into a peer turn (an empty Enter) makes it the person's from there.
        Supervisor s = make();
        s.prompt("Message from stella", kStart, false, false, true);
        s.message(Hello{1, "h", {"steer", "settled"}}, kStart + 1);
        s.message(Text{1, "Peer"}, kStart + 2);
        s.queued("q1", kStart + 2);
        Output o = s.takeQueue("\n\n", kStart + 3);
        CHECK((whats(o) == std::vector<What>{What::Reply, What::Prompt}) && (peers(o) == std::vector<bool>{true, false}));
        CHECK(!s.peerTurn());
    }
    {
        // Another AI's message written into a peer turn and never taken in waits again at the done, and the turn it
        // opens is peer talk too; the person's, given back the same way, opens the person's.
        Supervisor s = make();
        s.prompt("Message from stella", kStart, false, false, true);
        s.message(Hello{1, "h", {"steer", "settled"}}, kStart + 1);
        s.bus("Message from emma", kStart + 2);
        s.steer("and me", kStart + 2);
        s.message(driver::Queue{1, {1, 2}, {}}, kStart + 3);   // both still in the harness's queue when a stop settles
        s.stop(kStart + 4);
        s.message(Settled{1, true}, kStart + 5);
        s.message(doneOf(1, Outcome::Stopped), kStart + 6);
        CHECK(s.state().openTurn == 2 && s.openPrompt() == "Message from emma" && s.peerTurn());
        s.message(Settled{2, false}, kStart + 7);
        s.message(doneOf(2), kStart + 8);
        CHECK(s.state().openTurn == 3 && s.openPrompt() == "and me" && !s.peerTurn());
    }
}

// ---- an empty Enter never ends the AI's sub-agents (Glenn, 2026-11-30; models/TakeQueue.tla KeepsAgents) ----

void testTakeQueueKeepsAgents() {
    {
        // A driver that takes a message into the turn (Claude's, from 2026-11-30), with two child agents running and
        // three prompts queued: the whole queue, oldest first and joined, is written into the open turn as one steer,
        // shown as the person's entry of that turn. No stop: the turn runs on, and the child agents with it.
        Supervisor s = steered({"steer", "settled"});
        s.message(ChildAgents{2}, kStart + 2);
        for (const char* q : {"q1", "q2", "q3"}) {
            s.queued(q, kStart + 2);
        }
        Output o = s.takeQueue("\n\n", kStart + 3);
        CHECK((written(o) == std::vector<ServerMessage>{driver::Steer{1, 1, "q1\n\nq2\n\nq3", false, true}}));
        CHECK(s.phase() == Phase::Working && s.activeAgents() == 3 && !s.joining());
        CHECK(o.taken == 3 && whats(o) == std::vector<What>{What::Prompt} && o.effects[0].turn == 1);
        CHECK(o.effects[0].text == "q1\n\nq2\n\nq3" && s.queue().empty());
        // The AI reads it at its next tool boundary; the turn ends on its own, with nothing to give back.
        s.message(driver::Queue{1, {1}, {}}, kStart + 4);
        s.message(driver::Queue{1, {}, {}}, kStart + 5);
        s.message(Settled{1, false}, kStart + 6);
        o = s.message(doneOf(1), kStart + 7);
        CHECK(s.phase() == Phase::Idle && s.state().waiting.empty() && s.activeAgents() == 2);
    }
    {
        // With no child agent running it is written into the turn all the same: never a stop.
        Supervisor s = steered({"steer", "settled"});
        s.queued("a", kStart + 2);
        const Output o = s.takeQueue("+", kStart + 3);
        CHECK((written(o) == std::vector<ServerMessage>{driver::Steer{1, 1, "a", false, true}}) && s.phase() == Phase::Working);
    }
    {
        // Not taken in before the turn's end (the driver's last queue still names it): it waits again, first, and is
        // the next turn's one prompt.
        Supervisor s = steered({"steer", "settled"});
        s.queued("a", kStart + 2);
        s.queued("b", kStart + 2);
        s.takeQueue("+", kStart + 3);
        s.message(driver::Queue{1, {1}, {}}, kStart + 4);
        s.message(Settled{1, false}, kStart + 5);
        const Output o = s.message(doneOf(1), kStart + 6);
        CHECK(sends(o, 2, "a+b") && s.queue().empty());
    }
    {
        // Past the hub's text limit (this config's maxEntryBytes, 10) what fits goes into the turn, and the rest at the
        // turn's end as one prompt.
        Supervisor s = steered({"steer", "settled"});
        for (const char* q : {"1234", "5678", "9a"}) {
            s.queued(q, kStart + 2);
        }
        Output o = s.takeQueue("\n\n", kStart + 3);
        CHECK((written(o) == std::vector<ServerMessage>{driver::Steer{1, 1, "1234\n\n5678", false, true}}) && s.joining());
        CHECK(o.taken == 2 && s.queue() == std::vector<std::string>{"9a"});
        s.message(driver::Queue{1, {1}, {}}, kStart + 4);
        s.message(driver::Queue{1, {}, {}}, kStart + 5);
        s.message(Settled{1, false}, kStart + 6);
        o = s.message(doneOf(1), kStart + 7);
        CHECK(o.taken == 1 && sends(o, 2, "9a"));
    }
    {
        // A driver that takes nothing into a turn (an rpc harness's), with a child agent running: the turn is not
        // stopped, since a stop ends the agent with it; the queue goes as the next turn's one prompt at its end.
        Supervisor s = working("go");
        s.message(ChildAgents{1}, kStart + 2);
        s.queued("a", kStart + 2);
        s.queued("b", kStart + 2);
        Output o = s.takeQueue("\n\n", kStart + 3);
        CHECK(o.commands.empty() && o.effects.empty() && s.phase() == Phase::Working && s.joining());
        CHECK(s.activeAgents() == 2 && s.queue().size() == 2);
        o = s.message(doneOf(1), kStart + 4);
        CHECK(o.taken == 2 && sends(o, 2, "a\n\nb") && s.activeAgents() == 2);
    }
    {
        // A steering driver whose turn has settled takes nothing more into it: with a child agent running, it waits
        // for the turn's end the same way.
        Supervisor s = steered({"steer", "settled"});
        s.message(ChildAgents{1}, kStart + 2);
        s.message(Settled{1, false}, kStart + 3);
        s.queued("a", kStart + 4);
        const Output o = s.takeQueue("\n\n", kStart + 5);
        CHECK(o.commands.empty() && s.phase() == Phase::Working && s.joining());
    }
    {
        // A prompt given back waits ahead of the queue: the queue is not written into the turn past it, or it would
        // reach the AI first (models/TakeQueue.tla QueuedOnceInOrder, TLC's counterexample of 2026-11-30). With no
        // child agent running the turn is stopped, and the waiting prompt and then the queue follow in order.
        Supervisor s = steered({"steer", "settled"});
        s.queued("a", kStart + 2);
        s.takeQueue("+", kStart + 2);
        s.queued("b", kStart + 3);
        s.takeQueue("+", kStart + 3);
        s.message(driver::Queue{1, {1, 2}, {}}, kStart + 4);
        s.message(Settled{1, false}, kStart + 5);
        Output o = s.message(doneOf(1), kStart + 6);
        CHECK(sends(o, 2, "a") && s.state().waiting == std::vector<std::string>{"b"});
        s.queued("c", kStart + 7);
        o = s.takeQueue("+", kStart + 8);
        CHECK(written(o) == std::vector<ServerMessage>{driver::Stop{2}} && s.phase() == Phase::Stopping && s.joining());
        s.message(Settled{2, true}, kStart + 9);
        o = s.message(doneOf(2, Outcome::Stopped), kStart + 10);
        CHECK(sends(o, 3, "b") && s.queue() == std::vector<std::string>{"c"});
        s.message(Settled{3, false}, kStart + 11);
        o = s.message(doneOf(3), kStart + 12);
        CHECK(sends(o, 4, "c") && s.queue().empty());
    }
}

bool noticeHas(const Output& o, const std::string& part) {
    return std::any_of(o.effects.begin(), o.effects.end(), [&](const Effect& e) {
        return (e.what == What::Notice || e.what == What::Cut) && contains(e.text, part);
    });
}

// One refusal: the message ends the driver, with a notice that names what broke the protocol.
void refusesSteering(Supervisor s, const DriverMessage& m, const std::string& part) {
    const Output o = s.message(m, kStart + 50);
    CHECK(ended(s, o));
    CHECK(noticeHas(o, part));
    if (!noticeHas(o, part)) {
        for (const Effect& e : o.effects) {
            std::fprintf(stderr, "  effect: %s\n", e.text.c_str());
        }
    }
}

void testSteering() {
    // Same bytes, different intent: steer now, return untouched at done, and write each in the same order.
    {
        const std::string literal = "/goal clear";
        Supervisor s = steered();
        CHECK((written(s.steer(literal, kStart + 2)) == std::vector<ServerMessage>{driver::Steer{1, 1, literal, false, true}}));
        CHECK((written(s.steer(literal, kStart + 3, true)) ==
            std::vector<ServerMessage>{driver::Steer{1, 2, literal, true, true}}));
        s.message(Settled{1, false}, kStart + 4);
        CHECK(sends(s.message(doneOf(1), kStart + 5), 2, literal));
        CHECK((s.state().waitingGoals == std::vector<std::uint64_t>{0}));
        s.message(Settled{2, false}, kStart + 6);
        CHECK((written(s.message(doneOf(2), kStart + 7)) ==
            std::vector<ServerMessage>{Send{3, literal, false, true}}));
        CHECK(s.state().waitingGoals.empty());
    }
    // A server restart with a native goal queued behind ordinary text, and a stopped first prompt.
    {
        Supervisor s = make();
        s.prompt("/goal clear", kStart, true, true);
        s.prompt("/goal clear", kStart + 1, false);
        s.prompt("/goal clear", kStart + 2, true, true);
        s.stop(kStart + 3);
        auto stopped = s.state();
        stopped.driverLive = false;     // its driver's end was seen: nothing of its work is owed here
        auto resumed = make(stopped);
        CHECK(sends(resumed.message(Hello{1, "h"}, kStart + 4), 1, "/goal clear"));
        CHECK((written(resumed.message(doneOf(1), kStart + 5)) ==
            std::vector<ServerMessage>{Send{2, "/goal clear", false, true}}));
    }
    // A native call has no model prompt. Retain the restart notice and summary for the next literal send.
    {
        auto c = config();
        c.summarize = [](const std::string&) { return std::string("SUMMARY "); };
        sync::DriverState old;
        old.waiting = {"/goal clear", "next"};
        old.waitingGoals = {0};
        old.summary = true;
        Output initial;
        Supervisor s(c, old, kStart, &initial);
        s.noteEndedWork({"worker 42"});
        auto native = written(s.message(Hello{1, "h"}, kStart + 1));
        CHECK((native == std::vector<ServerMessage>{Send{1, "/goal clear", false, true}}));
        auto literal = written(s.message(doneOf(1), kStart + 2));
        CHECK(literal.size() == 1 && std::holds_alternative<Send>(literal.front()));
        if (literal.size() == 1 && std::holds_alternative<Send>(literal.front())) {
            const auto& next = std::get<Send>(literal.front());
            CHECK(!next.goalCommand && contains(next.prompt, "worker 42") && next.prompt.ends_with("SUMMARY next"));
        }
        // Kept until the driver confirms the turn that carried it, then gone (models/EndedWork.tla Confirm).
        CHECK(!s.state().summary && !s.endedWork().empty() && s.state().endedWorkTurn == 2);
        s.message(doneOf(2), kStart + 3);
        CHECK(s.endedWork().empty() && s.state().endedWorkTurn == 0 && s.state().endedWorkId == 0);
    }
    // Wakes, bus prompts and server reminders cannot become native operations by copying the command.
    {
        Supervisor s = steered();
        CHECK((written(s.bus("/goal clear", kStart + 2)) == std::vector<ServerMessage>{driver::Steer{1, 1, "/goal clear"}}));
        s.message(driver::Queue{1, {1}, {}}, kStart + 3);
        s.message(driver::Queue{1, {}, {}}, kStart + 4);
        s.message(Settled{1, false}, kStart + 5);
        s.message(doneOf(1), kStart + 6);
        CHECK((written(s.message(Wake{"/goal clear"}, kStart + 7)) ==
            std::vector<ServerMessage>{Send{2, "/goal clear", true}}));
    }
    // Into the open turn, each kind once, with ids from 1; shown as the person's entries of the turn.
    {
        Supervisor s = steered();
        CHECK(s.driverSteers() && s.driverFollowsUp() && s.driverSettles());
        Output o = s.steer("go left", kStart + 2);
        CHECK((written(o) == std::vector<ServerMessage>{driver::Steer{1, 1, "go left", false, true}}));
        CHECK(whats(o) == std::vector<What>{What::Prompt} && o.effects[0].turn == 1 && !o.durable);
        o = s.followUp("then run the tests", kStart + 3);
        CHECK((written(o) == std::vector<ServerMessage>{FollowUp{1, 2, "then run the tests"}}));
        CHECK(s.written().size() == 2 && s.state().waiting.empty());
        // The driver's whole queue on each change; an id that leaves it was taken in.
        o = s.message(driver::Queue{1, {1}, {2}}, kStart + 4);
        CHECK(o.commands.empty() && (s.reported() == driver::Queue{1, {1}, {2}}));
        CHECK(!s.taken(1) && !s.taken(2));
        // Each one the harness has not taken in is held, with how long ago it was written (nexus_bus_status pending).
        CHECK((s.held(kStart + 4) == std::vector<std::pair<std::string, std::optional<Millis>>>{
            {"go left", 2}, {"then run the tests", 1}}));
        s.message(driver::Queue{1, {}, {2}}, kStart + 5);
        CHECK(s.taken(1) && !s.taken(2));
        CHECK((s.held(kStart + 65000) == std::vector<std::pair<std::string, std::optional<Millis>>>{
            {"then run the tests", 65000 - 3}}));
        s.message(driver::Queue{1, {}, {}}, kStart + 6);
        CHECK(s.taken(2));
        o = s.message(Settled{1, false}, kStart + 7);
        CHECK(s.settledTurn() && o.commands.empty() && s.phase() == Phase::Working);
        // Settled: nothing more goes into the turn; a message now waits for the next, and the next send waits for
        // the done (sequence rule 3).
        o = s.steer("late", kStart + 8);
        CHECK(written(o).empty() && s.state().waiting == std::vector<std::string>{"late"});
        o = s.message(doneOf(1), kStart + 9);
        CHECK(sends(o, 2, "late"));
        CHECK(s.written().empty() && !s.settledTurn() && s.reported().steer.empty() && s.everReported().empty());
        // The ids go on across turns: never reused while the server runs.
        o = s.steer("again", kStart + 10);
        CHECK((written(o) == std::vector<ServerMessage>{driver::Steer{2, 3, "again", false, true}}));
    }
    // What the driver never took in waits again at the done, first, in the order written: a steer still in its queue
    // when a stop settled the turn, and a follow-up that crossed the turn's end and was never queued.
    {
        Supervisor s = steered();
        s.steer("a", kStart + 2);
        s.followUp("b", kStart + 3);
        s.message(driver::Queue{1, {1}, {}}, kStart + 4);
        Output o = s.stop(kStart + 5);
        CHECK((written(o) == std::vector<ServerMessage>{Stop{1}}));
        o = s.steer("while stopping", kStart + 6);     // the turn is stopping: it waits, behind nothing yet
        CHECK(written(o).empty() && !noticeHas(o, "") && s.state().waiting == std::vector<std::string>{"while stopping"});
        s.message(Settled{1, true}, kStart + 7);
        o = s.message(doneOf(1, Outcome::Stopped), kStart + 8);
        CHECK(!noticeHas(o, "not taken in"));
        CHECK(sends(o, 2, "a"));
        CHECK((s.state().waiting == std::vector<std::string>{"b", "while stopping"}));
        CHECK(o.durable);
    }
    // A driver that names neither kind is never written one: the message waits as the next prompt, a steer with a
    // notice that says why. A steer-only driver gets steers and no follow-ups; an unknown feature is skipped.
    {
        Supervisor s = steered({});
        CHECK(!s.driverSteers() && !s.driverFollowsUp() && !s.driverSettles());
        Output o = s.steer("x", kStart + 2);
        CHECK(written(o).empty() && noticeHas(o, "names no \"steer\""));
        // Logged, never shown: it goes at the next turn (AGENTS.md). Red with logOnly dropped in Supervisor::write.
        CHECK(std::none_of(o.effects.begin(), o.effects.end(), [](const Effect& e) {
            return contains(e.text, "names no \"steer\"") && shownInTranscript(e);
        }));
        CHECK(s.state().waiting == std::vector<std::string>{"x"});
        o = s.followUp("y", kStart + 3);
        CHECK(written(o).empty() && (s.state().waiting == std::vector<std::string>{"x", "y"}));
        o = s.message(doneOf(1), kStart + 4);
        CHECK(sends(o, 2, "x"));
    }
    {
        Supervisor s = steered({"steer", "settled", "a-feature-from-the-future"});
        CHECK(written(s.followUp("f", kStart + 2)).empty());
        CHECK(written(s.steer("s", kStart + 3)).size() == 1);
    }
    // With no turn open a steer is a prompt: it opens the next turn.
    {
        Supervisor s = steered();
        s.message(Settled{1, false}, kStart + 2);
        s.message(doneOf(1), kStart + 3);
        CHECK(sends(s.steer("next", kStart + 4), 2, "next"));
    }
    // A hello that names steer or follow-up without settled: ended, with the cause and the fix.
    {
        Supervisor s = make();
        s.prompt("hi", kStart);
        const Output o = s.message(Hello{1, "h", {"steer"}}, kStart + 1);
        CHECK(ended(s, o) && noticeHas(o, "without \"settled\"") && noticeHas(o, "Fix the driver"));
        CHECK(!s.driverSteers());
    }
    {
        Supervisor s = make();
        s.prompt("hi", kStart);
        CHECK(ended(s, s.message(Hello{1, "h", {"follow-up"}}, kStart + 1)));
    }
    // Every steering line that breaks the protocol ends the driver, and the open turn is cut.
    refusesSteering(steered({}), driver::Queue{1, {}, {}}, "named neither steer nor follow-up");
    refusesSteering(steered(), driver::Queue{2, {}, {}}, "queue for turn 2 while turn 1 is open");
    refusesSteering(steered(), driver::Queue{1, {7}, {}}, "reported steer 7, which the server did not write");
    {
        Supervisor s = steered();
        s.steer("a", kStart + 2);
        refusesSteering(s, driver::Queue{1, {}, {1}}, "reported follow-up 1, which the server did not write");
    }
    {
        Supervisor s = steered();
        s.steer("a", kStart + 2);
        s.message(driver::Queue{1, {1}, {}}, kStart + 3);
        s.message(driver::Queue{1, {}, {}}, kStart + 4);
        refusesSteering(s, driver::Queue{1, {1}, {}}, "again after its harness took it in");
    }
    refusesSteering(steered({}), Settled{1, false}, "did not name settled");
    refusesSteering(steered(), Settled{3, false}, "settled for turn 3 while turn 1 is open");
    refusesSteering(steered(), doneOf(1), "done for turn 1 before its settled");
    {
        Supervisor s = steered();
        s.message(Settled{1, false}, kStart + 2);
        refusesSteering(s, Settled{1, false}, "a second settled");
    }
    {
        Supervisor s = steered();
        s.message(Settled{1, false}, kStart + 2);
        refusesSteering(s, driver::Queue{1, {}, {}}, "after its settled");
    }
    {
        Supervisor s = steered();
        s.message(Settled{1, false}, kStart + 2);
        refusesSteering(s, Text{1, "more"}, "wrote text for turn 1 after its settled");
    }
    {
        Supervisor s = steered();
        s.message(Settled{1, false}, kStart + 2);
        refusesSteering(s, driver::Error{"c", "f", 1, ErrorCode::Harness}, "wrote error for turn 1 after its settled");
    }
    // A driver that exits: what it never took in is cut with the turn, with a notice, and never written again.
    {
        Supervisor s = steered();
        s.steer("a", kStart + 2);
        s.followUp("b", kStart + 3);
        s.message(driver::Queue{1, {1}, {2}}, kStart + 4);
        s.message(driver::Queue{1, {}, {2}}, kStart + 5);   // a taken in; b still queued
        const Output o = s.exited("exited with status 1", kStart + 6);
        CHECK(noticeHas(o, "1 message written into the turn may not have reached ada"));
        CHECK(s.written().empty() && s.state().waiting.empty() && s.state().openTurn == 0);
        CHECK(written(o).empty());
    }
    // A long turn takes any number of messages: what bounds it is how many the harness has not taken in yet, never how
    // many were written into it. Each goes in as the person's entry, with no notice.
    {
        Supervisor s = steered();
        std::vector<std::uint64_t> ids;
        for (std::uint64_t i = 1; i <= driver::kMaxQueued; ++i) {
            CHECK(written(s.steer("s" + std::to_string(i), kStart + 3)).size() == 1);
            ids.push_back(i);
        }
        s.message(driver::Queue{1, ids, {}}, kStart + 4);
        s.message(driver::Queue{1, {}, {}}, kStart + 5);    // the harness took every one in
        for (std::uint64_t i = 1; i <= 3; ++i) {
            const Output o = s.steer("bus " + std::to_string(i), kStart + 6);
            CHECK(written(o).size() == 1 && whats(o) == std::vector<What>{What::Prompt});
        }
        CHECK(s.state().waiting.empty());
    }
    // No limit on what waits counts what was written into the turn: a steer always goes in while fewer than kMaxQueued
    // the harness has not taken in, and past that it waits for the next turn, silently; at the done what the driver
    // never took in goes first, in the order written, then what waited. Nothing is refused or dropped.
    {
        Supervisor s = steered();
        CHECK(written(s.prompt("p1", kStart + 2)).empty());
        for (std::uint64_t i = 1; i <= driver::kMaxQueued; ++i) {
            CHECK(written(s.steer("s" + std::to_string(i), kStart + 3)).size() == 1);
        }
        Output o = s.steer("past", kStart + 4);
        CHECK(written(o).empty() && !noticeHas(o, "waits for the next turn"));
        CHECK(s.written().size() == driver::kMaxQueued &&
              (s.state().waiting == std::vector<std::string>{"p1", "past"}));
        o = s.followUp("after", kStart + 5);
        CHECK(written(o).empty() && s.state().waiting.size() == 3);
        s.stop(kStart + 6);
        s.message(Settled{1, true}, kStart + 7);
        o = s.message(doneOf(1, Outcome::Stopped), kStart + 8);
        CHECK(sends(o, 2, "s1"));
        std::vector<std::string> want;
        for (std::uint64_t i = 2; i <= driver::kMaxQueued; ++i) {
            want.push_back("s" + std::to_string(i));
        }
        want.insert(want.end(), {"p1", "past", "after"});
        CHECK(s.state().waiting == want);
    }
    // A driver that names nothing keeps working as before: done closes the turn with no settled.
    {
        Supervisor s = steered({});
        CHECK(written(s.prompt("two", kStart + 2)).empty());
        const Output o = s.message(doneOf(1), kStart + 3);
        CHECK(sends(o, 2, "two"));
    }
}

const Group kGroups[] = {
    {"start", testStart},
    {"turns", testTurns},
    {"waiting", testWaiting},
    {"waiting_unbounded", testWaitingUnbounded},
    {"protocol", testProtocol},
    {"deadlines", testDeadlines},
    {"text", testText},
    {"failed_starts", testFailedStarts},
    {"credential", testCredentialAndErrors},
    {"stop", testStop},
    {"stop_hammered", testStopHammered},
    {"bus_send", testBusSend},
    {"ai_removed", testAIRemoved},
    {"hub_ai_removed", testHubAIRemoved},
    {"queue", testQueue},
    {"take_queue", testTakeQueue},
    {"take_queue_keeps_agents", testTakeQueueKeepsAgents},
    {"steer_place", testSteerPlace},
    {"peer_talk", testPeerTalk},
    {"shutdown", testShutdown},
    {"restart", testRestart},
    {"interrupted", testInterrupted},
    {"recover", testRecover},
    {"recover_says_why", testRecoverSaysWhy},
    {"recover_limits", testRecoverLimitsAdopted},
    {"recover_ending_restart", testRecoverThenRestart},
    {"system_prompts", testSystemPrompts},
    {"server_stops", testServerStops},
    {"recover_restart", testRecoverAcrossRestart},
    {"throttle_not_recovered", testThrottleNotRecovered},
    {"account_verification_not_recovered", testAccountVerificationNotRecovered},
    {"throttle_held", testThrottleHeld},
    {"continuation", testContinuation},
    {"out_of_credits", testOutOfCredits},
    {"credits_held", testCreditsHeld},
    {"credits_progressed_by_call", testCreditsProgressedByCall},
    {"credits_at_start", testCreditsAtStart},
    {"credits_reset_wake", testCreditsResetAutoWake},
    {"unreachable", testUnreachable},
    {"fable_only_limit", testFableOnlyLimit},
    {"credits_kept", testCreditsKept},
    {"credits_switch", testCreditsSwitch},
    {"account_switched", testAccountSwitched},
    {"credits_cursor", testCreditsCursor},
    {"stop_drops_wakes", testStopDropsWakes},
    {"person_prompt_while_stopped", testPersonPromptWhileStopped},
    {"stop_gives_back_the_persons_only", testStopGivesBackThePersonsOnly},
    {"blank_slate_drops_given_back_steers", testBlankSlateDropsGivenBackSteers},
    {"blank_slate_keeps_peer_messages_whole", testBlankSlateKeepsPeerMessagesWhole},
    {"person_leads_after_stop", testPersonLeadsAfterStop},
    {"blank_slate_ends_the_harness", testBlankSlateEndsTheHarness},
    {"blank_slate_clears_the_goal", testBlankSlateClearsTheGoal},
    {"person_prompt_while_stopped_with_goal_clear", testPersonPromptWhileStoppedWithGoalClear},
    {"settings", testSettings},
    {"account", testAccount},
    {"place", testPlace},
    {"limit", testLimit},
    {"activity", testActivity},
    {"holds_work", testHoldsWork},
    {"wake", testWake},
    {"busy", testBusy},
    {"compaction", testCompaction},
    {"stale_build", testStaleBuild},
    {"stale_kept", testStaleKept},
    {"signin", testSignIn},
    {"admin_start", testAdminStart},
    {"person_restart", testPersonRestart},
    {"steering", testSteering},
    {"bus_backlog", testBusBacklog},
    {"coming_back", testComingBack},
    {"flush_open", [] {
        Config cfg = config();
        cfg.maxEntryBytes = 4096;
        Output out;
        Supervisor s(cfg, sync::DriverState{}, kStart, &out);
        out = s.prompt("hi", kStart);
        CHECK(!out.commands.empty());
        out = s.message(driver::Hello{1, "h"}, kStart + 10);
        (void)out;
        out = s.message(driver::Text{1, "First streamed block."}, kStart + 20);
        CHECK(s.gathering() && s.gathered() == "First streamed block.");
        out = s.flushOpen(kStart + 30);
        CHECK(!s.gathering() && s.continuing() && s.state().openTurn == 1);
        CHECK(out.effects.size() == 1 && out.effects[0].what == Effect::What::Reply &&
              out.effects[0].text == "First streamed block." && !out.effects[0].continues);
        out = s.message(driver::Text{1, " Second streamed block."}, kStart + 40);
        CHECK(s.gathering() && s.continuing());
        out = s.flushOpen(kStart + 50);
        CHECK(out.effects.size() == 1 && out.effects[0].what == Effect::What::Reply &&
              out.effects[0].continues);
    }},
    {"session_usage", [] {
        Supervisor s = working("hi");
        driver::SessionUsage su;
        su.contextUsed = 42000;
        su.contextWindow = 1000000;
        su.inputTokens = 1200;
        su.outputTokens = 300;
        su.cacheReadTokens = 500;
        su.cacheWriteTokens = 50;
        su.sessionCostUsd = 0.042;
        (void)s.message(su, kStart + 20);
        CHECK(s.sessionUsage().contextUsed == std::optional<std::uint64_t>(42000));
        CHECK(s.sessionUsage().contextWindow == std::optional<std::uint64_t>(1000000));
        CHECK(s.sessionUsage().hasTokens && s.sessionUsage().inputTokens == 1200 &&
              s.sessionUsage().outputTokens == 300 && s.sessionUsage().cacheReadTokens == 500 &&
              s.sessionUsage().cacheWriteTokens == 50);
        CHECK(s.sessionUsage().costUsd && *s.sessionUsage().costUsd == 0.042);
        // Done::usage does not double-count tokens on a turn that already sent SessionUsage.
        driver::Done d1;
        d1.turn = 1;
        d1.usage = driver::Usage{999, 999, 0, 0};
        d1.sessionCostUsd = 0.05;
        (void)s.message(d1, kStart + 30);
        CHECK(s.sessionUsage().inputTokens == 1200);
        CHECK(s.sessionUsage().costUsd && *s.sessionUsage().costUsd == 0.05);
        // On a subsequent turn without SessionUsage, Done::usage accumulates cleanly.
        (void)s.prompt("next", kStart + 40);
        driver::Done d2;
        d2.turn = 2;
        d2.usage = driver::Usage{100, 25, 10, 0};
        (void)s.message(d2, kStart + 50);
        CHECK(s.sessionUsage().inputTokens == 1300 && s.sessionUsage().outputTokens == 325 &&
              s.sessionUsage().cacheReadTokens == 510);
        // Non-compact reset clears sessionUsage; compact preserves it.
        (void)s.resetContext(true, kStart + 60);
        CHECK(!s.sessionUsage().empty());
        (void)s.resetContext(false, kStart + 70);
        CHECK(s.sessionUsage().empty());
    }},
    {"whitespace_reply", [] {
        // Standalone whitespace-only completed block (!cut && !continuing_) emits no Reply effect.
        Supervisor s = working("ping");
        (void)s.message(driver::Text{1, " \t\n\r "}, kStart + 10);
        const Output endOnly = s.message(driver::TextEnd{1}, kStart + 11);
        CHECK(std::none_of(endOnly.effects.begin(), endOnly.effects.end(),
            [](const Effect& e) { return e.what == Effect::What::Reply; }));
        (void)s.message(driver::Text{1, "   "}, kStart + 12);
        const Output doneOnly = s.message(Done{1, Outcome::Ok, std::nullopt, std::nullopt}, kStart + 13);
        CHECK(std::none_of(doneOnly.effects.begin(), doneOnly.effects.end(),
            [](const Effect& e) { return e.what == Effect::What::Reply; }));

        // Cut / continuing chunks preserve inter-word whitespace verbatim ("hello" -> flushOpen(cut=true) -> " " -> "world").
        (void)s.prompt("say hello world", kStart + 20);
        (void)s.message(driver::Text{2, "hello"}, kStart + 21);
        const Output cut1 = s.flushOpen(kStart + 22);
        CHECK(cut1.effects.size() == 1 && cut1.effects[0].what == Effect::What::Reply &&
              cut1.effects[0].text == "hello" && !cut1.effects[0].continues);
        // Continuing whitespace-only piece followed by TextEnd is kept because continuing_ is true.
        (void)s.message(driver::Text{2, " "}, kStart + 23);
        const Output contSpace = s.message(driver::TextEnd{2}, kStart + 24);
        CHECK(contSpace.effects.size() == 1 && contSpace.effects[0].what == Effect::What::Reply &&
              contSpace.effects[0].text == " " && contSpace.effects[0].continues);
        // Cut on a leading space (" ") also preserves it and marks the next piece continuing.
        (void)s.message(driver::Text{2, " "}, kStart + 25);
        const Output cutSpace = s.flushOpen(kStart + 26);
        CHECK(cutSpace.effects.size() == 1 && cutSpace.effects[0].what == Effect::What::Reply &&
              cutSpace.effects[0].text == " " && !cutSpace.effects[0].continues);
        (void)s.message(driver::Text{2, "world"}, kStart + 27);
        const Output tail = s.message(Done{2, Outcome::Ok, std::nullopt, std::nullopt}, kStart + 28);
        const auto replyIt = std::find_if(tail.effects.begin(), tail.effects.end(),
            [](const Effect& e) { return e.what == Effect::What::Reply; });
        CHECK(replyIt != tail.effects.end() && replyIt->text == "world" && replyIt->continues);

        // Whitespace-only Text on an out-of-credits check turn does not clear OutOfCredits if UsageLimit follows,
        // whereas Done(Outcome::Ok) on a silent turn does clear OutOfCredits cleanly.
        (void)s.prompt("limit turn", kStart + 30);
        driver::Error lim{"Usage limit reached", "Wait", 3, ErrorCode::UsageLimit};
        lim.resetsAt = 2000;
        (void)s.message(lim, kStart + 31);
        (void)s.message(Done{3, Outcome::Error, std::nullopt, std::nullopt}, kStart + 32);
        (void)s.rotationExhausted();
        CHECK(s.credits().out);
        (void)s.prompt("check with stray space then limit", kStart + 40);
        (void)s.message(driver::Text{4, " \n "}, kStart + 41);
        CHECK(s.credits().out);
        driver::Error lim2{"Still out", "Wait", 4, ErrorCode::UsageLimit};
        lim2.resetsAt = 2000;
        (void)s.message(lim2, kStart + 42);
        (void)s.message(Done{4, Outcome::Error, std::nullopt, std::nullopt}, kStart + 43);
        (void)s.rotationExhausted();
        CHECK(s.credits().out);
        (void)s.prompt("silent ok turn clears credits", kStart + 50);
        (void)s.message(driver::Text{5, "   "}, kStart + 51);
        CHECK(s.credits().out);
        (void)s.message(Done{5, Outcome::Ok, std::nullopt, std::nullopt}, kStart + 52);
        CHECK(!s.credits().out);
    }},
};

} // namespace

int main(int argc, char** argv) {
    bool ran = false;
    for (const Group& g : kGroups) {
        if (argc > 1 && std::strcmp(argv[1], g.name) != 0) {
            continue;
        }
        g.run();
        ran = true;
    }
    if (!ran) {
        std::fprintf(stderr, "supervisor_test: no group %s\n", argc > 1 ? argv[1] : "");
        return 2;
    }
    if (failures != 0) {
        std::fprintf(stderr, "supervisor_test: %d check(s) failed\n", failures);
        return 1;
    }
    std::printf("supervisor_test: ok\n");
    return 0;
}
