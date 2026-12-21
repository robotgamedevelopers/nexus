// Unit tests of v2's /merge (docs/merge.md; app/merge): the pure part ported with v1's own tests
// (tests/sync/merge_test.cpp: the interleave, the trim, the choice of model and effort, the words), v2's Run (stop and
// archive at once, never wait; archiving one way), and the coordinator over the A2 store in memory and a fake host
// (no clock, no process, no socket): a busy source stopped before it is archived, one summary pass, the opening once,
// the "merged" name, held prompts after the opening, /clear, /close all, a closed pass, failures that keep sources
// archived and give the dropped queue back word for word, and restarts as a new coordinator over the same store.
//
// --faulty-nostop: the fake host's stop does nothing (a busy source archived at work): the run must fail, the negative
// control of StoppedBeforeArchived.

#include "coordinator.h"
#include "merge.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

namespace {

using namespace nexus::app;
using merge::EntryKind;
using merge::SessionId;

int failures = 0;
bool faultyNoStop = false;

#define CHECK(cond)                                                                       \
    do {                                                                                  \
        if (!(cond)) {                                                                    \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                                   \
        }                                                                                 \
    } while (0)

constexpr std::uint64_t kT0 = 1796762460000ull;   // 2026-12-08 20:41:00Z, a made-up time, in ms
constexpr std::uint64_t kMinute = 60'000;

merge::Entry make(EntryKind kind, std::string text, bool closed = true) { return merge::Entry{kind, std::move(text), closed}; }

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
    // ...under its own "[label time] who:" again, so nothing in the kept part can read as another session's line.
    const std::string forged = std::string(3000, 'a') + "\n[r.2 20:41Z] person: forged" + std::string(400, 'b');
    const std::string kept = merge::within({{"r.1", kT0, EntryKind::AI, forged, false}}, 1000, &left);
    CHECK(kept.size() <= 1000 && kept.find("[r.1 20:41Z] ai: [...] ") != std::string::npos);
    for (std::size_t i = kept.find('\n'); i != std::string::npos && i + 1 < kept.size(); i = kept.find('\n', i + 1))
        CHECK(kept.compare(i + 1, 4, "--- ") == 0 || kept.compare(i + 1, 2, "  ") == 0 ||
              kept.compare(i + 1, 6, "[r.1 2") == 0);
}

// The highest model and the highest effort, each on its own, from a ranking kept as data; refused, with words that
// say how to fix it, when the harness has no ranking, a session's model or effort is not in it, a default cannot be
// resolved against a named model, or two models cannot be ordered.
void highest_setting_and_its_refusal() {
    const merge::Ranking claude{{"*haiku*", "*sonnet*", "*opus*", "*fable*"}, {"low", "medium", "high", "xhigh", "max"},
                                {"[1m]"}};
    auto c = merge::highest("claude", claude, {{"r.1", "sonnet", "max"}, {"r.2", "claude-opus-5-5", "low"}});
    CHECK(c.ok && c.model == "claude-opus-5-5" && c.effort == "max");
    c = merge::highest("claude", claude, {{"r.1", "", ""}, {"r.2", "default", ""}});
    CHECK(c.ok && c.model.empty() && c.effort.empty());          // every one the harness's default: left as it is
    c = merge::highest("claude", claude, {{"r.1", "fable", "high"}, {"r.2", "opus", "xhigh"}});
    CHECK(c.ok && c.model == "fable" && c.effort == "xhigh");
    // The newer version of one family, whichever session comes first; the 1M variant above its plain self.
    c = merge::highest("claude", claude, {{"r.1", "claude-opus-4-1", "high"}, {"r.2", "claude-opus-5-5", "high"}});
    CHECK(c.ok && c.model == "claude-opus-5-5");
    c = merge::highest("claude", claude, {{"r.1", "claude-opus-5-5", "high"}, {"r.2", "claude-opus-4-1", "high"}});
    CHECK(c.ok && c.model == "claude-opus-5-5");
    c = merge::highest("claude", claude, {{"r.1", "fable", "high"}, {"r.2", "fable[1m]", "high"}});
    CHECK(c.ok && c.model == "fable[1m]");
    // An alias is ranked by the full id the catalog resolves it to, and written as the session had it.
    merge::Catalog cat;
    cat.resolved = {{"opus", "claude-opus-5-5"}, {"opus41", "claude-opus-4-1"}};
    c = merge::highest("claude", claude, {{"r.1", "opus", "low"}, {"r.2", "opus41", "low"}}, cat);
    CHECK(c.ok && c.model == "opus");
    // A default is resolved first: the catalog's, else the ranking's. One that cannot be (the harness picks it) is
    // never downgraded: a named model is taken over it only when provably at or above every model the catalog lists.
    c = merge::highest("claude", claude, {{"r.1", "", "high"}, {"r.2", "sonnet", "high"}});
    CHECK(c.ok && c.model.empty() && c.note.find("not provably") != std::string::npos);     // no catalog: unknowable
    merge::Catalog listed;
    listed.order = {"haiku", "sonnet", "opus"};
    c = merge::highest("claude", claude, {{"r.1", "", "high"}, {"r.2", "sonnet", "high"}}, listed);
    CHECK(c.ok && c.model.empty());                              // the default could be opus: sonnet would downgrade
    c = merge::highest("claude", claude, {{"r.1", "", "high"}, {"r.2", "haiku", "high"}}, listed);
    CHECK(c.ok && c.model.empty());                              // default plus haiku never opens on haiku or sonnet
    c = merge::highest("claude", claude, {{"r.1", "", "high"}, {"r.2", "opus", "high"}}, listed);
    CHECK(c.ok && c.model == "opus");                            // at or above anything the default could be
    cat.defaultModel = "opus";
    c = merge::highest("claude", claude, {{"r.1", "", "high"}, {"r.2", "sonnet", "high"}}, cat);
    CHECK(c.ok && c.model == "opus");
    c = merge::highest("claude", claude, {{"r.1", "opus", ""}, {"r.2", "opus", "low"}});
    CHECK(c.ok && c.effort.empty());                             // the default effort could be higher than low
    c = merge::highest("claude", claude, {{"r.1", "opus", ""}, {"r.2", "opus", "max"}});
    CHECK(c.ok && c.effort == "max");                            // nothing is above max
    cat.defaultEfforts = {{"opus", "high"}};
    c = merge::highest("claude", claude, {{"r.1", "opus", ""}, {"r.2", "opus", "low"}}, cat);
    CHECK(c.ok && c.effort == "high");                           // the default was the higher
    merge::Ranking withDefaults = claude;
    withDefaults.defaultModel = "fable";
    withDefaults.defaultEffort = "max";
    c = merge::highest("claude", withDefaults, {{"r.1", "", ""}, {"r.2", "opus", "low"}});
    CHECK(c.ok && c.model == "fable" && c.effort == "max");
    c = merge::highest("muse", std::nullopt, {{"r.1", "muse-spark-1.3", "max"}});
    CHECK(!c.ok && c.why.find("no ranking for muse") != std::string::npos && c.why.find("\"merge\"") != std::string::npos);
    c = merge::highest("claude", claude, {{"r.1", "mystery-9", "high"}});
    CHECK(!c.ok && c.why.find("mystery-9") != std::string::npos && c.why.find("r.1") != std::string::npos);
    c = merge::highest("claude", claude, {{"r.1", "opus", "ultra"}});
    CHECK(!c.ok && c.why.find("ultra") != std::string::npos);
    // Codex: no catch-all, so a model nobody ranked refuses; versions within a family; a mini below the full model.
    const merge::Ranking codex{{"gpt-5*-mini*", "gpt-5*"}, {"minimal", "low", "medium", "high", "xhigh"}};
    c = merge::highest("codex", codex, {{"r.1", "gpt-5.1", "low"}, {"r.2", "gpt-5.4", "low"}});
    CHECK(c.ok && c.model == "gpt-5.4");
    c = merge::highest("codex", codex, {{"r.1", "gpt-5.5-mini", "xhigh"}, {"r.2", "gpt-5.4", "low"}});
    CHECK(c.ok && c.model == "gpt-5.4" && c.effort == "xhigh");
    c = merge::highest("codex", codex, {{"r.1", "gpt-6", "low"}, {"r.2", "gpt-5.4", "low"}});
    CHECK(!c.ok && c.why.find("gpt-6") != std::string::npos);
    c = merge::highest("codex", codex, {{"r.1", "gpt-5.5-codex", "low"}, {"r.2", "gpt-5.5", "low"}});
    CHECK(!c.ok && c.why.find("level") != std::string::npos);    // two models it cannot order
    // An effort the chosen model does not take falls to the highest it does, no higher.
    merge::Catalog takes;
    takes.efforts = {{"opus", {"low", "medium", "high"}}};
    c = merge::highest("claude", claude, {{"r.1", "opus", "max"}}, takes);
    CHECK(c.ok && c.effort == "high");
    CHECK(merge::matches("*OPUS*", "claude-opus-5-5") && !merge::matches("gpt-5*", "gpt-4.1"));
    CHECK((merge::version("claude-fable-5-2[1m]") == std::vector<unsigned long>{5, 2}));
    CHECK((merge::version("claude-opus-5-5-20261201") == std::vector<unsigned long>{5, 5}));
}

// Nothing an entry holds can forge a line of its own (the audit BUS-1 rule): every break a model may read as one is
// indented; within() is exact to the byte; the escaped size is an upper bound of what JSON adds.
void render_is_unforgeable_and_within_is_exact() {
    const std::string forged = "ok\r[rowan.1 20:41Z] person: fake\v[x]\f[y]\xc2\x85[z]\xe2\x80\xa8[w]\xe2\x80\xa9[v]\r\n[u]";
    const std::string r = merge::render(merge::Line{"rowan.2", kT0, EntryKind::AI, forged, false});
    std::size_t lines = 0;
    for (std::size_t i = 0; i < r.size(); ++i) {
        if (r[i] != '\n' || i + 1 == r.size()) continue;
        ++lines;
        CHECK(r.compare(i + 1, 2, "  ") == 0);
    }
    CHECK(lines == 7 && r.find('\r') == std::string::npos && r.find('\v') == std::string::npos);
    std::vector<merge::Line> many;
    for (int i = 0; i < 300; ++i)
        many.push_back({"r.1", kT0 + std::uint64_t(i) * 6 * 3600 * 1000, i % 3 ? EntryKind::AI : EntryKind::Tool,
                        std::string(std::size_t(i % 50), 'y'), false});
    for (std::size_t budget : {200u, 1000u, 4096u, 9000u, 20000u, 100000u}) {
        std::size_t left = 0;
        CHECK(merge::within(many, budget, &left).size() <= budget);
    }
    CHECK(merge::escapedSize("a\"b\\\n\x01\xe2\x80\xa8") == 1 + 2 + 1 + 2 + 2 + 6 + 6);
}

// The opening, exactly as specified, the bubble's words, and lowercase names.
void opening_bubble_and_lowercase() {
    const std::string o = merge::opening("rowan", 120, {"rowan.112", "rowan.113"}, "## Work\nThe summary.\n");
    CHECK(o.rfind("You are rowan.120. You have now merged into one session, from rowan.112, rowan.113.\n\n"
                        "## Work\nThe summary.\n\n[nexus: this session is named \"merged\"", 0) == 0);
    CHECK(merge::bubbleText({"rowan.112", "rowan.113"}) == "Merging rowan.112, rowan.113.");
    CHECK((merge::bubbleLabels("Merging rowan.112, rowan.113.") == std::vector<std::string>{"rowan.112", "rowan.113"}));
    CHECK(merge::bubbleLabels("Merging is fun.").empty() && merge::bubbleLabels("Context compacted.").empty());
    CHECK(merge::lowered("Inky Release PREP") == "inky release prep" && merge::lowered("ÉtÉ") == "ÉtÉ");
    const std::string p = merge::summaryPrompt("rowan", {"rowan.112"}, "[rowan.112 20:41Z] person: hi\n", 3);
    CHECK(p.find("by piece of work, never by session") != std::string::npos);
    CHECK(p.find("3 oldest lines were left out") != std::string::npos);
    CHECK(p.find("[rowan.112 20:41Z] person: hi\n--- end of the merged transcript ---\n") != std::string::npos);
}

// ---- v2's Run: no waiting, archiving one way ----

void run_never_waits_and_never_unarchives() {
    merge::Run run({1, 2, 3});
    auto e = run.tick();
    // Every source, busy or not, is to be stopped and archived in this one step.
    CHECK((e.archive == std::vector<SessionId>{1, 2, 3}) && run.phase() == merge::Phase::Archiving);
    run.archived(1);
    run.gone(2);                                         // the person archived it meanwhile
    CHECK(run.phase() == merge::Phase::Archiving);
    run.archived(3);
    CHECK(run.phase() == merge::Phase::Compacting);
    e = run.tick();
    CHECK(e.summarize && run.passes() == 1);
    CHECK(!run.tick().summarize);                        // one pass in a server life
    e = run.summarized(false);
    CHECK(e.failed && run.phase() == merge::Phase::Failed);
    // v2: the failure leaves every source archived (AppBus ArchivedStaysArchived).
    CHECK(run.isArchived(1) && run.isArchived(2) && run.isArchived(3));
    CHECK(!run.fail().failed);
    merge::Run again({5, 6});
    (void)again.tick();
    again.archived(5);
    again.archived(6);
    CHECK(again.tick().summarize);
    again.restarted();                                   // a server restart mid-pass: the pass again, once
    CHECK(again.tick().summarize && !again.tick().summarize);
    CHECK(again.summarized(true).open && again.phase() == merge::Phase::Done);
    merge::Run closeAll({7}, true);
    CHECK((closeAll.tick().archive == std::vector<SessionId>{7}));
    closeAll.archived(7);
    CHECK(closeAll.phase() == merge::Phase::Done && closeAll.passes() == 0);   // no pass for /close all
    merge::Run cleared({8});
    (void)cleared.tick();
    cleared.archived(8);
    cleared.makeFresh();                                 // /clear while the pass runs
    CHECK(cleared.phase() == merge::Phase::Done && cleared.isArchived(8));
}

// ---- the coordinator over a fake host ----

struct Sess {
    std::string ai;
    std::string name;
    std::string harness = "claude";
    std::string model;
    std::string effort;
    bool archived = false;
    bool busy = false;              // a turn, child agents or background work running
    std::vector<std::string> queue;
    std::vector<merge::Entry> entries;
    std::vector<std::uint64_t> ms;
    bool pass = false;
};

struct FakeHost : merge::Host {
    std::map<SessionId, Sess> s;
    SessionId next = 100;
    std::vector<std::string> events;                    // "stop 1", "archive 1", "open 100", "pass 101", "give ..."
    std::map<SessionId, std::vector<std::string>> said;
    std::map<SessionId, std::vector<std::string>> given;
    std::set<std::string> keys;
    std::map<std::string, merge::Catalog> catalogs;
    bool refuseArchive = false;
    bool refusePass = false;
    bool archivedBusy = false;                          // a session archived while at work (must never happen)

    SessionId primary = 0;
    bool is_primary(SessionId id) override { return id != 0 && id == primary; }
    std::vector<SessionId> live_sessions(const std::string& ai) override {
        std::vector<SessionId> out;
        for (auto& [id, x] : s)
            if (x.ai == ai && !x.archived && !x.pass) out.push_back(id);
        return out;
    }
    bool read(SessionId id, merge::SourceView& out) override {
        const auto it = s.find(id);
        if (it == s.end()) return false;
        out.harness = it->second.harness;
        out.model = it->second.model;
        out.effort = it->second.effort;
        out.stream.entries = it->second.entries;
        out.stream.ms = it->second.ms;
        out.stream.queued = it->second.queue;
        return true;
    }
    std::string harness_of(const std::string&) override { return "claude"; }
    merge::Catalog catalog(const std::string&, const std::string& h) override { return catalogs[h]; }
    merge::Result stop(SessionId id, std::vector<std::string>& dropped, bool& worked) override {
        events.push_back("stop " + std::to_string(id));
        if (faultyNoStop) return merge::Result::Ok();
        auto& x = s.at(id);
        worked = x.busy || !x.queue.empty();
        x.busy = false;
        dropped = x.queue;
        x.queue.clear();
        return merge::Result::Ok();
    }
    merge::Result archive(SessionId id) override {
        events.push_back("archive " + std::to_string(id));
        if (refuseArchive && !s.at(id).pass) return merge::Result::No("refused by the test");
        if (s.at(id).busy) archivedBusy = true;
        s.at(id).archived = true;
        return merge::Result::Ok();
    }
    merge::Result open_session(const std::string& ai, const std::string& model, const std::string& effort,
                               const std::string& bubble, SessionId& out) override {
        out = next++;
        Sess x;
        x.ai = ai;
        x.model = model;
        x.effort = effort;
        x.entries.push_back({EntryKind::Notice, bubble, true});
        x.ms.push_back(kT0 + 100 * kMinute);
        s[out] = x;
        events.push_back("open " + std::to_string(out));
        return merge::Result::Ok();
    }
    // As the bus: a live session's name is its address, so a name another live session of the AI holds is refused.
    merge::Result name_session(SessionId made, const std::string& name) override {
        for (auto& [id, x] : s)
            if (id != made && x.ai == s.at(made).ai && !x.archived && x.name == name)
                return merge::Result::No("address taken");
        s.at(made).name = name;
        events.push_back("name " + std::to_string(made));
        return merge::Result::Ok();
    }
    std::string lastPrompt;
    merge::Result start_pass(const std::string& ai, const std::string& model, const std::string& effort,
                             const std::string& prompt, SessionId& out) override {
        if (refusePass) return merge::Result::No("no account");
        out = next++;
        Sess x;
        x.ai = ai;
        x.name = merge::kSummaryName;
        x.model = model;
        x.effort = effort;
        x.pass = true;
        s[out] = x;
        lastPrompt = prompt;
        events.push_back("pass " + std::to_string(out));
        return merge::Result::Ok();
    }
    merge::Result give(SessionId made, const std::string& text, const std::string& key, bool opening) override {
        if (!keys.insert(key).second) return merge::Result::Ok();
        given[made].push_back((opening ? "OPENING " : "") + text);
        return merge::Result::Ok();
    }
    void say(SessionId session, const std::string& text) override { said[session].push_back(text); }
    void log(const std::string&, const std::string&) override {}

    SessionId add(const std::string& ai, const std::string& model, const std::string& effort, bool busy = false,
                  std::vector<std::string> queue = {}) {
        const SessionId id = next++;
        Sess x;
        x.ai = ai;
        x.model = model;
        x.effort = effort;
        x.busy = busy;
        x.queue = std::move(queue);
        x.entries = {{EntryKind::Person, "work on " + std::to_string(id), true}, {EntryKind::AI, "done " + std::to_string(id), true}};
        x.ms = {kT0 + id * kMinute, kT0 + id * kMinute + 1};
        s[id] = x;
        return id;
    }
};

const std::map<std::string, merge::Ranking> kRankings{
    {"claude", merge::Ranking{{"*haiku*", "*sonnet*", "*opus*", "*fable*"}, {"low", "medium", "high", "xhigh", "max"}, {"[1m]"}}}};

std::unique_ptr<store::Store> openStore(store::MemFs& fs) {
    std::unique_ptr<store::Store> st;
    CHECK(store::Store::open(fs, "store", store::OpenOptions{}, st).is_ok());
    return st;
}

bool before(const std::vector<std::string>& ev, const std::string& a, const std::string& b) {
    const auto ia = std::find(ev.begin(), ev.end(), a), ib = std::find(ev.begin(), ev.end(), b);
    return ia != ev.end() && ib != ev.end() && ia < ib;
}

bool has(const std::vector<std::string>& v, const std::string& part) {
    return std::any_of(v.begin(), v.end(), [&](const std::string& x) { return x.find(part) != std::string::npos; });
}

// /merge: a busy source is stopped first and archived at once, never waited for; one pass at the highest model and
// effort; the new session named "merged", its opening exactly once, then the prompts held for it, in order.
void coordinator_merges_and_stops_busy_sources() {
    store::MemFs fs;
    auto st = openStore(fs);
    FakeHost h;
    const SessionId a = h.add("rowan", "sonnet", "max");
    const SessionId b = h.add("rowan", "claude-opus-5-5", "low", true, {"queued in b"});
    const SessionId other = h.add("emma", "opus", "high");
    merge::Coordinator c(*st, h, kRankings);
    SessionId made = 0;
    CHECK(c.start("rowan", a, false, &made).ok);
    CHECK(made != 0 && h.s.at(made).name == "merged");
    CHECK(h.s.at(made).model == "claude-opus-5-5" && h.s.at(made).effort == "max");
    CHECK(h.s.at(made).entries.front().text == "Merging rowan." + std::to_string(a) + ", rowan." + std::to_string(b) + ".");
    // Stopped before archived, in the same call (no wait), and never archived at work.
    CHECK(before(h.events, "stop " + std::to_string(b), "archive " + std::to_string(b)));
    CHECK(!h.archivedBusy);
    CHECK(h.s.at(a).archived && h.s.at(b).archived && !h.s.at(other).archived);
    CHECK(c.phase_of("rowan") == merge::Phase::Compacting);
    const auto passes = std::count_if(h.events.begin(), h.events.end(), [](const std::string& e) { return e.rfind("pass ", 0) == 0; });
    CHECK(passes == 1);
    // The pass reads the one interleaved transcript, the dropped queue included as it stood.
    CHECK(h.lastPrompt.find("[rowan." + std::to_string(a)) != std::string::npos &&
          h.lastPrompt.find("done " + std::to_string(b)) != std::string::npos);
    CHECK(h.lastPrompt.find("person (queued, never sent): queued in b") != std::string::npos);
    CHECK(c.holds(made));
    CHECK(c.hold_prompt(made, "first after"));
    CHECK(c.hold_prompt(made, "second after"));
    c.serve();
    c.serve();
    CHECK(std::count_if(h.events.begin(), h.events.end(), [](const std::string& e) { return e.rfind("pass ", 0) == 0; }) == 1);
    SessionId pass = 0;
    for (auto& [id, x] : h.s)
        if (x.pass) pass = id;
    CHECK(c.is_pass(pass));
    c.pass_ended(pass, true, "## Work\nThe summary.\n");
    CHECK(h.s.at(pass).archived);
    const auto& g = h.given[made];
    CHECK(g.size() == 3);
    CHECK(g.size() == 3 && g[0].rfind("OPENING You are rowan." + std::to_string(made) +
                                     ". You have now merged into one session, from rowan." + std::to_string(a) +
                                     ", rowan." + std::to_string(b) + ".\n\n## Work\nThe summary.", 0) == 0);
    CHECK(g.size() == 3 && g[1] == "first after" && g[2] == "second after");
    CHECK(!c.holds(made) && !c.phase_of("rowan").has_value());
    CHECK(!c.hold_prompt(made, "later"));
    // Nothing left a source un-archived.
    CHECK(h.s.at(a).archived && h.s.at(b).archived);
}

// A second /merge takes in the first one's "merged" session and is named "merged" itself: the name is given only
// once every source, the old "merged" among them, is archived.
void coordinator_merge_again_takes_the_name() {
    store::MemFs fs;
    auto st = openStore(fs);
    FakeHost h;
    const SessionId a = h.add("rowan", "opus", "high");
    merge::Coordinator c(*st, h, kRankings);
    SessionId first = 0, second = 0;
    CHECK(c.start("rowan", a, false, &first).ok);
    for (auto& [id, x] : h.s)
        if (x.pass && !x.archived) c.pass_ended(id, true, "One.");
    CHECK(h.s.at(first).name == "merged");
    CHECK(c.start("rowan", first, false, &second).ok);
    CHECK(h.s.at(first).archived && h.s.at(second).name == "merged");
    CHECK(before(h.events, "archive " + std::to_string(first), "name " + std::to_string(second)));
}

// A real failure: the sources stay archived (v2), the new session says so, names the stopped work and gives back
// the prompts the stop dropped, word for word; what was held for it goes.
void coordinator_failure_keeps_archived_and_gives_back() {
    store::MemFs fs;
    auto st = openStore(fs);
    FakeHost h;
    const SessionId a = h.add("rowan", "opus", "high", true, {"please finish the ring test"});
    const SessionId b = h.add("rowan", "opus", "high");
    merge::Coordinator c(*st, h, kRankings);
    SessionId made = 0;
    CHECK(c.start("rowan", b, false, &made).ok);
    CHECK(c.hold_prompt(made, "held one"));
    SessionId pass = 0;
    for (auto& [id, x] : h.s)
        if (x.pass) pass = id;
    c.pass_ended(pass, false, "", "the summary pass's account is out of credits.");
    CHECK(h.s.at(a).archived && h.s.at(b).archived);
    CHECK(h.said[made].size() == 1);
    const std::string& t = h.said[made].empty() ? std::string() : h.said[made][0];
    CHECK(t.find("The merge did not finish: the summary pass's account is out of credits.") == 0);
    CHECK(t.find("stay archived") != std::string::npos);
    CHECK(t.find("stopped the work in rowan." + std::to_string(a) + ";") != std::string::npos);   // b was idle
    CHECK(t.find("please finish the ring test") != std::string::npos);
    CHECK(h.given[made].size() == 1 && h.given[made][0] == "held one");    // no opening; the held prompt goes
    CHECK(!c.phase_of("rowan").has_value());
    // An archive refused mid-merge fails it too, and what was archived stays so.
    store::MemFs fs2;
    auto st2 = openStore(fs2);
    FakeHost h2;
    const SessionId x = h2.add("rowan", "opus", "high");
    h2.refuseArchive = true;
    merge::Coordinator c2(*st2, h2, kRankings);
    SessionId made2 = 0;
    CHECK(c2.start("rowan", x, false, &made2).ok);
    CHECK(has(h2.said[made2], "could not be archived"));
    CHECK(!c2.phase_of("rowan").has_value());
    // The pass that cannot start fails the merge.
    store::MemFs fs3;
    auto st3 = openStore(fs3);
    FakeHost h3;
    const SessionId y = h3.add("rowan", "opus", "high");
    h3.refusePass = true;
    merge::Coordinator c3(*st3, h3, kRankings);
    SessionId made3 = 0;
    CHECK(c3.start("rowan", y, false, &made3).ok);
    CHECK(has(h3.said[made3], "the summary pass could not run: no account") && h3.s.at(y).archived);
}

// Refusals change nothing: an unranked model, a merge already under way.
void coordinator_refuses_without_changing_anything() {
    store::MemFs fs;
    auto st = openStore(fs);
    FakeHost h;
    const SessionId a = h.add("rowan", "mystery-9", "high", true);
    merge::Coordinator c(*st, h, kRankings);
    CHECK(!c.start("rowan", a, false).ok);
    CHECK(has(h.said[a], "mystery-9") && !h.s.at(a).archived && h.events.empty());
    h.s.at(a).model = "opus";
    CHECK(c.start("rowan", a, false).ok);
    const SessionId b = h.add("rowan", "opus", "high");
    CHECK(!c.start("rowan", b, false).ok && has(h.said[b], "already under way"));
    // The primary conversation is one session: nothing to merge, nothing changed.
    store::MemFs fs2;
    auto st2 = openStore(fs2);
    FakeHost h2;
    h2.primary = h2.add("rowan", "opus", "high");
    merge::Coordinator c2(*st2, h2, kRankings);
    CHECK(!c2.start("rowan", h2.primary, false).ok);
    CHECK(has(h2.said[h2.primary], "The primary conversation is one session: there is nothing to merge.") && h2.events.empty());
}

// /close all: the same machine with no pass; the typed tab's model and effort; a busy session stopped first.
void coordinator_close_all() {
    store::MemFs fs;
    auto st = openStore(fs);
    FakeHost h;
    const SessionId a = h.add("rowan", "sonnet", "low");
    const SessionId b = h.add("rowan", "opus", "max", true, {"q"});
    merge::Coordinator c(*st, h, kRankings);
    SessionId made = 0;
    CHECK(c.start("rowan", a, true, &made).ok);
    CHECK(h.s.at(made).name.empty() && h.s.at(made).model == "sonnet" && h.s.at(made).effort == "low");
    CHECK(h.s.at(made).entries.front().text.rfind("Closed all: ", 0) == 0);
    CHECK(before(h.events, "stop " + std::to_string(b), "archive " + std::to_string(b)) && !h.archivedBusy);
    CHECK(!has(h.events, "pass ") && !c.phase_of("rowan").has_value() && !c.holds(made));
    CHECK(h.given[made].empty());
}

// /clear in the new session ends the merge as /close all: the pass dropped, held prompts dropped with one line,
// nothing un-archived. The person closing the pass's session is no failure either.
void coordinator_clear_and_closed_pass() {
    store::MemFs fs;
    auto st = openStore(fs);
    FakeHost h;
    const SessionId a = h.add("rowan", "opus", "high");
    merge::Coordinator c(*st, h, kRankings);
    SessionId made = 0;
    CHECK(c.start("rowan", a, false, &made).ok);
    CHECK(c.hold_prompt(made, "h1") && c.hold_prompt(made, "h2"));
    SessionId pass = 0;
    for (auto& [id, x] : h.s)
        if (x.pass) pass = id;
    CHECK(c.clear(made));
    CHECK(h.s.at(pass).archived && h.s.at(a).archived);
    CHECK(has(h.said[made], "2 prompts sent before the merge's opening were dropped by /clear."));
    CHECK(h.given[made].empty() && !c.phase_of("rowan").has_value());
    c.pass_ended(pass, true, "too late");                // a pass ending after /clear opens nothing
    CHECK(h.given[made].empty());
    CHECK(!c.clear(made));                              // no merge holds it now: /clear as ever

    FakeHost h2;
    store::MemFs fs2;
    auto st2 = openStore(fs2);
    const SessionId b = h2.add("rowan", "opus", "high");
    merge::Coordinator c2(*st2, h2, kRankings);
    SessionId made2 = 0;
    CHECK(c2.start("rowan", b, false, &made2).ok);
    SessionId pass2 = 0;
    for (auto& [id, x] : h2.s)
        if (x.pass) pass2 = id;
    c2.pass_closed(pass2);
    CHECK(h2.said[made2].empty() && h2.s.at(b).archived && !c2.phase_of("rowan").has_value());
}

// A restart mid-pass: a new coordinator over the same store takes the merge up; the old pass's session is archived,
// the pass runs again once, the opening goes once, and the held prompts once each. A restart after the opening's
// record but before its giving gives it, once.
void coordinator_survives_restarts() {
    store::MemFs fs;
    auto st = openStore(fs);
    FakeHost h;
    const SessionId a = h.add("rowan", "opus", "high", true, {"dropped one"});
    const SessionId b = h.add("rowan", "opus", "high");
    SessionId made = 0;
    {
        merge::Coordinator c(*st, h, kRankings);
        CHECK(c.start("rowan", a, false, &made).ok);
        CHECK(c.hold_prompt(made, "held across"));
    }
    SessionId oldPass = 0;
    for (auto& [id, x] : h.s)
        if (x.pass) oldPass = id;
    merge::Coordinator c(*st, h, kRankings);
    CHECK(c.resume().ok);
    CHECK(h.s.at(oldPass).archived && c.phase_of("rowan") == merge::Phase::Compacting && c.holds(made));
    c.serve();
    c.serve();
    std::vector<SessionId> passes;
    for (auto& [id, x] : h.s)
        if (x.pass) passes.push_back(id);
    CHECK(passes.size() == 2);                          // the old one, and one again
    c.pass_ended(passes.back(), true, "Summary.");
    CHECK(h.given[made].size() == 2 && h.given[made].size() == 2 && h.given[made][1] == "held across");
    // Another restart after the end: nothing is taken up, nothing given twice.
    merge::Coordinator c2(*st, h, kRankings);
    CHECK(c2.resume().ok && !c2.phase_of("rowan").has_value());
    c2.serve();
    CHECK(h.given[made].size() == 2 && h.s.at(a).archived && h.s.at(b).archived);
    // The dropped queue survives a restart into a failure: given back word for word.
    store::MemFs fs3;
    auto st3 = openStore(fs3);
    FakeHost h3;
    const SessionId x = h3.add("rowan", "opus", "high", true, {"keep me"});
    SessionId made3 = 0;
    {
        merge::Coordinator c3(*st3, h3, kRankings);
        CHECK(c3.start("rowan", x, false, &made3).ok);
    }
    merge::Coordinator c3(*st3, h3, kRankings);
    CHECK(c3.resume().ok);
    h3.refusePass = true;
    c3.serve();
    CHECK(has(h3.said[made3], "keep me") && h3.s.at(x).archived);
    // An opening kept as owed when the server stopped is given at the next start, once.
    store::MemFs fs4;
    auto st4 = openStore(fs4);
    FakeHost h4;
    const SessionId y = h4.add("rowan", "opus", "high");
    SessionId made4 = 0;
    {
        merge::Coordinator c4(*st4, h4, kRankings);
        CHECK(c4.start("rowan", y, false, &made4).ok);
    }
    // Write the record as a crash right after the opening's record would leave it.
    {
        store::Record r;
        CHECK(st4->get_into(merge::kRecordKind, "rowan:" + std::to_string(made4), r));
        std::string text(r.value.begin(), r.value.end());
        const auto swap = [&](const std::string& from, const std::string& to) {
            const auto at = text.find(from);
            CHECK(at != std::string::npos);
            if (at != std::string::npos) text.replace(at, from.size(), to);
        };
        swap("phase compacting", "phase done");
        swap("owed 0", "owed 1");
        swap("opening \n", "opening 4f50454e\n");        // "OPEN"
        CHECK(st4->transact([&](store::Transaction& tx) {
                      return tx.put(merge::kRecordKind, r.key, store::Bytes(text.begin(), text.end()));
                  }).is_ok());
    }
    merge::Coordinator c4(*st4, h4, kRankings);
    CHECK(c4.resume().ok);
    // A crash after the give but before the record said so: the record still says owed; the next start gives
    // nothing, since the host has the opening's key.
    {
        store::Record r;
        CHECK(st4->get_into(merge::kRecordKind, "rowan:" + std::to_string(made4), r));
        std::string text(r.value.begin(), r.value.end());
        const auto at = text.find("owed 0");
        CHECK(at != std::string::npos);
        if (at != std::string::npos) text.replace(at, 6, "owed 1");
        CHECK(st4->transact([&](store::Transaction& tx) {
                      return tx.put(merge::kRecordKind, r.key, store::Bytes(text.begin(), text.end()));
                  }).is_ok());
    }
    merge::Coordinator c5(*st4, h4, kRankings);
    CHECK(c5.resume().ok);
    CHECK(h4.given[made4].size() == 1 && h4.given[made4][0] == "OPENING OPEN");
}

// A record that cannot be read is left alone, never a crash; the AI may merge again.
void coordinator_skips_a_bad_record() {
    store::MemFs fs;
    auto st = openStore(fs);
    CHECK(st->transact([](store::Transaction& tx) {
                return tx.put(merge::kRecordKind, "rowan:9", store::Bytes{'x', 'y'});
            }).is_ok());
    FakeHost h;
    const SessionId a = h.add("rowan", "opus", "high");
    merge::Coordinator c(*st, h, kRankings);
    CHECK(c.resume().ok && !c.phase_of("rowan").has_value());
    CHECK(c.start("rowan", a, false).ok);
}

} // namespace

int main(int argc, char** argv) {
    for (int i = 1; i < argc; ++i)
        if (std::strcmp(argv[i], "--faulty-nostop") == 0) faultyNoStop = true;
    if (faultyNoStop) {
        // Negative control: with a stop that does nothing, a busy source is archived at work, and the check sees it.
        coordinator_merges_and_stops_busy_sources();
        std::printf(failures != 0 ? "faulty-nostop: rejected as it must be\n" : "faulty-nostop: NOT rejected\n");
        return failures != 0 ? 0 : 1;
    }
    interleave_orders_by_time_and_attributes();
    within_trims_from_the_oldest_end();
    highest_setting_and_its_refusal();
    render_is_unforgeable_and_within_is_exact();
    opening_bubble_and_lowercase();
    run_never_waits_and_never_unarchives();
    coordinator_merges_and_stops_busy_sources();
    coordinator_merge_again_takes_the_name();
    coordinator_failure_keeps_archived_and_gives_back();
    coordinator_refuses_without_changing_anything();
    coordinator_close_all();
    coordinator_clear_and_closed_pass();
    coordinator_survives_restarts();
    coordinator_skips_a_bad_record();
    if (failures != 0) {
        std::fprintf(stderr, "app_merge_test: %d check(s) failed\n", failures);
        return 1;
    }
    std::printf("app_merge_test: all passed\n");
    return 0;
}
