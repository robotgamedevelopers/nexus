#include <algorithm>
#include "sync/hub.h"
#include "sync/codec.h"
#include "server/durable.h"
#include "store/fs.h"
#include "policy/host.h"
#include <cstdio>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

using namespace nexus;
namespace {
int failures = 0;
#define CHECK(c) do { if (!(c)) { std::fprintf(stderr, "%d: %s\n", __LINE__, #c); ++failures; } } while (0)
struct Store : sync::MemoryStore {
    bool reject = false;
    bool commit(sync::SessionId id, const std::vector<sync::SessionChange>& changes, const std::string& client,
                std::uint64_t num, std::string* why) override {
        return !reject && MemoryStore::commit(id, changes, client, num, why);
    }
};
struct Responder : sync::Responder {
    Store& store;
    int effects = 0;
    explicit Responder(Store& value) : store(value) {}
    sync::SessionInfo defaults(const std::string& ai) const override { return {ai, "test", {}, {}, {}}; }
    std::vector<sync::SessionChange> send(sync::SessionId, const std::string& text) override {
        return {{std::make_shared<const sync::SessionEntry>(sync::SessionEntry{EntryKind::Person, text, true}), {}}};
    }
    std::vector<sync::SessionChange> queue(sync::SessionId, const std::string& text) override { return {{nullptr, text}}; }
    std::vector<sync::SessionChange> stop(sync::SessionId) override { return {}; }
    void configured(sync::SessionId, const sync::SessionInfo&) override {}
    void sent(sync::SessionId id, bool committed) override {
        if (!committed) return;
        const auto* session = store.find(id);
        CHECK(!session->info.goal.empty() && session->info.goalNextMs > 0);
        CHECK(session->transcript.back()->text == session->info.goal);
        ++effects;
    }
};
// A driver per harness kind (docs/goals.md, "Per harness").
// `admit` false: the send is refused with a notice, as Drivers refuses one for an AI with no driver.
struct HarnessResponder : sync::Responder {
    bool admit = true;
    bool last = true;
    int goalCommands = 0;
    int queuedGoalCommands = 0;
    sync::SessionInfo defaults(const std::string& ai) const override { return {ai, "test", {}, {}, {}}; }
    std::vector<sync::SessionChange> send(sync::SessionId, const std::string& text) override {
        last = admit;
        std::vector<sync::SessionChange> out{{std::make_shared<const sync::SessionEntry>(
            sync::SessionEntry{EntryKind::Person, text, true}), {}}};
        if (!admit) out.push_back({std::make_shared<const sync::SessionEntry>(sync::SessionEntry{EntryKind::Notice,
            "No driver runs the AI test.", true}), {}});
        return out;
    }
    std::vector<sync::SessionChange> queue(sync::SessionId, const std::string& text) override { return {{nullptr, text}}; }
    std::vector<sync::SessionChange> stop(sync::SessionId) override { return {}; }
    void configured(sync::SessionId, const sync::SessionInfo&) override {}
    void sent(sync::SessionId, bool) override {}
    bool admitted() const override { return last; }
    std::vector<sync::SessionChange> sendGoal(sync::SessionId id, const std::string& text) override {
        ++goalCommands;
        return send(id, text);
    }
    std::vector<sync::SessionChange> queueGoal(sync::SessionId id, const std::string& text) override {
        ++queuedGoalCommands;
        return queue(id, text);
    }
    std::string nativeGoal(sync::SessionId, const sync::SessionInfo& info) const override {
        return info.harness == "claude" || info.harness == "codex" || info.harness == "grok" ? "/goal" : "";
    }
};
struct Fixture {
    Store store;
    std::unique_ptr<sync::Hub> hub;
    std::uint64_t now = 1000;
    Fixture(const std::string& harness = "claude") {
        sync::SessionInfo info{"test", harness, {}, {}, {}};
        CHECK(store.commit(1, {sync::infoChange(info)}, {}, 0, nullptr));
        restart();
    }
    HarnessResponder* harnesses = nullptr;     // set: the hub drives the session through it
    void restart() {
        hub = harnesses ? std::make_unique<sync::Hub>(store, sync::Limits{}, harnesses) : std::make_unique<sync::Hub>(store);
        hub->goalsWith([this] { return now; });
    }
    void drive(HarnessResponder& r) { harnesses = &r; restart(); }
    bool command(const std::string& text) {
        sync::Action a;
        a.kind = sync::ActionKind::Send; a.session = 1; a.text = text;
        std::string why;
        const bool ok = hub->apply(a, &why);
        if (!ok && !store.reject) std::fprintf(stderr, "%s\n", why.c_str());
        return ok;
    }
    const sync::SessionInfo& info() const { return store.find(1)->info; }
    std::string last() const { return store.find(1)->transcript.back()->text; }
    std::string lastPerson() const {
        std::string t;
        for (const auto& e : store.find(1)->transcript) if (e->kind == EntryKind::Person) t = e->text;
        return t;
    }
    std::size_t sends() const {
        std::size_t n = 0;
        for (const auto& e : store.find(1)->transcript) if (e->kind == EntryKind::Person) ++n;
        return n;
    }
};
void checks() {
    {
        HarnessResponder responder;
        Fixture queued("codex");
        queued.drive(responder);
        sync::Action action;
        action.kind = sync::ActionKind::Queue;
        action.session = 1;
        for (const auto* text : {"ordinary", "/goal queued objective", "/goal clear"}) {
            action.text = text;
            CHECK(queued.hub->apply(action));
        }
        CHECK(queued.info().goal.empty() && responder.goalCommands == 0 && responder.queuedGoalCommands == 2);
        CHECK((queued.store.find(1)->queue == std::vector<std::string>{"ordinary", "/goal queued objective", "/goal clear"}));
    }
    for (const auto* harness : {"claude", "codex", "antigravity", "grok", "muse"}) {
        Fixture f(harness);
        CHECK(f.command("/goal keep working"));
        CHECK(f.info().goal == "keep working" && f.info().goalNextMs == 301000 && f.sends() == 1);
        auto wire = f.hub->state().init_diff();
        sync::Sessions decoded; decoded.apply_string(wire);
        CHECK(decoded.find(1)->info.goal == "keep working" && decoded.find(1)->info.goalNextMs == 301000);
        f.now = 300999; CHECK(!f.hub->serveGoals() && f.sends() == 1);
        f.now = 301000; CHECK(f.hub->serveGoals() && f.sends() == 2);
        CHECK(!f.hub->serveGoals() && f.sends() == 2);
        f.now += 20 * sync::Hub::kGoalIntervalMs;
        f.restart(); CHECK(f.hub->serveGoals() && f.sends() == 3);
        CHECK(!f.hub->serveGoals());
        CHECK(f.command("/goal") && f.sends() == 3);
        CHECK(f.command("/goal /clear") && f.info().goal == "/clear" && f.sends() == 4);
        f.now += sync::Hub::kGoalIntervalMs;
        CHECK(f.hub->serveGoals() && f.sends() == 5); // literal text, never reparsed as a Nexus command
        CHECK(f.command("/goal off") && f.info().goal.empty() && f.info().goalNextMs == 0);
        f.now += sync::Hub::kGoalIntervalMs; CHECK(!f.hub->serveGoals() && f.sends() == 5);
        CHECK(f.command("/goal second goal") && f.sends() == 6);
        CHECK(f.command("/goal clear") && f.info().goal.empty() && f.info().goalNextMs == 0);
        f.restart(); f.now += sync::Hub::kGoalIntervalMs;
        CHECK(!f.hub->serveGoals() && f.sends() == 6);
    }
    Fixture f;
    CHECK(f.command("/goal original"));
    f.store.reject = true;
    CHECK(!f.command("/goal replacement"));
    CHECK(f.info().goal == "original" && f.sends() == 1);
    f.now = f.info().goalNextMs;
    f.hub->serveGoals(); CHECK(f.sends() == 1 && f.info().goalNextMs == f.now);
    f.store.reject = false;
    CHECK(f.hub->serveGoals() && f.sends() == 2);
    sync::DriverState waiting; waiting.waiting = {"original"};
    CHECK(f.store.commit(1, {{nullptr, {}, waiting}}, {}, 0, nullptr));
    f.now = f.info().goalNextMs;
    CHECK(f.hub->serveGoals() && f.sends() == 2 && f.info().goalNextMs == f.now + sync::Hub::kGoalIntervalMs);
    sync::Action create; create.kind = sync::ActionKind::Create; create.aiName = "test"; create.session = 1;
    CHECK(f.hub->apply(create) && f.store.find(2)->info.goal.empty());

    // Exercise the driver boundary: dispatch observes the durable goal and prompt together, and failed writes
    // dispatch nothing.
    Fixture driven;
    Responder responder(driven.store);
    driven.hub = std::make_unique<sync::Hub>(driven.store, sync::Limits{}, &responder);
    driven.hub->goalsWith([&] { return driven.now; });
    sync::Action set;
    set.kind = sync::ActionKind::Send; set.session = 1; set.text = "/goal durable work"; set.num = 1;
    CHECK(driven.hub->apply(set, nullptr, "client") && responder.effects == 1);
    driven.now = driven.info().goalNextMs;
    driven.store.reject = true;
    driven.hub->serveGoals();
    CHECK(responder.effects == 1 && driven.info().goalNextMs == driven.now);
    driven.store.reject = false;
    CHECK(driven.hub->serveGoals() && responder.effects == 2);
    driven.store.reject = true;
    CHECK(!driven.command("/goal off") && !driven.info().goal.empty());

    // The server log tells a goal's life (set, each reminder, stopped) by session and length, never its text: the log
    // showed nothing when a goal was set (2026-12-02). Plant: a logGoal call removed, or the text logged, and this goes red.
    {
        Fixture logged;
        std::vector<std::string> lines;
        logged.hub->goalsLogWith([&](const std::string& l) { lines.push_back(l); });
        CHECK(logged.command("/goal private words"));
        logged.now = logged.info().goalNextMs; CHECK(logged.hub->serveGoals());
        sync::DriverState held; held.waiting = {"private words"};
        CHECK(logged.store.commit(1, {{nullptr, {}, held}}, {}, 0, nullptr));
        logged.now = logged.info().goalNextMs; CHECK(logged.hub->serveGoals());
        CHECK(logged.command("/goal") && logged.command("/goal clear"));
        const std::vector<std::string> expected = {
            "session 1 (test): goal set, 13 bytes",
            "session 1 (test): goal reminder handed to its driver, 13 bytes",
            "session 1 (test): goal reminder passed over (the goal is already waiting), 13 bytes",
            "session 1 (test): goal stopped, 13 bytes"};
        CHECK(lines == expected);
        for (const auto& l : lines) CHECK(l.find("private") == std::string::npos);
    }

    // Per harness (Glenn, 2026-12-02: "Per-harness. Goals are supposed to use the native goal support, and only do it
    // via text, if the harness doesn't have goal"). Native first: the harness receives its own /goal, the goal shows only
    // once the harness says it holds it, and Nexus never repeats it.
    for (const auto* harness : {"claude", "codex", "grok"}) {
        HarnessResponder r;
        Fixture n(harness); n.drive(r);
        CHECK(n.command("/goal tests pass") && n.lastPerson() == "/goal tests pass" && n.sends() == 1);
        CHECK(n.info().goal.empty() && r.goalCommands == 1);
        CHECK(n.hub->goalReported(1, "set", "tests pass", ""));
        CHECK(n.info().goal == "tests pass" && n.info().goalNextMs == 0);
        n.now += 20 * sync::Hub::kGoalIntervalMs;
        CHECK(!n.hub->serveGoals() && n.sends() == 1);  // the harness keeps it going: no text reminders
        n.restart(); CHECK(!n.hub->serveGoals() && n.sends() == 1);
        CHECK(n.command("/goal") && n.sends() == 1 && n.last().find("tests pass") != std::string::npos);
        CHECK(n.command("/goal clear") && n.lastPerson() == "/goal clear" && n.sends() == 2 && r.goalCommands == 2);
        CHECK(n.info().goal == "tests pass");           // shown until the harness confirms the clear
        CHECK(n.hub->goalReported(1, "cleared", "", "") && n.info().goal.empty() && n.last() == "/goal clear");  // no "Goal stopped." line: the goal bar going away is the signal
        CHECK(!n.hub->goalReported(1, "cleared", "", ""));
        CHECK(n.command("/goal impossible") && n.hub->goalReported(1, "refused", "", "hooks are restricted"));
        CHECK(n.info().goal.empty() && n.last() == "/goal impossible");   // nothing written: the log has it
        // A goal the harness met and cleared by itself goes too.
        CHECK(n.command("/goal met") && n.hub->goalReported(1, "set", "met", "") && n.info().goal == "met");
        CHECK(n.hub->goalReported(1, "cleared", "", "") && n.info().goal.empty());
    }
    // A goal command the harness refused: the person sees nothing (Glenn, 2026-12-04: "remove arll these, log only.",
    // "I'm talking only about what i see."): the transcript is unchanged, the server log has the line, and the AI is
    // told at its next turn in the return summary, which no window draws. Red with the transcript write planted back
    // (the size check), with the log line removed, or with the owe() removed.
    {
        HarnessResponder r;
        Fixture q("claude"); q.drive(r);
        std::vector<std::string> lines;
        q.hub->quietLogWith([&](const std::string& l) { lines.push_back(l); });
        // A reply in it: a continuing conversation, so a return summary is due (a fresh one gets none).
        CHECK(q.store.commit(1, {{std::make_shared<const sync::SessionEntry>(
            sync::SessionEntry{EntryKind::AI, "earlier reply", false}), {}}}, {}, 0, nullptr));
        CHECK(q.command("/goal impossible"));
        const auto before = q.store.find(1)->transcript.size();
        CHECK(q.hub->goalReported(1, "refused", "", "hooks are restricted"));
        CHECK(q.store.find(1)->transcript.size() == before && q.last() == "/goal impossible" && q.info().goal.empty());
        CHECK((lines == std::vector<std::string>{
            "session 1 (test): goal command refused by the harness: hooks are restricted"}));
        CHECK(q.hub->returnSummary(1).find("Your harness did not take the goal command: hooks are restricted. No goal "
                                           "is set.") != std::string::npos);
    }
    // An upgraded Codex session used to receive text reminders. Retire the timer once,
    // including when the first native snapshot arrives before the server's maintenance tick. Its end is told in the
    // server log, never in the transcript (AGENTS.md): red with the old notice planted back.
    for (const bool snapshotFirst : {false, true}) {
        Fixture old("codex");
        CHECK(old.command("/goal verify the report") && old.sends() == 1 && old.info().goalNextMs);
        HarnessResponder native;
        old.drive(native);
        std::vector<std::string> goalLines;
        old.hub->goalsLogWith([&](const std::string& l) { goalLines.push_back(l); });
        const auto before = old.store.find(1)->transcript.size();
        if (snapshotFirst) {
            CHECK(old.hub->goalReported(1, "set", "confirmed goal", ""));
            CHECK(old.info().goal == "confirmed goal");
        } else {
            CHECK(old.hub->serveGoals() && old.info().goal.empty());
        }
        CHECK(old.info().goalNextMs == 0 && old.sends() == 1 && native.goalCommands == 0);
        CHECK(old.store.find(1)->transcript.size() == before);
        for (const auto& e : old.store.find(1)->transcript) CHECK(e->text.find("old text reminder") == std::string::npos);
        CHECK(!goalLines.empty() && goalLines.front() == "session 1 (test): goal old text reminder ended (Codex holds "
              "goals itself now: the person sets it with /goal), 17 bytes");
        old.restart();
        CHECK(!old.hub->serveGoals() && old.sends() == 1);
    }
    // Then the text: a harness with no native goal Nexus drives gets the literal text, every five minutes.
    {
        HarnessResponder r;
        Fixture t("text-only"); t.drive(r);
        CHECK(t.command("/goal tests pass") && t.lastPerson() == "tests pass" && t.sends() == 1);
        CHECK(t.info().goal == "tests pass" && t.info().goalNextMs == t.now + sync::Hub::kGoalIntervalMs);
        t.now = t.info().goalNextMs; CHECK(t.hub->serveGoals() && t.sends() == 2 && t.lastPerson() == "tests pass");
        CHECK(t.command("/goal clear") && t.info().goal.empty() && t.sends() == 2);
    }
    // The goal set on 2026-12-02 shown in gold while nothing held it: a goal whose delivery the driver refused is not
    // shown, and the server log says so; nothing of the server's own is written under the refusal (AGENTS.md). Red with
    // Hub::applyMessage's admitted() check removed, or with the old "The goal was not set" answer planted back.
    for (const auto* harness : {"codex", "claude", "grok"}) {
        HarnessResponder r; r.admit = false;
        Fixture d(harness); d.drive(r);
        std::vector<std::string> goalLines;
        d.hub->goalsLogWith([&](const std::string& l) { goalLines.push_back(l); });
        d.command("/goal dropped");
        CHECK(d.info().goal.empty() && d.info().goalNextMs == 0);
        CHECK(d.last() == "No driver runs the AI test.");
        for (const auto& e : d.store.find(1)->transcript) CHECK(e->text.find("goal was not set") == std::string::npos);
        CHECK(std::find_if(goalLines.begin(), goalLines.end(), [](const std::string& l) {
            return l.starts_with("session 1 (test): goal not set: it did not reach the AI's driver");
        }) != goalLines.end());
        d.now += sync::Hub::kGoalIntervalMs; CHECK(!d.hub->serveGoals());
        r.admit = true;
        CHECK(d.command("/goal delivered") && d.info().goal.empty());
    }

    store::MemFs fs;
    for (const bool compact : {false, true}) {
        const auto dir = compact ? "compact" : "journal";
        store::StoreOptions options; if (compact) options.compact_bytes = 1;
        {
            server::DurableStore disk; std::string why;
            CHECK(disk.open(fs, dir, &why, options));
            auto info = f.info(); info.goal = "persisted"; info.goalNextMs = 123456789;
            sync::DriverState state;
            state.waiting = {"/goal clear", "/goal clear"};
            state.waitingGoals = {1};
            state.queuedGoals = {0};
            state.openTurn = 5;
            state.goalTurn = true;
            CHECK(disk.commit(1, {sync::infoChange(info), {nullptr, "/goal clear"}, {nullptr, {}, state}}, {}, 0, &why));
        }
        {
            server::DurableStore disk; std::string why;
            CHECK(disk.open(fs, dir, &why));
            const auto& recovered = disk.find(1)->driver;
            CHECK((recovered.waiting == std::vector<std::string>{"/goal clear", "/goal clear"}));
            CHECK((recovered.queuedGoals == std::vector<std::uint64_t>{0}));
            CHECK((recovered.waitingGoals == std::vector<std::uint64_t>{1}) && recovered.goalTurn);
            CHECK(disk.find(1)->info.goal == "persisted" && disk.find(1)->info.goalNextMs == 123456789);
            auto info = disk.find(1)->info; info.goal.clear(); info.goalNextMs = 0;
            CHECK(disk.commit(1, {sync::infoChange(info)}, {}, 0, &why));
        }
        server::DurableStore disk; std::string why; CHECK(disk.open(fs, dir, &why));
        CHECK(disk.find(1)->info.goal.empty() && disk.find(1)->info.goalNextMs == 0);
    }
    policy::Host client("client"); policy::MessagePlan help; std::string why;
    const std::string text = "/help", ai = "test", model;
    CHECK(policy::messagePlan(client, {}, true, "Enter", {text, ai, model, 0, false}, help, why));
    CHECK(help.delivery == policy::Delivery::Help);
    const std::string all = client.decide({}, "app.help", "{}", why);
    CHECK(why.empty());
    for (const auto* word : {"/goal <text>", "/goal clear", "/account <email>", "/info", "Command+Escape", "Command+Delete",
                           "Shift+Enter", "PageUp", "Command+Shift+ArrowLeft", "Command+Enter"})
        CHECK(all.find(word) != std::string::npos);
}
void trace(const std::string& path, const std::string& fault) {
    HarnessResponder r;
    Fixture f("text-only");
    f.drive(r);
    std::ofstream out(path);
    out << "---- MODULE SessionGoalTraceData ----\nTrace == <<\n";
    bool first = true;
    std::string nativeHarness = "claude";
    auto step = [&](const std::string& event, std::uint64_t now, bool pending = false) {
        f.now = now;
        if (event == "set") f.command("/goal fixture");
        if (event == "off" && fault != "ignore_stop") f.command("/goal off");
        if (event == "restart") f.restart();
        if (event == "switch") {
            auto info = f.info(); info.harness = info.harness == "text-only" ? nativeHarness : "text-only";
            f.store.commit(1, {sync::infoChange(info)}, {}, 0, nullptr);
        }
        if (event == "ask") f.command("/goal fixture");
        if (event == "drop") { r.admit = false; f.command("/goal fixture"); r.admit = true; }
        // The faults put a goal on show the AI does not have: a native goal before the harness took it, a text goal
        // whose delivery was refused.
        if ((event == "ask" && fault == "trust") || (event == "drop" && fault == "drop")) {
            auto info = f.info(); info.goal = "fixture"; info.goalNextMs = event == "ask" ? 0 : now + sync::Hub::kGoalIntervalMs;
            f.store.commit(1, {sync::infoChange(info)}, {}, 0, nullptr);
        }
        if (event == "held") f.hub->goalReported(1, "set", "fixture", "");
        if (event == "cleared") { f.command("/goal clear"); f.hub->goalReported(1, "cleared", "", ""); }
        if (event == "refused") f.hub->goalReported(1, "refused", "", "no hooks");
        if (event == "tick") {
            sync::DriverState driver;
            if (pending && fault != "pending") driver.waiting = {"fixture"};
            f.store.commit(1, {{nullptr, {}, driver}}, {}, 0, nullptr);
            if (fault == "early") ++f.now;
            f.hub->serveGoals();
        }
        out << (first ? "" : ",\n") << "[event |-> \"" << event << "\", now |-> " << now
            << ", pending |-> " << (pending ? "TRUE" : "FALSE") << ", active |-> " << (f.info().goal.empty() ? "FALSE" : "TRUE")
            << ", due |-> " << f.info().goalNextMs << ", sends |-> " << f.sends()
            << ", native |-> " << (r.nativeGoal(1, f.info()).empty() ? "FALSE" : "TRUE") << "]";
        first = false;
    };
    step("init", 1000); step("set", 1000); step("tick", 300999); step("tick", 301000);
    step("tick", 301000); step("restart", 900000); step("tick", 900000); step("tick", 1200000, true);
    step("set", 1200001); step("off", 1200002); step("tick", 1800000); step("restart", 2400000);
    step("tick", 2400000); step("set", 2400000); step("tick", 9000000);
    step("off", 9000001); step("drop", 9000002); step("tick", 9600000); step("switch", 9600001);
    step("ask", 9600002); step("tick", 9900003); step("held", 9900004); step("tick", 12000000);
    step("restart", 12000001); step("tick", 12000002); step("cleared", 12000003); step("ask", 12000004);
    step("refused", 12000005); step("tick", 15000000); step("switch", 15000001); step("set", 15000002);
    step("off", 15000003);
    nativeHarness = "codex";
    step("switch", 15000004); step("ask", 15000005); step("held", 15000006);
    step("restart", 15000007); step("tick", 16000000); step("cleared", 16000001);
    out << "\n>>\n====\n";
    CHECK(bool(out));
}
}
int main(int argc, char** argv) {
    // --state FILE [GOAL [QUEUED]]: a state with an active goal (with GOAL, after a dozen prompts, and a queued prompt), for the window's screenshots of the
    // goal (docs/goals.md).
    if (argc >= 3 && argc <= 5 && std::string(argv[1]) == "--state") {
        Fixture f;
        f.command("/goal " + std::string(argc >= 4 ? argv[3] : "Keep improving the client and verify each change."));
        if (argc >= 4) for (int i = 0; i < 12; ++i) f.command("Reply " + std::to_string(i) + ": the work goes on, line after line of it.");
        if (argc == 5) {
            sync::Action a;
            a.kind = sync::ActionKind::Queue; a.session = 1; a.text = argv[4];
            CHECK(f.hub->apply(a, nullptr));
        }
        std::ofstream out(argv[2], std::ios::binary); out << sync::stateFile(f.hub->state());
    } else if (argc == 3) trace(argv[2], argv[1]); else checks();
    return failures ? 1 : 0;
}
