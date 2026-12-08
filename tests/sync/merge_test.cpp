// Unit tests of /merge (docs/merge.md): its pure part (src/sync/merge.h: the interleave and its attribution, the trim
// from the oldest end, the choice of the highest model and effort and its refusal, the opening's words, lowercase
// names, the state machine) and the hub's part (src/sync/hub_merge.cpp: a merge that waits for a live turn, runs one
// summary pass, opens the merged session, and one that fails and loads its sessions back). Logic only: no clock (time
// is an argument, the hub's clock a test value), no process, no socket; the store is in memory and the AI is the
// test's own responder.

#include <cstdint>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

#include "accounts/registry.h"
#include "sync/actions.h"
#include "sync/client.h"
#include "sync/hub.h"
#include "sync/merge.h"
#include "sync/sessions.h"
#include "sync/tab_sessions.h"

namespace {

using namespace nexus;
using namespace nexus::sync;

int failures = 0;

#define CHECK(cond)                                                                       \
    do {                                                                                  \
        if (!(cond)) {                                                                    \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                                   \
        }                                                                                 \
    } while (0)

constexpr std::uint64_t kT0 = 1796762460000ull;   // 2026-12-08 20:41:00Z, a made-up time, in ms
constexpr std::uint64_t kMinute = 60'000;

EntryRef make(EntryKind kind, std::string text, bool closed = true) {
    return std::make_shared<const SessionEntry>(SessionEntry{kind, std::move(text), closed});
}

// ---- the pure part ----

// Every session's entries in one order by time, each line attributed <ai>.<id>; a session's own order stands, and an
// entry with no time takes the time of the one above it.
void interleave_orders_by_time_and_attributes() {
    merge::Stream a{"rowan.112", {make(EntryKind::Person, "a1"), make(EntryKind::AI, "a2"), make(EntryKind::Tool, "a3")},
                    {kT0, kT0 + 2 * kMinute, 0}, {}};
    merge::Stream b{"rowan.113", {make(EntryKind::Person, "b1"), make(EntryKind::AI, "b2")},
                    {kT0 + kMinute, kT0 + 3 * kMinute}, {"queued b"}};
    const auto lines = merge::interleave({a, b});
    std::vector<std::string> got;
    for (const auto& l : lines) got.push_back(l.label + ":" + l.text);
    CHECK((got == std::vector<std::string>{"rowan.112:a1", "rowan.113:b1", "rowan.112:a2", "rowan.112:a3",
                                           "rowan.113:b2", "rowan.113:queued b"}));
    CHECK(lines[3].ms == kT0 + 2 * kMinute);    // a3 had no time: a2's
    CHECK(lines.back().queued);
    CHECK(merge::render(lines[0]) == "[rowan.112 20:41Z] person: a1\n");
    CHECK(merge::render(lines[2]) == "[rowan.112 20:43Z] ai: a2\n");
    CHECK(merge::render(lines.back()) == "[rowan.113 20:44Z] person (queued, never sent): queued b\n");
    // A time set back (a clock change) never reorders a session's own entries.
    merge::Stream c{"rowan.7", {make(EntryKind::Person, "c1"), make(EntryKind::AI, "c2")}, {kT0 + kMinute, kT0}, {}};
    const auto back = merge::interleave({c});
    CHECK(back.size() == 2 && back[0].text == "c1" && back[1].text == "c2");
    // Open (growing) and empty entries are left out; no time at all reads --:--Z.
    merge::Stream d{"rowan.9", {make(EntryKind::AI, "open", false), make(EntryKind::AI, ""), make(EntryKind::Notice, "n")},
                    {}, {}};
    const auto none = merge::interleave({d});
    CHECK(none.size() == 1 && merge::render(none[0]) == "[rowan.9 --:--Z] nexus: n\n");
    // A line's later lines are indented.
    CHECK(merge::render(merge::Line{"x.1", kT0, EntryKind::AI, "one\ntwo", false}) == "[x.1 20:41Z] ai: one\n  two\n");
    CHECK(merge::label("rowan", 112) == "rowan.112" && merge::labelled("rowan", "rowan.112") == 112 &&
          merge::labelled("rowan", "other.112") == 0 && merge::labelled("rowan", "rowan.x") == 0);
}

// Too big for the pass: cut from the oldest end of the one stream, old tool output first, the newest line kept.
void within_trims_from_the_oldest_end() {
    std::vector<merge::Line> lines;
    for (int i = 0; i < 40; ++i)
        lines.push_back({i % 2 ? "r.1" : "r.2", kT0 + std::uint64_t(i) * kMinute, i % 4 == 0 ? EntryKind::Tool : EntryKind::AI,
                         "line " + std::to_string(i) + std::string(80, 'x'), false});
    std::size_t left = 99;
    const std::string whole = merge::within(lines, 1 << 20, &left);
    CHECK(left == 0 && whole.find("line 0x") != std::string::npos && whole.find("left out") == std::string::npos);
    CHECK(whole.find("--- 2026-12-08 (UTC) ---\n") == 0);
    const std::string cut = merge::within(lines, 2000, &left);
    CHECK(cut.size() <= 2000);
    CHECK(left > 0);
    CHECK(cut.find("line 39x") != std::string::npos);        // the newest stays
    CHECK(cut.find("line 0x") == std::string::npos);         // the oldest went
    CHECK(cut.find("oldest line") != std::string::npos);
    // Old tool output goes before old text: with room for most, the oldest AI line outlives the oldest tool lines.
    const std::string some = merge::within(lines, whole.size() - 300, &left);
    CHECK(left > 0 && some.find("line 0x") == std::string::npos && some.find("line 1x") != std::string::npos);
    // A newest line alone past the budget keeps its newest part.
    const std::string one = merge::within({{"r.1", kT0, EntryKind::AI, std::string(5000, 'a') + "END", false}}, 1000, &left);
    CHECK(one.size() <= 1000 && one.find("END") != std::string::npos);
}

// The highest model and the highest effort, each on its own, from a ranking kept as data; refused, with words that
// say how to fix it, when the harness has no ranking or a session's model or effort is not in it.
void highest_setting_and_its_refusal() {
    const merge::Ranking claude{{"*haiku*", "*sonnet*", "*opus*", "*fable*"}, {"low", "medium", "high", "xhigh", "max"}};
    auto c = merge::highest("claude", claude, {{"r.1", "sonnet", "max"}, {"r.2", "claude-opus-5-5", "low"},
                                               {"r.3", "", ""}});
    CHECK(c.ok && c.model == "claude-opus-5-5" && c.effort == "max");
    c = merge::highest("claude", claude, {{"r.1", "", ""}, {"r.2", "default", ""}});
    CHECK(c.ok && c.model.empty() && c.effort.empty());          // the harness's default, as they ran
    c = merge::highest("claude", claude, {{"r.1", "fable", "high"}, {"r.2", "opus", "xhigh"}});
    CHECK(c.ok && c.model == "fable" && c.effort == "xhigh");
    c = merge::highest("muse", std::nullopt, {{"r.1", "muse-spark-1.3", "max"}});
    CHECK(!c.ok && c.why.find("no ranking for muse") != std::string::npos && c.why.find("\"merge\"") != std::string::npos);
    c = merge::highest("claude", claude, {{"r.1", "mystery-9", "high"}});
    CHECK(!c.ok && c.why.find("mystery-9") != std::string::npos && c.why.find("r.1") != std::string::npos);
    c = merge::highest("claude", claude, {{"r.1", "opus", "ultra"}});
    CHECK(!c.ok && c.why.find("ultra") != std::string::npos);
    // Codex's scale ends at xhigh; the most specific pattern wins, so a mini ranks below its full model.
    const merge::Ranking codex{{"gpt-*mini*", "gpt-5*-mini*", "gpt-5.5*-mini*", "gpt-*", "gpt-5*", "gpt-5.5*"},
                               {"minimal", "low", "medium", "high", "xhigh"}};
    CHECK(merge::modelRank(codex, "gpt-5.5-mini") < merge::modelRank(codex, "gpt-5.4"));
    CHECK(merge::modelRank(codex, "gpt-5.5-codex") > merge::modelRank(codex, "gpt-5.4"));
    c = merge::highest("codex", codex, {{"r.1", "gpt-5.5-mini", "xhigh"}, {"r.2", "gpt-5.4", "low"}});
    CHECK(c.ok && c.model == "gpt-5.4" && c.effort == "xhigh");
    // An effort the chosen model does not take falls to the highest it does, no higher.
    c = merge::highest("claude", claude, {{"r.1", "opus", "max"}},
                       [](const std::string&) { return std::vector<std::string>{"low", "medium", "high"}; });
    CHECK(c.ok && c.effort == "high");
    CHECK(merge::matches("*OPUS*", "claude-opus-5-5") && !merge::matches("gpt-5*", "gpt-4.1"));
}

// The opening, exactly as specified, the bubble's words, and lowercase names.
void opening_bubble_and_lowercase() {
    const std::string o = merge::opening("rowan", 120, {"rowan.112", "rowan.113"}, "## Work\nThe summary.\n");
    CHECK(o.starts_with("You are rowan.120. You have now merged into one session, from rowan.112, rowan.113.\n\n"
                        "## Work\nThe summary.\n\n[nexus: this session is named \"merged\""));
    const std::string carried = merge::opening("rowan", 120, {"rowan.112"}, "S", {"zsh (pid 1); to stop it: kill"});
    CHECK(carried.find("\n- zsh (pid 1); to stop it: kill") != std::string::npos);
    CHECK(merge::bubbleText({"rowan.112", "rowan.113"}) == "Merging rowan.112, rowan.113.");
    CHECK((merge::bubbleLabels("Merging rowan.112, rowan.113.") == std::vector<std::string>{"rowan.112", "rowan.113"}));
    CHECK(merge::bubbleLabels("Merging is fun.").empty() && merge::bubbleLabels("Context compacted.").empty());
    CHECK(merge::lowered("Inky Release PREP") == "inky release prep" && merge::lowered("ÉtÉ") == "ÉtÉ");
    const std::string p = merge::summaryPrompt("rowan", {"rowan.112"}, "[rowan.112 20:41Z] person: hi\n", 3);
    CHECK(p.find("by piece of work, never by session") != std::string::npos);
    CHECK(p.find("3 oldest lines were left out") != std::string::npos);
    CHECK(p.find("[rowan.112 20:41Z] person: hi\n--- end of the merged transcript ---\n") != std::string::npos);
}

// The state machine: nothing busy is archived, one pass once all are, a failure loads back what was archived.
void run_state_machine() {
    merge::Run run({1, 2, 3});
    bool busy2 = true;
    auto e = run.tick([&](SessionId id) { return id == 2 && busy2; });
    CHECK((e.archive == std::vector<SessionId>{1, 3}) && !e.summarize && run.phase() == merge::Phase::Waiting);
    e = run.tick([&](SessionId id) { return id == 2 && busy2; });
    CHECK(e.archive.empty() && !e.summarize);
    busy2 = false;
    e = run.tick([&](SessionId) { return false; });
    CHECK((e.archive == std::vector<SessionId>{2}) && e.summarize && run.phase() == merge::Phase::Compacting);
    CHECK(run.passes() == 1);
    CHECK(run.tick([](SessionId) { return false; }).archive.empty());   // no second pass
    e = run.summarized(false);
    CHECK(e.failed && (e.load == std::vector<SessionId>{1, 2, 3}) && run.phase() == merge::Phase::Failed);
    CHECK(run.archived().empty() && run.fail().load.empty());
    merge::Run done({4});
    CHECK(done.tick([](SessionId) { return false; }).summarize);
    CHECK(done.summarized(true).open && done.phase() == merge::Phase::Done && done.isArchived(4));
    CHECK(!done.fail().failed);                                          // done stays done
    merge::Run again({5, 6});
    (void)again.tick([](SessionId) { return false; });
    again.restarted();                                                   // a server restart mid-pass
    CHECK(again.phase() == merge::Phase::Waiting && again.passes() == 0);
    CHECK(again.tick([](SessionId) { return false; }).summarize && again.passes() == 1);
}

// The window's side: the send of /merge to the shown session and the id above which the tab awaits the merged one.
void window_sends_merge_and_awaits() {
    Sessions state;
    Action send;
    SessionId mark = 0;
    std::string why;
    CHECK(!mergeSessions(state, "rowan", 0, &send, &mark, &why) && !why.empty());
    CHECK(!mergeSessions(state, kPrimaryChat, 3, &send, &mark, &why));
    CHECK(mergeSessions(state, "rowan", 3, &send, &mark, &why));
    CHECK(send.kind == ActionKind::Send && send.session == 3 && send.text == "/merge" && mark == 3);
    CHECK(mergeSessions(state, "rowan", 3, &send, &mark, &why, "/close all") && send.text == "/close all");
}

// ---- the hub's part ----

// A responder that plays the AI: a send leaves its prompt waiting for a driver (the turn about to begin), recorded.
class Ai : public Responder {
public:
    SessionInfo defaults(const std::string& aiName) const override {
        return SessionInfo{aiName, "claude", "", "", ""};
    }
    std::vector<SessionChange> send(SessionId id, const std::string& prompt) override {
        sends.push_back({id, prompt});
        DriverState d;
        d.waiting.push_back(prompt);
        return {SessionChange{make(EntryKind::Person, prompt), {}}, SessionChange{nullptr, {}, d}};
    }
    std::vector<SessionChange> queue(SessionId, const std::string& prompt) override { return {SessionChange{nullptr, prompt}}; }
    std::vector<SessionChange> stop(SessionId) override { return {}; }
    void sent(SessionId, bool) override {}
    void configured(SessionId, const SessionInfo&) override {}
    std::vector<SparedJob> spareJobs(SessionId id) override {
        spared.push_back(id);
        if (id != jobIn) return {};
        return {{"zsh (pid 77, process group 77), a background program of ada." + std::to_string(id) + ", merged",
                 "kill -TERM -- -77"}};
    }
    void closed(SessionId id) override { closedIds.push_back(id); }
    std::vector<std::pair<SessionId, std::string>> sends;
    std::vector<SessionId> spared, closedIds;
    SessionId jobIn = 0;
};

// The turn of session `id` ends with `text` from the AI: its driver idle, the text stored.
void answer(Hub& hub, SessionId id, const std::string& text) {
    std::vector<SessionChange> c;
    if (!text.empty()) c.push_back({make(EntryKind::AI, text), {}});
    c.push_back(SessionChange{nullptr, {}, DriverState{}});
    CHECK(hub.commit(id, c));
}

void set(Hub& hub, SessionId id, const std::string& model, const std::string& effort) {
    auto info = hub.state().find(id) ? hub.state().find(id)->info : SessionInfo{};
    info.model = model;
    info.effort = effort;
    CHECK(hub.commit(id, {infoChange(info)}));
}

struct Fixture {
    Ai ai;
    MemoryStore store;
    Hub hub{store, Limits{}, &ai, [] { return std::string(); }};
    std::uint64_t now = kT0;
    Fixture() {
        hub.goalsWith([this] { return now; });
        accounts::Registry registry;
        registry.accounts = {{"one", "claude"}};
        registry.ais = {{"ada", {"one"}, "one"}};
        hub.useAccounts(registry, nullptr);
        hub.reportSignedIn("one", true);
    }
    SessionId session() {
        Action a;
        a.kind = ActionKind::Create;
        a.aiName = "ada";
        std::string why;
        CHECK(hub.apply(a, &why));
        if (!why.empty()) std::fprintf(stderr, "create: %s\n", why.c_str());
        return store.ids().back();
    }
    bool tryPrompt(SessionId id, const std::string& text) {
        Action a;
        a.kind = ActionKind::Send;
        a.session = id;
        a.text = text;
        return hub.apply(a);
    }
    void prompt(SessionId id, const std::string& text) { CHECK(tryPrompt(id, text)); }
};

// The whole merge: an idle session archived at once, a busy one waited for (never stopped), one summary pass over the
// interleaved transcript in its own session, the merged session opened at the highest setting with the exact opening.
void hub_merges_after_the_live_turn() {
    Fixture f;
    const SessionId one = f.session(), two = f.session();
    set(f.hub, one, "sonnet", "max");
    set(f.hub, two, "opus", "low");
    f.prompt(one, "first in one");
    f.now += kMinute;
    answer(f.hub, one, "reply in one");
    f.now += kMinute;
    f.prompt(two, "first in two");          // two's turn runs on
    f.ai.jobIn = two;
    f.now += kMinute;
    f.prompt(one, "/merge");
    const SessionId made = f.store.ids().back();
    CHECK(made > two && f.store.find(made)->info.name == "merged");
    CHECK(f.store.find(made)->info.model == "opus" && f.store.find(made)->info.effort == "max");
    CHECK(f.store.find(made)->transcript.size() == 1 && merge::isBubble(*f.store.find(made)->transcript[0]));
    CHECK(f.store.find(made)->transcript[0]->text == "Merging ada." + std::to_string(one) + ", ada." + std::to_string(two) + ".");
    CHECK(f.store.archived(one) && f.store.find(two) != nullptr);   // the busy one waits, never stopped
    CHECK(f.hub.mergeOf("ada") && f.hub.mergeOf("ada")->run.phase() == merge::Phase::Waiting);
    CHECK(!f.hub.serveMerges() && f.store.find(two) != nullptr);
    // A second /merge while one is under way is refused in words, and changes nothing.
    CHECK(!f.tryPrompt(made, "/merge"));
    CHECK(f.store.find(made)->transcript.back()->text.find("already under way") != std::string::npos);
    f.now += kMinute;
    answer(f.hub, two, "reply in two");
    CHECK(f.hub.serveMerges());
    CHECK(f.store.archived(two));
    CHECK((f.ai.spared == std::vector<SessionId>{one, two}));
    const auto* m = f.hub.mergeOf("ada");
    CHECK(m && m->run.phase() == merge::Phase::Compacting && m->summary != 0);
    const SessionId summary = m->summary;
    CHECK(f.store.find(summary)->info.name == "merge summary" && f.store.find(summary)->info.model == "opus");
    // One pass, in its own session, over ONE interleaved transcript in order of time.
    CHECK(f.ai.sends.back().first == summary);
    const std::string& pass = f.ai.sends.back().second;
    const auto at = [&](const std::string& s) { return pass.find(s); };
    CHECK(at("person: first in one") < at("ai: reply in one") && at("ai: reply in one") < at("person: first in two") &&
          at("person: first in two") < at("ai: reply in two"));
    CHECK(at("[ada." + std::to_string(one) + " ") != std::string::npos);
    CHECK(pass.find("/merge") == std::string::npos || at("person: /merge") == std::string::npos);
    CHECK(f.store.find(summary)->transcript.empty());          // the pass's prompt keeps no entry
    CHECK(!f.hub.serveMerges());                               // still running
    answer(f.hub, summary, "## The work\nAll of it.");
    CHECK(f.hub.serveMerges());
    CHECK(!f.hub.mergeOf("ada"));
    CHECK(f.store.archived(summary));
    CHECK(f.ai.sends.back().first == made);
    const std::string expect = "You are ada." + std::to_string(made) + ". You have now merged into one session, from ada." +
        std::to_string(one) + ", ada." + std::to_string(two) + ".\n\n## The work\nAll of it.";
    CHECK(f.ai.sends.back().second.starts_with(expect));
    CHECK(f.ai.sends.back().second.find("zsh (pid 77") != std::string::npos);
    // The opening goes to the AI only; the bubble stays, the conversation continues below it.
    CHECK(merge::isBubble(*f.store.find(made)->transcript[0]));
    for (const auto& e : f.store.find(made)->transcript) CHECK(e->kind != EntryKind::Person);
    // The AI names it, lowercase.
    CHECK(f.hub.busStatus(made, "name Inky Release").find("\"inky release\"") != std::string::npos);
    CHECK(f.store.find(made)->info.name == "inky release");
    CHECK(f.hub.harnessNamed(made, "Some Title") && f.store.find(made)->info.harnessName == "some title");
}

// A merge that fails says so in the merged session and loads its sessions back.
void hub_failed_merge_restores() {
    Fixture f;
    const SessionId one = f.session(), two = f.session();
    f.prompt(one, "hello");
    answer(f.hub, one, "hi");
    f.prompt(two, "/merge");
    CHECK(f.hub.mergeOf("ada") != nullptr);
    if (!f.hub.mergeOf("ada")) return;
    const SessionId made = f.hub.mergeOf("ada")->made;
    CHECK(f.store.archived(one) && f.store.archived(two));
    const auto* m = f.hub.mergeOf("ada");
    CHECK(m && m->run.phase() == merge::Phase::Compacting);
    if (!m) {
        std::fprintf(stderr, "no merge: %s\n", f.store.find(made) ? f.store.find(made)->transcript.back()->text.c_str() : "(no merged session)");
        return;
    }
    const SessionId summary = m->summary;
    // The pass's driver goes down.
    CHECK(f.hub.setActivity(summary, Activity::Down));
    CHECK(f.hub.serveMerges());
    CHECK(!f.hub.mergeOf("ada"));
    CHECK(f.store.find(one) != nullptr && f.store.find(two) != nullptr);     // restored
    CHECK(f.store.archived(summary));
    const auto& said = f.store.find(made)->transcript.back()->text;
    CHECK(said.starts_with("The merge did not finish: the summary pass could not run"));
    CHECK(said.find("ada." + std::to_string(one)) != std::string::npos);
    // An empty answer fails too.
    Fixture g;
    const SessionId a = g.session();
    g.prompt(a, "/merge");
    CHECK(g.hub.mergeOf("ada") != nullptr);
    if (!g.hub.mergeOf("ada")) return;
    const SessionId gm = g.hub.mergeOf("ada")->made;
    answer(g.hub, g.hub.mergeOf("ada")->summary, "");
    CHECK(g.hub.serveMerges() && g.store.find(a) != nullptr);
    CHECK(g.store.find(gm)->transcript.back()->text.find("no text") != std::string::npos);
}

// A harness with no ranking: refused with a clear message, nothing archived or made.
void hub_refuses_an_unranked_harness() {
    class Muse : public Ai {
        SessionInfo defaults(const std::string& aiName) const override { return SessionInfo{aiName, "muse", "", "", ""}; }
    };
    Muse ai;
    MemoryStore store;
    Hub hub{store, Limits{}, &ai, [] { return std::string(); }};
    Action c;
    c.kind = ActionKind::Create;
    c.aiName = "bea";
    CHECK(hub.apply(c));
    const SessionId one = store.ids().back();
    const std::size_t before = store.ids().size();
    Action m;
    m.kind = ActionKind::Send;
    m.session = one;
    m.text = "/merge";
    CHECK(!hub.apply(m));
    CHECK(store.ids().size() == before && !store.archived(one) && !hub.mergeOf("bea"));
    CHECK(store.find(one)->transcript.back()->text.find("no ranking for muse") != std::string::npos);
}

// /close all: every session of this AI archived (a busy one waited for), one fresh session left with the "Closed all"
// bubble, the AI's current model and effort (never the highest), the default name, no summary pass, nothing sent;
// another AI's sessions untouched; background work carried to the ledger.
void hub_close_all() {
    Fixture f;
    const SessionId one = f.session(), two = f.session();
    set(f.hub, one, "sonnet", "low");
    set(f.hub, two, "opus", "max");
    f.prompt(two, "working");                 // two's turn runs on
    f.ai.jobIn = two;
    const std::size_t sends = f.ai.sends.size();
    f.prompt(one, "/close all");
    const auto* m = f.hub.mergeOf("ada");
    CHECK(m && m->run.fresh() && m->run.phase() == merge::Phase::Waiting);
    if (!m) return;
    const SessionId made = m->made;
    const auto& info = f.store.find(made)->info;
    CHECK(info.model == "sonnet" && info.effort == "low" && info.name.empty());   // the tab's own, not the highest
    bool closedAll = false;
    CHECK(merge::bubbleLabels(f.store.find(made)->transcript[0]->text, &closedAll).size() == 2 && closedAll);
    CHECK(f.store.find(made)->transcript[0]->text.starts_with("Closed all: "));
    CHECK(f.store.archived(one) && f.store.find(two) != nullptr);
    answer(f.hub, two, "done");
    CHECK(f.hub.serveMerges());
    CHECK(!f.hub.mergeOf("ada") && f.store.archived(two) && f.store.find(made) != nullptr);
    CHECK(f.ai.sends.size() == sends);        // no pass, no opening
    CHECK(f.store.find(made)->transcript.size() == 1 && f.store.find(made)->driver.nextTurn == 1);
    CHECK(f.hub.ledgerView(made).owned.size() == 1);
    // /close all with words after it is not /close all; /merge with words is refused in words.
    (void)f.tryPrompt(made, "/merge now");
    CHECK(f.store.find(made)->transcript.back()->text.find("Use /merge on its own") != std::string::npos);
}

// Only the AI's own sessions: another AI's are never touched.
void hub_close_all_is_this_ais_alone() {
    Fixture f;
    accounts::Registry registry;
    registry.accounts = {{"one", "claude"}};
    registry.ais = {{"ada", {"one"}, "one"}, {"bea", {"one"}, "one"}};
    f.hub.useAccounts(registry, nullptr);
    const SessionId mine = f.session();
    Action c;
    c.kind = ActionKind::Create;
    c.aiName = "bea";
    CHECK(f.hub.apply(c));
    const SessionId theirs = f.store.ids().back();
    f.prompt(mine, "/close all");
    CHECK(f.store.archived(mine) && f.store.find(theirs) != nullptr && !f.hub.mergeOf("bea"));
}

// Every entry the hub stores carries its time.
void entries_carry_their_time() {
    Fixture f;
    const SessionId one = f.session();
    f.prompt(one, "x");
    const auto* s = f.store.find(one);
    CHECK(s->entryMs.size() == s->transcript.size() && !s->entryMs.empty() && s->entryMs.back() == kT0);
}

} // namespace

int main() {
    std::fprintf(stderr, "- interleave_orders_by_time_and_attributes\n");
    interleave_orders_by_time_and_attributes();
    std::fprintf(stderr, "- within_trims_from_the_oldest_end\n");
    within_trims_from_the_oldest_end();
    std::fprintf(stderr, "- highest_setting_and_its_refusal\n");
    highest_setting_and_its_refusal();
    std::fprintf(stderr, "- opening_bubble_and_lowercase\n");
    opening_bubble_and_lowercase();
    std::fprintf(stderr, "- run_state_machine\n");
    run_state_machine();
    std::fprintf(stderr, "- window_sends_merge_and_awaits\n");
    window_sends_merge_and_awaits();
    std::fprintf(stderr, "- hub_merges_after_the_live_turn\n");
    hub_merges_after_the_live_turn();
    std::fprintf(stderr, "- hub_failed_merge_restores\n");
    hub_failed_merge_restores();
    std::fprintf(stderr, "- hub_refuses_an_unranked_harness\n");
    hub_refuses_an_unranked_harness();
    std::fprintf(stderr, "- hub_close_all\n");
    hub_close_all();
    std::fprintf(stderr, "- hub_close_all_is_this_ais_alone\n");
    hub_close_all_is_this_ais_alone();
    std::fprintf(stderr, "- entries_carry_their_time\n");
    entries_carry_their_time();
    if (failures) {
        std::fprintf(stderr, "merge_test: %d failure(s)\n", failures);
        return 1;
    }
    std::printf("merge_test: ok\n");
    return 0;
}
