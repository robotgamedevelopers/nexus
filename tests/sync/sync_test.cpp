// Unit tests of the states mosh's transport carries between the window and nexus-server (src/sync): their diffs on
// random pairs from fixed seeds, the properties mosh's Transport relies on, the server's rules and the window's mirror.
// Logic only: no time, no sockets, no network, no files.
//
//   sync_test            runs every case
//   sync_test <case>     runs one

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <fstream>
#include <functional>
#include <iterator>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "credits_bubble.h"
#include "fake_mosh.h"
#include "model.h"
#include "sync/actions.h"
#include "sync/client.h"
#include "sync/codec.h"
#include "sync/formats.h"
#include "sync/tables_shared.h"
#include "sync/ai_strip.h"
#include "sync/hub.h"
#include "sync/mirror.h"
#include "sync/sessions.h"
#include "sync/tab_sessions.h"
#include "sync/wire.h"
#include "policy/stale.h"
#include "crafted_tables.h"

namespace {

using namespace nexus;
using namespace nexus::sync;
using nexus::test::FakeReceiver;
using nexus::test::FakeSender;
using nexus::test::Packet;
using nexus::test::Rng;

int failures = 0;

#define CHECK(cond)                                                                       \
    do {                                                                                  \
        if (!(cond)) {                                                                    \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                                   \
        }                                                                                 \
    } while (0)

const std::vector<std::string> kTabNames = {"ada", "bo", "cy"};

// The sessions these tests use: ada's is 1, bo's 2, cy's 3 (as ensures in that order make them); any other name 99.
SessionId sid(const std::string& name) {
    for (std::size_t i = 0; i < kTabNames.size(); ++i) {
        if (kTabNames[i] == name) {
            return i + 1;
        }
    }
    return 99;
}

SessionInfo infoOf(const std::string& name) {
    return SessionInfo{name, kDefaultHarness, {}, {}, {}};
}

Action act(ActionKind kind, SessionId session, std::string text, std::string aiName = {}) {
    Action a;
    a.kind = kind;
    a.session = session;
    a.aiName = std::move(aiName);
    a.text = std::move(text);
    return a;
}

Action numbered(std::uint64_t num, Action a) {
    a.num = num;
    return a;
}

Action ensure(std::uint64_t num, const std::string& aiName) {
    return numbered(num, act(ActionKind::Ensure, 0, "", aiName));
}

Action create(std::uint64_t num, const std::string& aiName, SessionId from) {
    return numbered(num, act(ActionKind::Create, from, "", aiName));
}

// The sessions named, made by the server's own ensures (no client counted) before a test's actions.
void withSessions(Hub& hub, const std::vector<std::string>& names) {
    for (const std::string& name : names) {
        if (!hub.apply(ensure(0, name))) {
            std::fprintf(stderr, "withSessions: no session for %s\n", name.c_str());
            ++failures;
        }
    }
}

std::string randomText(Rng& rng) {
    static const std::vector<std::string> words = {"hi", "two words", "", "a\nb", "\xc3\xa9t\xc3\xa9", "\"q\" \\"};
    std::string s = words[rng.below(words.size())];
    if (rng.chance(4))
        s += std::string(rng.below(300), 'x');
    return s;
}

// ---- up: Actions ----

Actions randomActions(Rng& rng, std::size_t n) {
    Actions a;
    for (std::size_t i = 0; i < n; ++i)
        a.add(act(rng.chance(3) ? ActionKind::Queue : ActionKind::Send, rng.below(3) + 1, randomText(rng)));
    return a;
}

void actions_numbered_from_one() {
    Actions a;
    CHECK(a.next() == 1);
    CHECK(a.add(act(ActionKind::Send, sid("ada"), "hi")) == 1);
    CHECK(a.add(act(ActionKind::Queue, sid("bo"), "later")) == 2);
    CHECK(a.next() == 3);
    CHECK(a.held().size() == 2);
    CHECK(a.held()[1].num == 2 && a.held()[1].kind == ActionKind::Queue && a.held()[1].session == 2);
}

// For random a, and b = a extended, apply(diff_from(b, a)) on a gives b; with both after the same subtraction too.
void actions_diff_apply_random_pairs() {
    for (std::uint64_t seed = 1; seed <= 300; ++seed) {
        Rng rng{seed};
        // b grows from p through a: p a prefix of a, a a prefix of b
        Actions b;
        Actions a;
        Actions p;
        const std::size_t n = rng.below(8);
        const std::size_t k = rng.below(n + 1);
        const std::size_t j = rng.below(k + 1);
        for (std::size_t i = 0; i < n; ++i) {
            if (i == j)
                p = b;
            if (i == k)
                a = b;
            b.add(act(rng.chance(3) ? ActionKind::Queue : ActionKind::Send, rng.below(3) + 1, randomText(rng)));
        }
        if (j == n)
            p = b;
        if (k == n)
            a = b;
        if (rng.chance(2)) {
            // both rationalized against the same acknowledged prefix, as mosh's sender does
            b.subtract(&p);
            a.subtract(&p);
        }
        const std::string d = b.diff_from(a);
        CHECK(d.empty() == (a == b));
        Actions c = a;
        c.apply_string(d);
        CHECK(c == b);
        CHECK(!c.compare(b));
        if (b.first() == 1) {
            Actions e;
            e.apply_string(b.init_diff());
            CHECK(e == b);
        }
    }
}

void actions_apply_is_idempotent_and_ignores_old() {
    Rng rng{7};
    Actions b = randomActions(rng, 5);
    Actions a;
    const std::string d = b.diff_from(a);
    a.apply_string(d);
    CHECK(a == b);
    a.apply_string(d);
    CHECK(a == b);
    Actions older;
    older.add(act(ActionKind::Send, sid("ada"), "x"));
    const std::string first = Actions().diff_from(Actions());
    CHECK(first.empty());
    // a diff of actions 1..2 on a state that holds 1..5: nothing changes
    Actions two;
    two.add(act(ActionKind::Send, sid("ada"), "a"));
    two.add(act(ActionKind::Send, sid("ada"), "b"));
    Actions copy = a;
    copy.apply_string(two.init_diff());
    CHECK(copy == a);
}

void actions_gap_refused() {
    Actions b;
    for (int i = 0; i < 4; ++i)
        b.add(act(ActionKind::Send, sid("ada"), std::to_string(i)));
    Actions two;
    two.add(act(ActionKind::Send, sid("ada"), "0"));
    two.add(act(ActionKind::Send, sid("ada"), "1"));
    const std::string tail = b.diff_from(two);   // actions 3 and 4
    Actions one;
    one.add(act(ActionKind::Send, sid("ada"), "0"));
    const Actions before = one;
    bool threw = false;
    try {
        one.apply_string(tail);
    } catch (const BadDiff& e) {
        threw = std::string(e.what()).find("missing") != std::string::npos;
    }
    CHECK(threw);
    CHECK(one == before);
}

void actions_subtract() {
    Actions a;
    for (int i = 0; i < 5; ++i)
        a.add(act(ActionKind::Send, sid("ada"), std::to_string(i)));
    Actions p;
    p.add(act(ActionKind::Send, sid("ada"), "0"));
    p.add(act(ActionKind::Send, sid("ada"), "1"));
    a.subtract(&p);
    CHECK(a.first() == 3 && a.next() == 6 && a.held().size() == 3 && a.held()[0].num == 3);
    a.subtract(&p);   // again: nothing more
    CHECK(a.first() == 3 && a.held().size() == 3);
    a.subtract(&a);   // itself: empty, numbers kept
    CHECK(a.first() == 6 && a.next() == 6 && a.held().empty());
    CHECK(a.add(act(ActionKind::Queue, sid("bo"), "x")) == 6);
}

void actions_diff_from_misuse_throws() {
    Actions a;
    for (int i = 0; i < 3; ++i)
        a.add(act(ActionKind::Send, sid("ada"), "x"));
    Actions b = a;
    b.subtract(&b);
    bool threw = false;
    try {
        (void)b.diff_from(Actions());   // b no longer holds 1..3
    } catch (const std::logic_error&) {
        threw = true;
    }
    CHECK(threw);
    threw = false;
    try {
        (void)Actions().diff_from(a);   // a is ahead
    } catch (const std::logic_error&) {
        threw = true;
    }
    CHECK(threw);
}

void actions_malformed_refused_unchanged() {
    Rng rng{11};
    Actions b = randomActions(rng, 4);
    const std::string d = b.init_diff();
    for (std::size_t n = 0; n < d.size(); ++n) {
        Actions a;
        a.add(act(ActionKind::Send, sid("ada"), "keep"));
        Actions before = a;
        try {
            a.apply_string(d.substr(0, n));
        } catch (const BadDiff&) {
        }
        // a cut diff either fails whole or (cut at 0 bytes) is empty: never half applied
        CHECK(a == before || n == 0);
    }
    for (std::uint64_t seed = 1; seed <= 300; ++seed) {
        Rng r{seed};
        std::string junk(r.below(40), '\0');
        for (char& c : junk)
            c = static_cast<char>(r.below(256));
        Actions a;
        const Actions before = a;
        try {
            a.apply_string(junk);
        } catch (const BadDiff&) {
            CHECK(a == before);
        }
    }
    // an unknown kind
    Actions a;
    bool threw = false;
    try {
        a.apply_string(std::string("\x01\x01\x09\x01\x00\x01x", 7));
    } catch (const BadDiff&) {
        threw = true;
    }
    CHECK(threw && a.next() == 1);
}

void applier_exactly_once() {
    Applier ap;
    auto range = [](std::uint64_t from, std::uint64_t to) {
        std::vector<Action> v;
        for (std::uint64_t n = from; n <= to; ++n)
            v.push_back(Action{n, ActionKind::Send, sid("ada"), "", std::to_string(n), {}});
        return v;
    };
    CHECK(ap.apply(range(1, 2)).size() == 2);
    CHECK(ap.apply(range(1, 2)).empty());           // again
    const auto fresh = ap.apply(range(2, 4));       // overlapping
    CHECK(fresh.size() == 2 && fresh[0].num == 3 && fresh[1].num == 4);
    std::string why;
    CHECK(ap.apply(range(6, 7), &why).empty());     // a gap: refused whole
    CHECK(ap.applied() == 4);
    CHECK(why.find("missing") != std::string::npos);
    CHECK(ap.apply(range(5, 7)).size() == 3);
    CHECK(ap.applied() == 7);
    CHECK(ap.apply({}).empty());
}

// The up direction through mosh's bookkeeping (fake_mosh.h) under loss, duplication and reordering: the server
// applies the client's actions exactly once, in order, never sees a gap, and every action arrives.
void actions_through_mosh_bookkeeping() {
    for (std::uint64_t seed = 1; seed <= 60; ++seed) {
        Rng rng{seed};
        FakeSender<Actions> client;
        FakeReceiver<Actions> server;
        Applier applier;
        std::vector<Action> made;
        std::vector<Action> applied;
        std::vector<Packet> flight;
        std::vector<std::uint64_t> acks;
        std::size_t refusals = 0;
        auto serverTakes = [&] {
            std::string why;
            for (const Action& a : applier.apply(Actions::parse(server.remoteDiff()), &why))
                applied.push_back(a);
            refusals += why.empty() ? 0 : 1;
        };
        for (int step = 0; step < 400; ++step) {
            switch (rng.below(6)) {
                case 0: {
                    const std::uint64_t n = client.current.add(act(ActionKind::Send, rng.below(3) + 1,
                        randomText(rng)));
                    made.push_back(client.current.held().back());
                    CHECK(made.back().num == n);
                    break;
                }
                case 1: flight.push_back(client.send(rng)); break;
                case 2:
                case 3:
                    if (!flight.empty()) {
                        const std::size_t i = rng.below(flight.size());
                        acks.push_back(server.receive(flight[i]));
                        if (!rng.chance(3))   // else it stays in flight: delivered again later
                            flight.erase(flight.begin() + static_cast<std::ptrdiff_t>(i));
                        serverTakes();
                    }
                    break;
                case 4:
                    if (!flight.empty())
                        flight.erase(flight.begin() + static_cast<std::ptrdiff_t>(rng.below(flight.size())));
                    break;
                default:
                    if (!acks.empty())
                        client.acknowledge(acks[rng.below(acks.size())]);   // any ack, late or out of order
                    break;
            }
        }
        // then a good network: send, deliver, acknowledge, until the server has every action
        for (int round = 0; round < 50 && applied.size() < made.size(); ++round) {
            client.acknowledge(server.receive(client.send(rng, true)));
            serverTakes();
        }
        CHECK(refusals == 0);
        CHECK(applied.size() == made.size());
        for (std::size_t i = 0; i < applied.size() && i < made.size(); ++i)
            CHECK(applied[i] == made[i]);
    }
}

// ---- down: Sessions ----

EntryRef entry(EntryKind kind, std::string text, bool closed = true) {
    return std::make_shared<const SessionEntry>(SessionEntry{kind, std::move(text), closed});
}

// The tail of the session sid(name), with name's AI.
SessionView tailFor(const std::string& name, const std::vector<EntryRef>& t, std::vector<std::string> queue, Tail tail,
                    EntryRef open = nullptr) {
    return tailOf(sid(name), infoOf(name), t, std::move(queue), tail, std::move(open));
}

// A random server history: each step appends (an entry of any kind, a tool line included), grows the open entry,
// closes it, queues, changes the session's activity or makes a session.
struct History {
    std::map<std::string, std::vector<EntryRef>> transcripts;
    std::map<std::string, std::vector<std::string>> queues;
    std::map<std::string, Activity> activities;
    Tail tail{3, 400};
    Sessions state() const {
        std::vector<SessionRef> tabs;
        for (const auto& [name, t] : transcripts) {
            SessionView v = tailFor(name, t, queues.at(name), tail);
            v.activity = activities.at(name);
            tabs.push_back(std::make_shared<const SessionView>(std::move(v)));
        }
        return Sessions(std::move(tabs));
    }
    void step(Rng& rng) {
        const std::string name = kTabNames[rng.below(3)];
        auto& t = transcripts[name];
        queues[name];
        activities[name];
        const std::size_t what = rng.below(6);
        if (what == 0 && !t.empty() && !t.back()->closed) {
            t.back() = entry(t.back()->kind, t.back()->text + randomText(rng), false);
        } else if (what == 1 && !t.empty() && !t.back()->closed) {
            t.back() = entry(t.back()->kind, t.back()->text, true);
        } else if (what == 2) {
            queues[name].push_back(randomText(rng));
        } else if (what == 3) {
            activities[name] = static_cast<Activity>(rng.below(3));
        } else {
            if (!t.empty() && !t.back()->closed) {
                t.back() = entry(t.back()->kind, t.back()->text, true);
            }
            t.push_back(entry(static_cast<EntryKind>(rng.below(4)), randomText(rng), rng.chance(3) == false));
        }
    }
};

void sessions_diff_apply_random_pairs() {
    for (std::uint64_t seed = 1; seed <= 200; ++seed) {
        Rng rng{seed};
        History h;
        std::vector<Sessions> states{Sessions()};
        const std::size_t steps = rng.below(40);
        for (std::size_t i = 0; i < steps; ++i) {
            h.step(rng);
            states.push_back(h.state());
        }
        // every pair, in both orders: mosh only diffs newer from older, but the diff holds for any two
        for (int k = 0; k < 20; ++k) {
            const Sessions& a = states[rng.below(states.size())];
            const Sessions& b = states[rng.below(states.size())];
            Sessions c = a;
            const std::string d = b.diff_from(a);
            c.apply_string(d);
            CHECK(c == b);
            CHECK(d.empty() == (a == b));
            CHECK(!b.compare(c));
            Sessions e;
            e.apply_string(b.init_diff());
            CHECK(e == b);
        }
    }
}

void sessions_open_entry_sends_only_growth() {
    std::vector<EntryRef> t = {entry(EntryKind::Person, "hi"), entry(EntryKind::AI, std::string(2000, 'a'), false)};
    const Sessions a({std::make_shared<const SessionView>(tailFor("ada", t, {}, Tail{}))});
    t.back() = entry(EntryKind::AI, std::string(2000, 'a') + "bcd", false);
    const Sessions b({std::make_shared<const SessionView>(tailFor("ada", t, {}, Tail{}))});
    // Only the three bytes it grew by, not the 2000 it held: a diff also carries schema's table of the field ids it
    // uses (about 200 bytes).
    const std::string d = b.diff_from(a);
    CHECK(d.size() < 400);
    Sessions c = a;
    c.apply_string(d);
    CHECK(c == b);
    // and a diff that claims growth from an entry this state does not hold open is refused
    Sessions closed({std::make_shared<const SessionView>(tailFor("ada",
        {entry(EntryKind::Person, "hi"), entry(EntryKind::AI, std::string(2000, 'a'), true)}, {}, Tail{}))});
    const Sessions before = closed;
    bool threw = false;
    try {
        closed.apply_string(d);
    } catch (const BadDiff&) {
        threw = true;
    }
    CHECK(threw && closed == before);
}

void sessions_diff_bounded_by_tail() {
    std::vector<EntryRef> t;
    for (int i = 0; i < 10000; ++i)
        t.push_back(entry(i % 2 ? EntryKind::AI : EntryKind::Person, "entry " + std::to_string(i) + " " +
            std::string(100, 'x')));
    const Tail tail;   // 16 entries, 16 KiB
    const Sessions b({std::make_shared<const SessionView>(tailFor("ada", t, {}, tail))});
    CHECK(b.find(sid("ada"))->first == 10000 - 16);
    CHECK(b.find(sid("ada"))->total() == 10000);
    // 16 entries of about 110 bytes, and a table of field ids in format 4 (about 200 bytes once per diff, sessions_
    // open_entry_sends_only_growth)
    const std::size_t bound = 16 * 120 + 400;
    const std::string fromEmpty = b.init_diff();
    CHECK(fromEmpty.size() < bound);
    // far behind: the tail, not the history
    std::vector<EntryRef> old(t.begin(), t.begin() + 10);
    const Sessions a({std::make_shared<const SessionView>(tailFor("ada", old, {}, tail))});
    CHECK(b.diff_from(a).size() < bound);
    // the byte budget: entries of 6000 bytes, at most 16 KiB, so two; the newest whole even when larger
    std::vector<EntryRef> big = {entry(EntryKind::AI, std::string(6000, 'a')),
        entry(EntryKind::AI, std::string(6000, 'b')), entry(EntryKind::AI, std::string(6000, 'c'))};
    CHECK(tailFor("ada", big, {}, tail).entries.size() == 2);
    std::vector<EntryRef> huge = {entry(EntryKind::AI, "x"), entry(EntryKind::AI, std::string(40000, 'h'))};
    CHECK(tailFor("ada", huge, {}, tail).entries.size() == 1);
    CHECK(tailFor("ada", {}, {}, tail).entries.empty());
    CHECK(tailFor("ada", {}, {}, tail).first == 0);
}

void sessions_copy_is_cheap_and_shared() {
    std::vector<EntryRef> t = {entry(EntryKind::Person, "hi")};
    const Sessions a({std::make_shared<const SessionView>(tailFor("ada", t, {"q"}, Tail{}))});
    const Sessions b = a;
    CHECK(&a.sessions() == &b.sessions());   // one shared list
    CHECK(a == b);
    CHECK(b.diff_from(a).empty());
}

void sessions_removed_tab() {
    const Sessions a({std::make_shared<const SessionView>(tailFor("ada", {entry(EntryKind::Person, "x")}, {}, Tail{})),
        std::make_shared<const SessionView>(tailFor("bo", {}, {}, Tail{}))});
    const Sessions b({std::make_shared<const SessionView>(tailFor("bo", {}, {}, Tail{}))});
    Sessions c = a;
    c.apply_string(b.diff_from(a));
    CHECK(c == b);
    CHECK(c.find(sid("ada")) == nullptr);
}

void sessions_malformed_refused_unchanged() {
    Rng rng{3};
    History h;
    for (int i = 0; i < 20; ++i)
        h.step(rng);
    const Sessions b = h.state();
    const std::string d = b.init_diff();
    for (std::size_t n = 1; n < d.size(); ++n) {
        Sessions a;
        bool threw = false;
        try {
            a.apply_string(d.substr(0, n));
        } catch (const BadDiff&) {
            threw = true;
        }
        CHECK(threw);
        CHECK(a == Sessions());
    }
    for (std::uint64_t seed = 1; seed <= 300; ++seed) {
        Rng r{seed};
        std::string junk(1 + r.below(60), '\0');
        for (char& c : junk)
            c = static_cast<char>(r.below(256));
        Sessions a = b;
        try {
            a.apply_string(junk);
        } catch (const BadDiff&) {
            CHECK(a == b);
        }
    }
    // a diff whose entry numbers run past 2^64 - 1, as schema's table: well formed, and refused for what it says, not
    // read as no entries
    {
        const std::string bytes = synctest::craftedOverflowDiff();
        CHECK(!bytes.empty());
        Sessions a = b;
        bool threw = false;
        try {
            a.apply_string(bytes);
        } catch (const BadDiff& x) {
            threw = std::string(x.what()).find("past the last entry number") != std::string::npos;
        }
        CHECK(threw && a == b);
    }
    // a diff applied to a state other than the one it is from: refused, unchanged, when it keeps what that state lacks
    std::size_t refused = 0;
    for (std::uint64_t seed = 1; seed <= 50; ++seed) {
        Rng r{seed};
        History hist;
        for (int i = 0; i < 25; ++i)
            hist.step(r);
        const Sessions mid = hist.state();
        for (int i = 0; i < 5; ++i)
            hist.step(r);
        const Sessions later = hist.state();
        Sessions other;
        try {
            other.apply_string(later.diff_from(mid));
            CHECK(other == later);   // the diff happened to keep nothing
        } catch (const BadDiff&) {
            CHECK(other == Sessions());
            ++refused;
        }
    }
    CHECK(refused > 0);
}

// The down direction through mosh's bookkeeping: the window's state ends equal to the server's, and every state it
// held on the way was one the server had.
void sessions_through_mosh_bookkeeping() {
    for (std::uint64_t seed = 1; seed <= 40; ++seed) {
        Rng rng{seed};
        History h;
        FakeSender<Sessions> server;
        FakeReceiver<Sessions> client;
        std::vector<Sessions> had{Sessions()};
        std::vector<Packet> flight;
        std::vector<std::uint64_t> acks;
        for (int step = 0; step < 300; ++step) {
            switch (rng.below(6)) {
                case 0:
                    h.step(rng);
                    server.current = h.state();
                    had.push_back(server.current);
                    break;
                case 1: flight.push_back(server.send(rng)); break;
                case 2:
                case 3:
                    if (!flight.empty()) {
                        const std::size_t i = rng.below(flight.size());
                        acks.push_back(client.receive(flight[i]));
                        if (!rng.chance(3))
                            flight.erase(flight.begin() + static_cast<std::ptrdiff_t>(i));
                        bool known = false;
                        for (const Sessions& t : had) {
                            known = known || t == client.latest();
                        }
                        CHECK(known);
                    }
                    break;
                case 4:
                    if (!flight.empty())
                        flight.erase(flight.begin() + static_cast<std::ptrdiff_t>(rng.below(flight.size())));
                    break;
                default:
                    if (!acks.empty())
                        server.acknowledge(acks[rng.below(acks.size())]);
                    break;
            }
        }
        for (int round = 0; round < 10; ++round)
            server.acknowledge(client.receive(server.send(rng, true)));
        CHECK(client.latest() == server.current);
    }
}

// ---- the server's rules ----

void hub_send_and_queue() {
    MemoryStore store;
    Hub hub(store);
    withSessions(hub, {"ada"});
    CHECK(hub.apply(Action{1, ActionKind::Send, sid("ada"), "", "hello", {}}));
    CHECK(hub.apply(Action{2, ActionKind::Queue, sid("ada"), "", "later", {}}));
    const SessionView* t = hub.state().find(sid("ada"));
    CHECK(t != nullptr && t->entries.size() == 2 && t->first == 0);
    CHECK(t->entries[0]->kind == EntryKind::Person && t->entries[0]->text == "hello" && t->entries[0]->closed);
    CHECK(t->entries[1]->kind == EntryKind::AI && t->entries[1]->text == kReceived);
    CHECK(t->queue == std::vector<std::string>{"later"});
    // The first prompt names the session (SessionInfo promptName); nothing else of its info moves.
    auto named = infoOf("ada");
    named.promptName = "hello";
    named.stopGeneration = 1;
    CHECK(t->info == named);
    CHECK(hub.state().find(sid("bo")) == nullptr);
    const auto epoch = t->info.contextEpoch;
    for (unsigned i = 0; i < 300; ++i)
        CHECK(hub.apply(Action{i + 3, ActionKind::Send, sid("ada"), "", std::to_string(i), {}}));
    std::uint64_t offset = 0;
    while (offset < hub.state().find(sid("ada"))->total()) {
        Sessions decoded;
        decoded.apply_string(hub.historyPage(sid("ada"), epoch, offset).init_diff());
        const auto* page = decoded.find(sid("ada"));
        CHECK(page && page->first == offset && !page->entries.empty() && page->entries.size() <= 256);
        if (!page || page->entries.empty()) break;
        for (const auto& entry : page->entries) CHECK(*entry == *store.find(sid("ada"))->transcript[offset++]);
    }
    CHECK(hub.historyPage(sid("ada"), epoch + 1, 0).sessions().empty());
}

void hub_primary_requires_an_installer_binding() {
    MemoryStore store;
    Hub hub(store);
    std::string why;
    const SessionInfo binding{"@primary", "claude", "work", {}, {}, std::string(32, 'a')};
    CHECK(!hub.ensurePrimary(binding, &why));  // no authoritative registry yet

    accounts::Registry registry;
    registry.accounts = {{"work", "claude"}, {"metered", "claude", accounts::Billing::Api}};
    CHECK(hub.useAccounts(registry, nullptr).empty());
    CHECK(!hub.apply(create(1, "@primary", 0), &why, "window"));
    CHECK(!hub.apply(ensure(2, "@primary"), &why, "window"));
    CHECK(store.applied("window") == 2);
    const std::vector<SessionInfo> invalid = {
        {"named", "claude", "work", {}, {}, binding.instance},
        {"@primary", "claude", "missing", {}, {}, binding.instance},
        {"@primary", "codex", "work", {}, {}, binding.instance},
        {"@primary", "claude", "metered", {}, {}, binding.instance},
        {"@primary", "claude", "work", {}, {}, "invalid-key"},
    };
    for (const auto& rejected : invalid) {
        why.clear();
        CHECK(!hub.ensurePrimary(rejected, &why));
        CHECK(!why.empty());
    }
    CHECK(!hub.primarySession() && store.size() == 0);
    CHECK(hub.state().aisKnown() && hub.state().ais().empty());
}

void hub_primary_session() {
    MemoryStore store;
    accounts::Registry registry;
    registry.accounts = {{"work", "claude"}, {"other", "claude"}};
    const SessionInfo work{"@primary", "claude", "work", {}, {}, std::string(32, 'a')};
    std::string why;
    SessionId original = 0;
    {
        Hub hub(store);
        CHECK(hub.useAccounts(registry, nullptr).empty());
        CHECK(!hub.signedIn().contains("work"));
        CHECK(hub.ensurePrimary(work, &why)); // opening the chat does not require a completed sign-in
        original = hub.primarySession().value_or(0);
        CHECK(original != 0 && hub.isPrimary(original));
        CHECK(hub.ensurePrimary(work, &why));
        CHECK(store.size() == 1 && hub.primarySession() == original);
        CHECK(hub.state().aisKnown() && hub.state().ais().empty());
        hub.reportSignedIn("work", true);
        CHECK(hub.apply(numbered(1, act(ActionKind::Send, original, "before restart")), &why, "window"));
    }

    Hub restarted(store);
    restarted.useAccounts(registry, nullptr);
    CHECK(!restarted.primarySession() && !restarted.isPrimary(original));
    CHECK(!restarted.state().find(original));
    CHECK(!restarted.apply(numbered(2, act(ActionKind::Send, original, "still dormant")), &why, "window"));
    CHECK(restarted.ensurePrimary(work, &why) && restarted.primarySession() == original);
    const auto* restored = store.find(original);
    CHECK(restored && restored->info.account == "work" && restored->info.instance == work.instance);
    CHECK(restored && !restored->transcript.empty() && restored->transcript.front()->text == "before restart");
    if (!restored) return;
    const auto transcript = restored->transcript;

    auto other = work;
    other.account = "other";
    CHECK(restarted.ensurePrimary(other, &why));
    const auto second = restarted.primarySession().value_or(0);
    CHECK(second != 0 && second != original && restarted.isPrimary(second));
    CHECK(!restarted.isPrimary(original) && !restarted.state().find(original));
    CHECK(!restarted.apply(numbered(3, act(ActionKind::Send, original, "wrong account")), &why, "window"));
    CHECK(store.find(original)->transcript == transcript);
    CHECK(store.find(second) && store.find(second)->transcript.empty());
    CHECK(restarted.state().ais().empty());

    other.instance = std::string(32, 'b');
    CHECK(restarted.ensurePrimary(other, &why));
    const auto third = restarted.primarySession().value_or(0);
    CHECK(third != 0 && third != second && !restarted.state().find(second));
    restarted.clearPrimary();
    CHECK(!restarted.primarySession() && !restarted.isPrimary(third) && !restarted.state().find(third));
    CHECK(!restarted.apply(numbered(4, act(ActionKind::Queue, third, "cleared")), &why, "window"));
    CHECK(store.find(third) && store.find(third)->queue.empty());

    CHECK(restarted.ensurePrimary(work, &why) && restarted.primarySession() == original);
    CHECK(store.size() == 3 && store.find(original)->transcript == transcript);

    std::vector<std::string> report;
    registry.accounts.front().label = "Renamed subscription";
    CHECK(restarted.applyAccounts(registry, "account label changed", &report));
    CHECK(restarted.primarySession() == original && store.find(original)->info.account == "work");
    registry.accounts.erase(registry.accounts.begin());
    CHECK(restarted.applyAccounts(registry, "subscription removed", &report));
    CHECK(!restarted.isPrimary(original) && !restarted.state().find(original));
    CHECK(!restarted.apply(numbered(5, act(ActionKind::Send, original, "removed account")), &why, "window"));
    CHECK(store.find(original)->transcript == transcript);
}

void hub_limits() {
    MemoryStore store;
    Limits limits;
    limits.text = 10;
    limits.sessions = 2;
    Hub hub(store, limits);
    withSessions(hub, {"ada", "bo"});
    std::string why;
    CHECK(!hub.apply(Action{1, ActionKind::Send, sid("ada"), "", std::string(11, 'x'), {}}, &why));
    CHECK(why.find("limit") != std::string::npos);
    CHECK(hub.state().find(sid("ada"))->entries.back()->kind == EntryKind::Notice);
    CHECK(!hub.apply(Action{2, ActionKind::Send, sid("ada"), "", " \t\n", {}}, &why));
    CHECK(!hub.apply(Action{3, ActionKind::Queue, sid("ada"), "", std::string(11, 'x'), {}}, &why));
    CHECK(why.find("limit") != std::string::npos);  // one prompt past the text limit: refused, queued or sent
    CHECK(hub.apply(Action{4, ActionKind::Queue, sid("ada"), "", "123456", {}}));
    CHECK(hub.apply(Action{5, ActionKind::Queue, sid("ada"), "", "1234567", {}}));
    CHECK(hub.apply(Action{6, ActionKind::Queue, sid("ada"), "", "12345", {}}));
    CHECK(hub.apply(Action{7, ActionKind::Queue, sid("ada"), "", "1", {}}));
    CHECK(hub.state().find(sid("ada"))->queue.size() == 4);   // no limit on how many wait, nor on their total size
    CHECK(hub.apply(Action{8, ActionKind::Send, sid("bo"), "", "hi", {}}));
    // a third session: refused, and none made
    CHECK(!hub.apply(ensure(9, "cy"), &why));
    CHECK(why.find("limit") != std::string::npos);
    CHECK(!hub.apply(create(10, "ada", 0), &why));
    CHECK(why.find("limit") != std::string::npos);
    CHECK(store.size() == 2 && store.nextId() == 3 && hub.state().sessions().size() == 2);
}

void hub_shares_untouched_sessions() {
    MemoryStore store;
    Hub hub(store);
    withSessions(hub, {"ada", "bo"});
    hub.apply(Action{1, ActionKind::Send, sid("ada"), "", "a", {}});
    hub.apply(Action{2, ActionKind::Send, sid("bo"), "", "b", {}});
    const Sessions before = hub.state();
    hub.apply(Action{3, ActionKind::Send, sid("bo"), "", "c", {}});
    CHECK(before.find(sid("ada")) == hub.state().find(sid("ada")));
    CHECK(before.find(sid("bo")) != hub.state().find(sid("bo")));
}

// The hub's states share one list of AIs: a session's change copies none of it, an applied registry whose AIs
// are the same keeps it, and only a change of the AIs sets another (Hub::refresh, stateAIs).
void hub_keeps_one_ais_list() {
    MemoryStore store;
    Hub hub(store);
    accounts::Registry r;
    r.accounts = {{"work", "fake"}};
    r.ais = {{"ada", {"work"}, ""}, {"bo", {"work"}, ""}};
    CHECK(hub.useAccounts(r, nullptr).empty());
    withSessions(hub, {"ada", "bo"});
    const auto list = hub.state().aisList();
    CHECK(hub.state().aisKnown() && list->size() == 2);
    hub.apply(Action{1, ActionKind::Send, sid("ada"), "", "a", {}});
    hub.apply(Action{2, ActionKind::Queue, sid("bo"), "", "b", {}});
    CHECK(hub.state().aisList() == list);
    accounts::Registry more = r;
    more.accounts.push_back({"home", "fake"});
    std::vector<std::string> report;
    CHECK(hub.applyAccounts(more, "an account added", &report));
    CHECK(hub.state().aisList() == list);
    accounts::Registry fewer = more;
    fewer.ais.pop_back();
    CHECK(hub.applyAccounts(fewer, "bo taken out", &report));
    CHECK(hub.state().aisList() != list && hub.state().ais().size() == 1);
    const auto after = hub.state().aisList();
    hub.apply(Action{3, ActionKind::Send, sid("ada"), "", "c", {}});
    CHECK(hub.state().aisList() == after);
}

// A responder that records what reaches it: a send gives the prompt and the placeholder reply, a queue the prompt at
// the queue's end and, when `deliver` is set, the oldest taken at once (as a free AI does).
class RecordingResponder : public Responder {
public:
    SessionInfo defaults(const std::string& aiName) const override {
        return SessionInfo{aiName, "harness-" + aiName, "acct", "m0", "e0"};
    }
    std::vector<SessionChange> send(SessionId, const std::string& prompt) override {
        return {SessionChange{entry(EntryKind::Person, prompt), {}},
                SessionChange{entry(EntryKind::AI, kReceived), {}}};
    }
    std::vector<SessionChange> queue(SessionId, const std::string& prompt) override {
        std::vector<SessionChange> out = {SessionChange{nullptr, prompt}};
        if (deliver) {
            out.push_back(takeQueued());
            out.push_back(SessionChange{entry(EntryKind::Person, prompt), {}});
        }
        return out;
    }
    // As the drivers do: a stop acts only once the store took the step (sent).
    std::vector<SessionChange> stop(SessionId id) override {
        pending = id;
        return {};
    }
    void sent(SessionId id, bool committed) override {
        sentTo.push_back(std::to_string(id) + (committed ? " committed" : " not committed"));
        if (committed && pending == id) {
            stopped.push_back(id);
        }
        pending = 0;
    }
    void configured(SessionId id, const SessionInfo& info) override {
        configuredTo.push_back({id, info});
    }
    void accountSwitched(SessionId id) override {
        switchedTo.push_back(id);
        // Always after configured() for the same session, which gave its supervisor the new account first.
        CHECK(!configuredTo.empty() && configuredTo.back().first == id);
    }
    std::vector<SessionId> switchedTo;
    bool deliver = false;
    SessionId pending = 0;
    std::vector<SessionId> stopped;
    std::vector<std::string> sentTo;
    std::vector<std::pair<SessionId, SessionInfo>> configuredTo;
};

// /model, /effort and /account are the session's own (Glenn, 2026-12-05: "it should go without saying, but stuff like
// "/model" and "/effort" and "/account" are specific only to the tab and session that they are entered into OK?"):
// each changes the one session it was typed in. Another session of the same AI, a session of another AI, the AI's
// default account (ais.json's preferred), the drivers of other sessions, and a session made later with no source keep
// theirs; a session made later from another session (Command-N) copies that session's. Plants: write the AI's default
// on a switch (Hub::set); configure every session of the AI (Responder::configured).
void settings_are_the_sessions_own() {
    class CatalogResponder : public RecordingResponder {
        std::string catalog(const SessionInfo&) const override {
            return R"({"default":"m0","models":{"m0":["low"],"m1":["high","low"],"m2":[]}})";
        }
    } responder;
    MemoryStore store;
    Hub hub(store, Limits{}, &responder, [] { return std::string(); });
    nexus::accounts::Registry registry;
    registry.accounts = {{"one", "claude"}, {"two", "claude"}};
    registry.ais = {{"ada", {"one", "two"}, "one"}, {"bea", {"one", "two"}, "one"}};
    hub.useAccounts(registry, nullptr);
    hub.reportSignedIn("one", true);
    hub.reportSignedIn("two", true);
    withSessions(hub, {"ada", "bea"});
    CHECK(hub.apply(create(0, "ada", 0)));                 // ada's second session, made from nothing
    const SessionId mine = 1, sibling = 3, other = 2;
    CHECK(store.find(sibling) && store.find(sibling)->info.aiName == "ada" && store.find(other)->info.aiName == "bea");
    for (const SessionId id : {mine, sibling, other}) CHECK(store.find(id)->info.account == "one");
    const SessionInfo siblingWas = store.find(sibling)->info, otherWas = store.find(other)->info;
    const auto untouched = [&] {
        return store.find(sibling)->info == siblingWas && store.find(other)->info == otherWas;
    };
    const auto configuredOnlyMine = [&] {
        for (const auto& [id, info] : responder.configuredTo)
            if (id != mine) return false;
        return true;
    };
    responder.configuredTo.clear();
    // /model: this session alone.
    CHECK(hub.apply(act(ActionKind::Send, mine, "/model m1 high")));
    CHECK(store.find(mine)->info.model == "m1" && store.find(mine)->info.effort == "high");
    CHECK(untouched() && configuredOnlyMine());
    // /effort: this session alone.
    CHECK(hub.apply(act(ActionKind::Send, mine, "/effort low")));
    CHECK(store.find(mine)->info.effort == "low");
    CHECK(untouched() && configuredOnlyMine());
    // /account (and the picker, which sends the same action for the tab's own session): this session alone. The AI's
    // default account stays as ais.json has it, and only this session is told to go on on the new account.
    CHECK(hub.apply(act(ActionKind::SetAccount, mine, "two")));
    CHECK(store.find(mine)->info.account == "two");
    CHECK(untouched() && configuredOnlyMine());
    CHECK(responder.switchedTo == std::vector<SessionId>{mine});
    CHECK(hub.accounts() && hub.accounts()->aiNamed("ada")->preferred == "one");
    // The relative form (/account next) likewise.
    CHECK(hub.apply(act(ActionKind::SetAccount, mine, "+next")));
    CHECK(store.find(mine)->info.account == "one" && untouched() && configuredOnlyMine());
    CHECK(hub.apply(act(ActionKind::SetAccount, mine, "two")));
    // A session made later from nothing takes the AI's defaults, not what this session was set to.
    const auto before = store.ids().size();
    CHECK(hub.apply(create(0, "ada", 0)));
    const SessionId later = store.ids().back();
    CHECK(store.ids().size() == before + 1 && later != mine);
    CHECK(store.find(later)->info.account == "one" && store.find(later)->info.model == siblingWas.model &&
          store.find(later)->info.effort == siblingWas.effort);
    // Command-N from the sibling copies the sibling's settings; from this session, this session's.
    CHECK(hub.apply(create(0, "ada", sibling)));
    const SessionId fromSibling = store.ids().back();
    CHECK(store.find(fromSibling)->info.account == "one" && store.find(fromSibling)->info.model == siblingWas.model);
    CHECK(hub.apply(create(0, "ada", mine)));
    const SessionId fromMine = store.ids().back();
    CHECK(store.find(fromMine)->info.account == "two" && store.find(fromMine)->info.model == "m1" &&
          store.find(fromMine)->info.effort == "low");
    CHECK(untouched() && store.find(mine)->info.account == "two");
}

void conversation_commands() {
    class CatalogResponder : public RecordingResponder {
        std::string catalog(const SessionInfo&) const override {
            return R"({"default":"m0","models":{"m0":["low"],"m1":["high"],"m2":[],"x-6.2-astra":["high"],"x-6.10-astra":["high"],"vendor-opus-4-8":["low"]}})";
        }
    } responder;
    MemoryStore store;
    std::string applied;
    Hub hub(store, Limits{}, &responder, [&] { return applied; });
    withSessions(hub, {"ada", "bea"});
    const auto send = [&](const char* command) { return hub.apply(act(ActionKind::Send, 1, command)); };
    CHECK(send("/model"));
    CHECK(store.find(1)->transcript.back()->text.find("` m0 ` **(current)**") != std::string::npos);
    CHECK(send("/model astra high") && store.find(1)->info.model == "x-6.10-astra" && store.find(1)->info.effort == "high");
    CHECK(send("/model opus low") && store.find(1)->info.model == "vendor-opus-4-8");
    CHECK(send("/model m1 low") && store.find(1)->info.model != "m1");
    CHECK(send("/model m1 high") && store.find(1)->info.model == "m1" && store.find(1)->info.effort == "high");
    CHECK(send("/info") && store.find(1)->transcript.back()->text.find("**AI:** ada") != std::string::npos);
    CHECK(store.find(1)->transcript.back()->text.find("Pronouns:") == std::string::npos);
    CHECK(send("/model m1") && store.find(1)->info.model == "m1");
    CHECK(send("/effort high") && store.find(1)->info.effort == "high");
    CHECK(send("/effort low") && store.find(1)->info.effort == "high");
    // A model the harness lists with no effort levels says so, rather than that the harness reported none.
    const auto said = [&](const char* text) { return store.find(1)->transcript.back()->text.starts_with(text); };
    CHECK(send("/model m2 high") && store.find(1)->info.model == "m1" && said("m2 has no effort levels in "));
    CHECK(send("/model m2") && store.find(1)->info.model == "m2" && store.find(1)->info.effort.empty());
    CHECK(send("/effort high") && store.find(1)->info.effort.empty() && said("m2 has no effort levels in "));
    CHECK(send("/model m1 high") && store.find(1)->info.model == "m1" && store.find(1)->info.effort == "high");
    CHECK(send("remember me"));
    CHECK(send("/compact") && store.find(1)->driver.summary);
    DriverState busy = store.find(1)->driver;
    busy.openTurn = 7;
    busy.nextTurn = 8;
    busy.waiting = {"waiting"};
    busy.continuationPrompt = "old continuation";
    CHECK(store.commit(1, {{nullptr, {}, busy}, {nullptr, "queued"}}, "", 0, nullptr));
    CHECK(!send("/compact") && store.find(1)->driver.openTurn == 7);
    CHECK(send("/clear"));
    CHECK(store.find(1)->queue.empty() && store.find(1)->driver.waiting.empty());
    CHECK(store.find(1)->driver.openTurn == 0 && store.find(1)->driver.nextTurn == 8);
    CHECK(store.find(1)->driver.continuationPrompt.empty());
    CHECK(store.find(1)->transcript.empty());
    CHECK(hub.state().find(1)->entries.empty());
    CHECK(store.find(1)->info.contextEpoch == 1 && !store.find(1)->driver.summary);
    CHECK(store.find(1)->info.model == "m1" && store.find(1)->info.effort == "high");
    CHECK(store.find(2)->info.contextEpoch == 0 && store.find(2)->transcript.empty());
    // No subscription bound: no percentage known, so the usage card shows nothing (AGENTS.md "The usage card").
    {
        const auto before = store.find(1)->transcript.size();
        CHECK(send("/usage") && store.find(1)->transcript.size() == before);
    }
    // /agents (Glenn, 2026-12-05): the agents the bar draws, the AI's own turn first with the session's model and effort
    // (m1, high), then each child as its driver reported it; a row per model, most agents first and then by name; a
    // column per effort level, low to high, then one for an effort not reported; a bold Total row, its count
    // highlighted. Nothing at work: one line.
    CHECK(send("/agents") && store.find(1)->transcript.back()->text == "No agents at work");
    CHECK(hub.setActivity(1, Activity::Working, 7));
    hub.setChildren(1, 6, {}, {"claude-opus-5-5", "claude-opus-5-5", "claude-sonnet-5-5", "", "grok-4", "claude-opus-5-5"},
        {"high", "medium", "low", "", "", "medium"});
    CHECK(send("/agents"));
    CHECK(store.find(1)->transcript.back()->text ==
        "| Model | Agents | low | medium | high | \u2014 |\n"
        "|:--|:-:|:-:|:-:|:-:|:-:|\n"
        "| Opus 5.5 | 3 |  | 2 | 1 |  |\n"
        "| Sonnet 5.5 | 1 | 1 |  |  |  |\n"
        "| grok-4 | 1 |  |  |  | 1 |\n"
        "| m1 | 1 |  |  | 1 |  |\n"
        "| \u2014 | 1 |  |  |  | 1 |\n"
        "| **Total** | ==**7**== | **1** | **2** | **2** | **2** |");
    // No effort reported by any: no effort column; equal counts by name, so two asks give the same order.
    hub.setChildren(1, 2, {}, {"grok-4", "grok-3"}, {});
    CHECK(hub.setActivity(1, Activity::Working, 2));
    CHECK(send("/agents"));
    CHECK(store.find(1)->transcript.back()->text ==
        "| Model | Agents |\n|:--|:-:|\n| grok-3 | 1 |\n| grok-4 | 1 |\n| **Total** | ==**2**== |");
    CHECK(hub.setActivity(1, Activity::Idle, 0));
    hub.setChildren(1, 0, {});
    // Default session model/effort on session 2 (never set with /model or /effort) resolves against the catalog, and
    // child counts above 64 (and above 1024) never turn overflow children into parent rows.
    {
        class MuseCatalogResponder : public RecordingResponder {
            std::string catalog(const SessionInfo& info) const override {
                if (info.harness == "muse")
                    return R"({"order":["muse-wonder-1.0","muse-spark-1.3"],"models":{"muse-wonder-1.0":["minimal","low","medium","high","xhigh","max"],"muse-spark-1.3":["minimal","low","medium","high","xhigh","max"]}})";
                return R"({"order":["gemini-4-neon","gemini-4-carbon","gemini-4-hydrogen"],"models":{"gemini-4-neon":["low","medium","high","xhigh"],"gemini-4-carbon":["low","medium","high"],"gemini-4-hydrogen":["low","medium","high","xhigh"]},"default_efforts":{"gemini-4-neon":"high","gemini-4-carbon":"high","gemini-4-hydrogen":"high"}})";
            }
        } museResp;
        MemoryStore mStore;
        SessionInfo museInfo;
        museInfo.aiName = "ada";
        museInfo.harness = "muse";
        CHECK(mStore.commit(1, {infoChange(museInfo)}, "", 0, nullptr));
        SessionInfo agyInfo;
        agyInfo.aiName = "bea";
        agyInfo.harness = "antigravity";
        agyInfo.model = "gemini";
        CHECK(mStore.commit(2, {infoChange(agyInfo)}, "", 0, nullptr));
        Hub mHub(mStore, Limits{}, &museResp);

        // Muse session with empty model/effort + 100 Spark children (> 64).
        CHECK(mHub.setActivity(1, Activity::Working, 101));
        mHub.setChildren(1, 100, {}, std::vector<std::string>(100, "muse-spark-1.3"),
            std::vector<std::string>(100, "medium"));
        CHECK(mHub.apply(act(ActionKind::Send, 1, "/agents")));
        CHECK(mStore.find(1)->transcript.back()->text ==
            "| Model | Agents | medium | high |\n"
            "|:--|:-:|:-:|:-:|\n"
            "| muse-spark-1.3 | 100 | 100 |  |\n"
            "| muse-wonder-1.0 | 1 |  | 1 |\n"
            "| **Total** | ==**101**== | **100** | **1** |");

        // Antigravity session with family prefix "gemini" + 1050 Hydrogen children (> 1024): 1 parent, 1024 named, 26 overflow.
        CHECK(mHub.setActivity(2, Activity::Working, 1051));
        mHub.setChildren(2, 1050, {}, std::vector<std::string>(1024, "gemini-4-hydrogen"),
            std::vector<std::string>(1024, "high"));
        CHECK(mHub.apply(act(ActionKind::Send, 2, "/agents")));
        CHECK(mStore.find(2)->transcript.back()->text ==
            "| Model | Agents | high | \u2014 |\n"
            "|:--|:-:|:-:|:-:|\n"
            "| gemini-4-hydrogen | 1024 | 1024 |  |\n"
            "| \u2014 | 26 |  | 26 |\n"
            "| gemini-4-neon | 1 | 1 |  |\n"
            "| **Total** | ==**1051**== | **1025** | **26** |");
    }
    // A harness's command that buys usage or turns extra usage on is answered here, never handed to the AI (Glenn,
    // 2026-12-03: "Just don't allow *buying it* from inside nexus OK").
    for (const char* buy : {"/extra-usage", "/upgrade max", "/Buy", "  /top-up 20"}) {
        const std::size_t before = store.find(1)->transcript.size();
        CHECK(send(buy) && store.find(1)->transcript.size() == before + 1);
        CHECK(store.find(1)->transcript.back()->kind == EntryKind::Notice);
        CHECK(store.find(1)->transcript.back()->text.starts_with("nexus never buys usage"));
    }
    nexus::accounts::Registry registry;
    registry.accounts = {{"one", "codex"}, {"two", "claude"}, {"three", "claude"}};
    registry.ais = {{"ada", {"three", "two"}, "three"}, {"bea", {"one"}, "one"}};
    hub.useAccounts(registry, nullptr);
    hub.reportSignedIn("three", true);
    hub.reportSignedIn("one", true);
    CHECK(hub.apply(act(ActionKind::SetAccount, 1, "three")));
    CHECK(hub.apply(act(ActionKind::SetAccount, 2, "one")));
    CHECK(store.find(1)->info.account == "three" && store.find(2)->info.account == "one");
    // The person's switch is an ask for the new account's credits (Glenn, 2026-12-01); here neither set is a switch:
    // bea's session landed on one when the accounts came (an account never refused counts as signed in,
    // Hub::refused_), and three, a Claude slot with no email, has no lookup at a switch (sync_unit_credit_checks has
    // the asks at a real switch).
    CHECK(hub.takeUsageAsked().empty());
    hub.setVerifiedQuota("one", 100, -1, 27, true);
    hub.reportQuota("two", 10080, 1);
    hub.reportQuota("three", 10080, 37);
    hub.reportQuota("three", 10080, 82, "Fable");
    applied = std::string(NEXUS_SYNC_FIXTURES) + "/forwarding-server.json";
    const auto siblingSize = store.find(2)->transcript.size();
    // The locked usage card (AGENTS.md "The usage card"; owner, 2026-12-08): Claude's is "Weekly x% used" and its Fable
    // window when supplied, and nothing else: no context, tokens, cost or API-rate line.
    hub.setSessionUsage(1, SessionUsage{42000, 1000000, 14, 1100, 760600, 0, true, 27.64});
    CHECK(send("/usage"));
    const auto summary = store.find(1)->transcript.back()->text;
    CHECK(summary == "**Usage**\nWeekly 37% used\nFable 82% used");
    CHECK(store.find(2)->transcript.size() == siblingSize);
    // Only the account the person asked about is looked up: "one" (signed in, used by another session) and "two" (not
    // signed in) are not, and nothing is asked again until the person asks again (the owner, 2026-11-30).
    CHECK(hub.takeUsageAsked() == std::set<std::string>{"three"} && hub.takeUsageAsked().empty());
    // Codex: one line, the most used of its windows (weekly 100%, five-hour 27%), with credits on: no API-rate line.
    CHECK(hub.apply(act(ActionKind::Queue, 2, "/usage")));
    CHECK(store.find(2)->transcript.back()->text == "**Usage**\nUsage 100% used");
    CHECK(store.find(2)->queue.empty());
    // A usage-limit stop leaves a 100%-used mark (window 0), which Claude's card never shows.
    hub.setVerifiedQuota("three", 10, -1, -1, true);
    hub.reportQuota("three", 0, 100);
    CHECK(send("/usage") && store.find(1)->transcript.back()->text == "**Usage**\nWeekly 10% used");
    hub.reportQuota("three", 10080, 100);
    CHECK(send("/usage") && store.find(1)->transcript.back()->text == "**Usage**\nWeekly 100% used");
    // No reading for a window (here Fable, -1: Claude leaves it out while the session runs another model) has no row.
    CHECK(store.find(1)->transcript.back()->text.find("Fable") == std::string::npos);
    // A per-model window shows by the name it arrives with, after Weekly: nothing is looked for by name.
    hub.reportQuota("three", 10080, 30, "Nimbus");
    CHECK(send("/usage") && store.find(1)->transcript.back()->text == "**Usage**\nWeekly 100% used\nNimbus 30% used");
    hub.setVerifiedQuota("one", 50, -1, 27, true);
    CHECK(hub.apply(act(ActionKind::Send, 2, "/usage")));
    CHECK(store.find(2)->transcript.back()->text == "**Usage**\nUsage 50% used");
}

// /usage for the ACP harnesses (server/conversation.star, the locked card): Grok's and Antigravity's card is the one
// line "Usage x% used"; an account with no reading shows nothing, and so does a lookup that failed.
void usage_of_acp_harnesses() {
    MemoryStore store;
    Hub hub(store, Limits{}, nullptr, [] { return std::string(); });
    withSessions(hub, {"johnny", "emma", "jo"});
    nexus::accounts::Registry registry;
    registry.accounts = {{"g", "grok"}, {"a", "antigravity"}, {"h", "grok"}};
    registry.ais = {{"johnny", {"g"}, "g"}, {"emma", {"a"}, "a"}, {"jo", {"h"}, "h"}};
    hub.useAccounts(registry, nullptr);
    for (const char* account : {"g", "a", "h"})
        hub.reportSignedIn(account, true);
    CHECK(hub.apply(act(ActionKind::SetAccount, 1, "g")));
    CHECK(hub.apply(act(ActionKind::SetAccount, 2, "a")));
    CHECK(hub.apply(act(ActionKind::SetAccount, 3, "h")));
    const auto usage = [&](std::uint64_t session) {
        CHECK(hub.apply(act(ActionKind::Send, session, "/usage")));
        return store.find(session)->transcript.back()->text;
    };
    // Antigravity's lookup runs with no reading yet: the answer waits for it to end, never a wait line; it ends with
    // nothing read, so nothing is shown (AGENTS.md "The usage card": no failure text, nothing at all).
    const auto waiting = store.find(2)->transcript.size();
    CHECK(hub.apply(act(ActionKind::Send, 2, "/usage")) && store.find(2)->transcript.size() == waiting);
    CHECK(hub.takeUsageAsked() == std::set<std::string>{"a"});
    hub.usageLooked("a", std::nullopt, {LookupEnd::Failed, 1, {}});
    CHECK(store.find(2)->transcript.size() == waiting);
    // Grok with no reading yet: nothing.
    const auto grokBefore = store.find(3)->transcript.size();
    CHECK(hub.apply(act(ActionKind::Send, 3, "/usage")) && store.find(3)->transcript.size() == grokBefore);
    hub.reportQuota("g", 43200, 37);
    CHECK(usage(1) == "**Usage**\nUsage 37% used");
    hub.reportQuota("h", 10080, 12);
    CHECK(usage(3) == "**Usage**\nUsage 12% used");
    // Antigravity's per-model quota is one line, the most used model's; its session's context and tokens are not shown.
    hub.reportQuota("a", 300, 25, "gemini-4-carbon");
    hub.reportQuota("a", 300, 60, "claude-opus-5-5");
    hub.setSessionUsage(2, SessionUsage{15000, 1000000, 17, 10, 3, 0, true, 0.0042});
    CHECK(usage(2) == "**Usage**\nUsage 60% used");
}

// /restart (Drivers::restartAI behind the responder): typed in a session's tab, it reaches the responder for that session
// alone, whose answer is the one notice in that session, marked as the command's; nothing is sent to the AI as a prompt,
// nothing queued, and the other AI's session is untouched. Words after it are one line, and reach nothing. The window's
// side sends "/restart" to the shown session only to a server that says restart-ai (or one whose capabilities it does
// not know). Plant: route restart_ai to Delivery::Send in Hub::applyMessage, or answer for the wrong session.
void restart_reaches_only_its_ai() {
    class Restarts : public RecordingResponder {
    public:
        std::string restartAI(SessionId id) override {
            asked.push_back(id);
            return "Restarting ada's driver: it ends now and starts again.";
        }
        // The restart is carried out only once its answer is in the session (review of 06cebecc).
        void restartCommitted(SessionId id, bool ok) override {
            committed.push_back({id, ok});
        }
        std::vector<SessionId> asked;
        std::vector<std::pair<SessionId, bool>> committed;
    };
    Restarts responder;
    MemoryStore store;
    Hub hub(store, Limits{}, &responder, [] { return std::string(); });
    withSessions(hub, {"ada", "bea"});
    const auto before = store.find(2)->transcript.size();
    const auto other = store.find(1)->transcript.size();
    const auto generation = hub.state().find(2)->info.stopGeneration;
    const auto otherGeneration = hub.state().find(1)->info.stopGeneration;
    CHECK(hub.apply(act(ActionKind::Send, 2, "/restart")));
    // The stop's own blank slate (Hub::blankSlate): ada's stop generation advances, bea's does not, and a prompt
    // composed under ada's old one is refused as composed before the restart (below).
    CHECK(hub.state().find(2)->info.stopGeneration == generation + 1);
    CHECK(hub.state().find(1)->info.stopGeneration == otherGeneration);
    CHECK(responder.asked == std::vector<SessionId>{2});
    CHECK((responder.committed == std::vector<std::pair<SessionId, bool>>{{2, true}}));
    const auto* s = store.find(2);
    CHECK(s->transcript.size() == before + 1 && s->transcript.back()->kind == EntryKind::Notice &&
          s->transcript.back()->answer && s->transcript.back()->text.find("Restarting ada") != std::string::npos);
    CHECK(s->queue.empty() && s->driver.waiting.empty() && store.find(1)->transcript.size() == other);
    {
        Action stale = act(ActionKind::Send, 2, "typed before the restart");
        stale.stopGeneration = generation;
        CHECK(!hub.apply(stale));
        CHECK(responder.asked.size() == 1);
    }
    CHECK(hub.apply(act(ActionKind::Queue, 2, "/restart")) && responder.asked.size() == 2 && store.find(2)->queue.empty());
    hub.apply(act(ActionKind::Send, 2, "/restart now"));
    CHECK(responder.asked.size() == 2 && store.find(2)->transcript.back()->text.find("/restart window") != std::string::npos);
    // The window's send.
    Action send;
    std::string why;
    CHECK(restartAI("ada", 2, &send, &why) && send.kind == ActionKind::Send && send.session == 2 && send.text == "/restart");
    CHECK(restartAI("ada", 2, &send, &why, std::string("merge blank-slate stop-blank restart-ai")));
    CHECK(!restartAI("ada", 2, &send, &why, std::string("merge blank-slate stop-blank")) &&
          why.find("update nexus-server") != std::string::npos);
    CHECK(!restartAI("ada", 0, &send, &why) && !why.empty());
    CHECK(hasCapability(kHello.capabilities, kCapRestartAI));
}

// /restart under an applied server bundle from 1.0.69 or earlier, whose rules know no restart_ai and forward every
// unknown slash command to the AI: planned again with the packaged rules, as /usage and /update are (Hub::applyMessage),
// so it reaches the responder's restart and is never a prompt. "/restart now" is left to the applied rules. The
// bundle is the packaged one with /restart taken out of the server's command rows; it goes in the working directory.
// Plant: drop restartCommand from the exception in Hub::applyMessage, and /restart is sent to the AI.
void restart_under_an_older_bundle() {
    std::string why;
    std::string bundle = nexus::policy::packagedBundle("server", why);
    CHECK(why.empty() && !bundle.empty());
    const std::string row = R"(\"/merge\", \"/restart\"])";
    const auto at = bundle.find(row);
    CHECK(at != std::string::npos);
    if (at == std::string::npos) return;
    bundle.replace(at, row.size(), R"(\"/merge\"])");
    const std::string path = "sync-test-old-server.bundle.json";
    {
        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        out << bundle;
    }
    class Restarts : public RecordingResponder {
    public:
        std::string restartAI(SessionId id) override {
            asked.push_back(id);
            return "Restarting ada's driver: it ends now and starts again.";
        }
        std::vector<SessionId> asked;
    };
    // The old bundle is read and forwards what it does not know: "/restart now", which the exception leaves to the
    // rules, goes to the AI as a prompt. So without the exception /restart alone would too.
    {
        Restarts responder;
        MemoryStore store;
        Hub hub(store, Limits{}, &responder, [&] { return path; });
        withSessions(hub, {"ada"});
        hub.apply(act(ActionKind::Send, 1, "/restart now"));
        const auto* s = store.find(1);
        CHECK(responder.asked.empty() && std::any_of(s->transcript.begin(), s->transcript.end(), [](const auto& e) {
            return e->kind == EntryKind::Person && e->text == "/restart now";
        }));
    }
    {
        Restarts responder;
        MemoryStore store;
        Hub hub(store, Limits{}, &responder, [&] { return path; });
        withSessions(hub, {"ada"});
        CHECK(hub.apply(act(ActionKind::Send, 1, "  /restart \n")));
        CHECK(responder.asked == std::vector<SessionId>{1});
        CHECK(store.find(1)->queue.empty() && store.find(1)->driver.waiting.empty());
        CHECK(hub.apply(act(ActionKind::Queue, 1, "/restart")));
        CHECK(responder.asked.size() == 2 && store.find(1)->queue.empty());
        const auto* s = store.find(1);
        for (const auto& e : s->transcript) CHECK(e->kind != EntryKind::Person);
    }
    std::remove(path.c_str());
}

// The server's rows of the command table (client/window.star _COMMANDS: /info, /usage, /model, /effort, /goal, /compact,
// /clear) are answered by Nexus in every state: out of credits (Hub::setCredits), signed out (an account whose email
// needs a verified login the server has not got), and mid-turn. Nothing goes to the AI as a prompt (the responder is
// never asked to send or queue, nothing is queued), and each answer is a notice marked `answer`, which hide mode shows
// (Glenn, 2026-11-30: "while i was stuck in out of credits, /info didn't work"). /goal <text> sets the goal, and its
// text is the person's prompt: sent as one, so the check while out of credits and refused, with the reason as the
// answer, while signed out. Plant: build a command answer with entry(EntryKind::Notice, ...) in Hub::applyMessage, or
// drop a row from SERVER_COMMANDS, and this goes red.
void every_command_answered_out_of_credits_and_signed_out() {
    class CatalogResponder : public RecordingResponder {
        std::string catalog(const SessionInfo&) const override {
            return R"({"default":"m0","models":{"m0":["low"],"m1":["high"]}})";
        }
    };
    const std::vector<std::string> commands{"/info", "/usage", "/update", "/update all", "/agents", "/model", "/model m1", "/model m1 high", "/effort",
        "/effort high", "/goal", "/goal clear", "/goal off", "/name Physics", "/name clear", "/name", "/compact", "/clear", "/restart",
        "/restart now"};
    enum class State { OutOfCredits, SignedOut, MidTurn };
    for (const State state : {State::OutOfCredits, State::SignedOut, State::MidTurn}) {
        const char* named = state == State::OutOfCredits ? "out of credits" : state == State::SignedOut ? "signed out" : "mid-turn";
        for (const ActionKind kind : {ActionKind::Send, ActionKind::Queue})
        for (const std::string& command : commands) {
            CatalogResponder responder;
            MemoryStore store;
            Hub hub(store, Limits{}, &responder, [] { return std::string(); });
            int updateCalls = 0;
            hub.onHarnessUpdate([&](SessionId id, const SessionInfo& info) {
                CHECK(id == 1 && info.harness == "claude" && info.account == "home");
                ++updateCalls;
                hub.harnessUpdateAnswer(id, "Models refreshed.");
            });
            withSessions(hub, {"ada"});
            nexus::accounts::Registry registry;
            // Signed out: an account whose email needs a verified login (Hub::needsVerifiedLogin), which no probe gives here.
            registry.accounts = {{"home", "claude", nexus::accounts::Billing::Subscription, "", false,
                state == State::SignedOut ? "ada@example.test" : ""}};
            registry.ais = {{"ada", {"home"}, "home"}};
            hub.useAccounts(registry, nullptr);
            if (state != State::SignedOut) hub.reportSignedIn("home", true);
            CHECK(hub.apply(act(ActionKind::SetAccount, 1, "home")) || state == State::SignedOut);
            // A weekly reading, so /usage has its card to answer with in every state (with none it shows nothing:
            // AGENTS.md "The usage card").
            hub.reportQuota("home", 10080, 37);
            if (state == State::OutOfCredits) CHECK(hub.setCredits(1, Credits{true, 1796090400, "ada@example.test"}));
            if (state == State::MidTurn) {
                DriverState busy = store.find(1)->driver;
                busy.openTurn = 3;
                busy.nextTurn = 4;
                CHECK(store.commit(1, {{nullptr, {}, busy}}, "", 0, nullptr));
            }
            const auto before = store.find(1)->transcript.size();
            const auto epoch = store.find(1)->info.contextEpoch;
            const auto sentTo = responder.sentTo.size();
            // Enter sends and Command+Enter queues: a command is answered either way, busy or not (Glenn, 2026-11-30:
            // "Rowan was busy. Typing "/info" did nothing.").
            hub.apply(act(kind, 1, command));
            // The server ends each lookup the hub hands it (Server::refreshSubscriptionUsage; home, a Claude slot with no
            // email, has none): a /usage that waited on it is answered then.
            for (const std::string& name : hub.takeUsageAsked())
                hub.usageLooked(name, std::nullopt, {LookupEnd::NoLookup, 0, "no_verified_email"});
            CHECK(updateCalls == (command == "/update" ? 1 : 0));
            const auto* s = store.find(1);
            bool prompted = !s->queue.empty() || !s->driver.waiting.empty();
            for (std::size_t i = before; i < s->transcript.size(); ++i)
                prompted |= s->transcript[i]->kind == EntryKind::Person || s->transcript[i]->kind == EntryKind::AI;
            // /clear's answer is the cleared conversation itself (a new context, nothing left to show); every other
            // command leaves one answer, marked.
            // A /model that takes prints nothing (Glenn, 2026-11-30: "I don't want the model change stuff printing"):
            // its answer is the setting itself.
            const bool setting = command == "/model m1" || command == "/model m1 high";
            // Stopping a goal prints nothing either (Glenn, 2026-12-02: "superfluous noise"): the goal bar going away is the answer.
            const bool goalStop = command == "/goal clear" || command == "/goal off";
            // /name <words> and /name clear print nothing (Glenn, 2026-12-04: "i don't want to see shit like that."):
            // the session menu's label is the answer. A bare /name is answered like /usage (Glenn, 2026-12-05).
            const bool naming = command.rfind("/name ", 0) == 0;
            // A /compact that is taken prints nothing (AGENTS.md "The server writes nothing of its own into a
            // conversation"): its answer is the compacted context the next turn opens with. One refused (mid-turn)
            // still says why.
            const bool compacted = command == "/compact" && s->driver.summary;
            const bool answered = command == "/clear" ? s->info.contextEpoch == epoch + 1 && s->transcript.empty() :
                naming ? s->info.name == (command == "/name clear" ? "" : "Physics") && s->transcript.size() == before :
                compacted ? s->transcript.size() == before :
                goalStop ? s->info.goal.empty() && s->transcript.size() == before :
                setting ? s->info.model == "m1" && s->transcript.size() == before :
                s->transcript.size() > before && s->transcript.back()->kind == EntryKind::Notice &&
                s->transcript.back()->answer;
            // The answer reaches the window marked, as the hub's state carries it.
            const auto* view = hub.state().find(1);
            const bool carried = command == "/clear" || setting || goalStop || naming || compacted || (view && !view->entries.empty() && view->entries.back()->answer);
            if (prompted || !answered || !carried) {
                std::fprintf(stderr, "%s, %s: %s was not answered by nexus (prompted %d, answered %d, carried %d, sent %zu)\n",
                    named, kind == ActionKind::Send ? "sent" : "queued", command.c_str(), prompted, answered, carried, responder.sentTo.size() - sentTo);
                ++failures;
            }
        }
        // /goal <text>: the goal is the session's setting; its text is the person's own prompt.
        CatalogResponder responder;
        MemoryStore store;
        Hub hub(store, Limits{}, &responder, [] { return std::string(); });
        withSessions(hub, {"ada"});
        nexus::accounts::Registry registry;
        // Signed out: an account whose email needs a verified login (Hub::needsVerifiedLogin), which no probe gives here.
            registry.accounts = {{"home", "claude", nexus::accounts::Billing::Subscription, "", false,
                state == State::SignedOut ? "ada@example.test" : ""}};
        registry.ais = {{"ada", {"home"}, "home"}};
        hub.useAccounts(registry, nullptr);
        if (state != State::SignedOut) hub.reportSignedIn("home", true);
        hub.apply(act(ActionKind::SetAccount, 1, "home"));
        if (state == State::OutOfCredits) CHECK(hub.setCredits(1, Credits{true, 1796090400, "ada@example.test"}));
        hub.apply(act(ActionKind::Send, 1, "/goal ship it"));
        const auto* s = store.find(1);
        if (state == State::SignedOut) {
            CHECK(s->info.goal.empty() && !s->transcript.empty() && s->transcript.back()->answer &&
                  s->transcript.back()->text.starts_with("Sign in to ada@example.test"));
        } else {
            CHECK(s->info.goal == "ship it");
        }
    }
}

// /model takes the forms a person types (Glenn, 2026-11-30: "/model was eaten again. It's broken."): a family alias, a
// full id, either with an effort as a second word, and /effort alone. One that takes, a change or a no-op, prints
// nothing (Glenn, 2026-11-30: "I don't want the model change stuff printing") and is logged on the server
// (Responder::settingChanged, Drivers' log); input it does not know is refused in one line listing the choices, and
// nothing changes. Mid-turn, sent or queued, /info answers at once and a /model is taken at once for the next turn;
// nothing goes to the AI. Plant: drop the choices from conversation.star's refusal, or the settingChanged call in
// Hub::set, and this goes red.
void model_command_forms() {
    class LoggingResponder : public RecordingResponder {
    public:
        std::vector<std::string> lines;
        std::string catalog(const SessionInfo&) const override {
            return R"({"order":["claude-opus-5-5","claude-sonnet-5","claude-haiku-5","claude-fable-1"],)"
                   R"("models":{"claude-opus-5-5":["low","medium","high"],"claude-sonnet-5":["low","high"],)"
                   R"("claude-haiku-5":[],"claude-fable-1":["medium"]}})";
        }
        void settingChanged(SessionId, const std::string& line) override { lines.push_back(line); }
    };
    LoggingResponder responder;
    MemoryStore store;
    Hub hub(store, Limits{}, &responder, [] { return std::string(); });
    withSessions(hub, {"ada"});
    // `one` applies a command and gives the transcript's new lines: none for a /model or /effort that takes (Glenn,
    // 2026-11-30: "I don't want the model change stuff printing"), one marked answer for /info or a refusal.
    const auto one = [&](ActionKind kind, const char* command) {
        const auto before = store.find(1)->transcript.size();
        hub.apply(act(kind, 1, command));
        const auto& t = store.find(1)->transcript;
        std::string lines;
        for (std::size_t i = before; i < t.size(); ++i)
            lines += std::string(lines.empty() ? "" : "|") + (t[i]->answer && t[i]->kind == EntryKind::Notice ? "" : "UNMARKED:") + t[i]->text;
        return lines;
    };
    const auto typed = [&](const char* command) { return one(ActionKind::Send, command); };
    const auto logged = [&](const std::string& line) { return !responder.lines.empty() && responder.lines.back() == line; };
    const auto now = [&](const char* model, const char* effort) {
        return store.find(1)->info.model == model && store.find(1)->info.effort == effort;
    };
    // An alias.
    CHECK(typed("/model opus").empty() && now("claude-opus-5-5", "") && logged("model: claude-opus-5-5, effort default"));
    // An alias and an effort.
    CHECK(typed("/model opus medium").empty() && now("claude-opus-5-5", "medium") && logged("model: claude-opus-5-5, effort medium"));
    // A no-op: still taken and logged, printed no more than a change.
    CHECK(typed("/model opus").empty() && now("claude-opus-5-5", "medium") && logged("model: claude-opus-5-5, effort medium"));
    CHECK(typed("/effort medium").empty() && now("claude-opus-5-5", "medium"));
    // A full id, and a full id with an effort.
    CHECK(typed("/model claude-sonnet-5").empty() && now("claude-sonnet-5", "") && logged("model: claude-sonnet-5, effort default"));
    CHECK(typed("/model claude-opus-5-5 high").empty() && now("claude-opus-5-5", "high") && logged("model: claude-opus-5-5, effort high"));
    // The other aliases.
    CHECK(typed("/model haiku").empty() && now("claude-haiku-5", ""));
    CHECK(typed("/model fable medium").empty() && now("claude-fable-1", "medium"));
    // /effort alone.
    CHECK(typed("/model sonnet").empty() && typed("/effort low").empty() && now("claude-sonnet-5", "low"));
    CHECK(logged("model: claude-sonnet-5, effort low"));
    // Unknown input: one line refusing it with the choices, nothing changed, nothing logged.
    const auto before = responder.lines.size();
    std::string refused = typed("/model gpt");
    CHECK(now("claude-sonnet-5", "low") && refused.starts_with("Unknown model ") && refused.find('\n') == std::string::npos);
    CHECK(refused.find(" gpt ") != std::string::npos && refused.find(" claude-opus-5-5 ") != std::string::npos &&
          refused.find(" claude-fable-1 ") != std::string::npos);
    refused = typed("/model opus extreme");
    CHECK(now("claude-sonnet-5", "low") && refused.find("high") != std::string::npos && refused.find('|') == std::string::npos);
    refused = typed("/effort extreme");
    CHECK(now("claude-sonnet-5", "low") && refused.find(" extreme ") != std::string::npos && refused.find(" high ") != std::string::npos);
    CHECK(responder.lines.size() == before);
    // Mid-turn, sent or queued (Glenn, 2026-11-30: "I just need info to always work so i can see what's up."): /info
    // answers at once, a /model is taken at once for the next turn, and nothing goes to the AI or into the queue.
    DriverState busy = store.find(1)->driver;
    busy.openTurn = 5;
    busy.nextTurn = 6;
    CHECK(store.commit(1, {{nullptr, {}, busy}}, "", 0, nullptr));
    for (const ActionKind kind : {ActionKind::Send, ActionKind::Queue}) {
        const auto sent = responder.sentTo.size();
        const std::string info = one(kind, "/info");
        CHECK(info.starts_with("**Session info**") && info.find("**AI:** ada") != std::string::npos && info.find('|') == std::string::npos);
        const bool send = kind == ActionKind::Send;
        CHECK(one(kind, send ? "/model opus medium" : "/model haiku").empty());
        CHECK(send ? now("claude-opus-5-5", "medium") : now("claude-haiku-5", ""));
        CHECK(store.find(1)->queue.empty() && store.find(1)->driver.openTurn == 5 && responder.sentTo.size() == sent);
    }
    CHECK(logged("model: claude-haiku-5, effort default"));
    // A real backlog, and an alias with an effort on the queue path. Confirm the resolved choice immediately
    // in the session, in the log (even on a repeat), and in /info, without printing a model-change notice.
    CHECK(store.commit(1, {{nullptr, "later"}}, "", 0, nullptr));
    const auto sent = responder.sentTo.size();
    for (int i = 0; i < 2; ++i) {
        const auto logs = responder.lines.size();
        CHECK(one(ActionKind::Queue, "/model opus medium").empty());
        CHECK(responder.lines.size() == logs + 1 && logged("model: claude-opus-5-5, effort medium"));
        CHECK(now("claude-opus-5-5", "medium"));
        const auto info = typed("/info");
        CHECK(info.find("**Model:** ` claude-opus-5-5 `") != std::string::npos);
        CHECK(info.find("**Effort:** medium") != std::string::npos);
        CHECK(store.find(1)->queue == std::vector<std::string>{"later"});
        CHECK(store.find(1)->driver.openTurn == 5 && responder.sentTo.size() == sent);
    }
}

// /model reaches Fable, whose Claude row the driver names `fable` (drivers/claude discovery.test.ts "keeps Fable as
// `fable`"): its SDK value, "claude-fable-5-2[1m]", is in the catalog's `values`, for the driver alone. The family alias
// and the full id the row resolves to each select it, with or without an effort; the session's model is `fable`, which
// the driver turns into the SDK value (catalog.test.ts "gives Claude the SDK value"). Nothing nexus writes in the
// transcript holds the "[". With two Fables of one version told apart by context, each listed by its label, `/model
// fable` is the largest context's and the full id the plain one's.
void model_command_bracketed() {
    class FableResponder : public RecordingResponder {
    public:
        bool two = false;
        std::string catalog(const SessionInfo&) const override {
            if (two)
                return R"({"order":["opus","claude-fable-5-2","fable"],)"
                       R"("models":{"opus":["low","high"],"claude-fable-5-2":["low","high"],"fable":["low","high"]},)"
                       R"("resolved":{"opus":"claude-opus-5-5","claude-fable-5-2":"claude-fable-5-2","fable":"claude-fable-5-2"},)"
                       R"("values":{"fable":"claude-fable-5-2[1m]"},)"
                       R"x("labels":{"claude-fable-5-2":"fable (standard)","fable":"fable (1M)"},"account":"home"})x";
            return R"({"order":["opus","fable","sonnet","haiku"],)"
                   R"("models":{"opus":["low","medium","high","xhigh","max"],"fable":["low","medium","high","xhigh","max"],)"
                   R"("sonnet":["low","medium","high","xhigh","max"],"haiku":["low","medium","high","xhigh","max"]},)"
                   R"("resolved":{"opus":"claude-opus-5-5","fable":"claude-fable-5-2",)"
                   R"("sonnet":"claude-sonnet-5-5","haiku":"claude-haiku-5-5"},)"
                   R"("values":{"fable":"claude-fable-5-2[1m]"},"account":"home"})";
        }
    };
    FableResponder responder;
    MemoryStore store;
    Hub hub(store, Limits{}, &responder, [] { return std::string(); });
    withSessions(hub, {"ada"});
    const auto typed = [&](const char* command) {
        const auto before = store.find(1)->transcript.size();
        hub.apply(act(ActionKind::Send, 1, command));
        const auto& t = store.find(1)->transcript;
        return t.size() == before ? std::string() : t.back()->text;
    };
    const auto now = [&](const char* model, const char* effort) {
        return store.find(1)->info.model == model && store.find(1)->info.effort == effort;
    };
    CHECK(typed("/model fable").empty() && now("fable", ""));
    CHECK(typed("/model opus").empty() && now("opus", ""));
    CHECK(typed("/model fable high").empty() && now("fable", "high"));
    CHECK(typed("/model sonnet").empty() && now("sonnet", ""));
    CHECK(typed("/model claude-fable-5-2").empty() && now("fable", ""));
    CHECK(typed("/model opus").empty() && typed("/model claude-fable-5-2 max").empty() && now("fable", "max"));
    // A full id a row resolves to selects that row: claude-opus-5-5 is opus's.
    CHECK(typed("/model claude-opus-5-5").empty() && now("opus", ""));
    // The bare /model lists it beside what it resolves to; /info names it; an unknown one is refused with the choices.
    const std::string listed = typed("/model");
    CHECK(listed.find("fable ` \u2192 ` claude-fable-5-2") != std::string::npos);
    const std::string refused = typed("/model claude-fable-9");
    CHECK(refused.starts_with("Unknown model ") && refused.find(" fable ") != std::string::npos && now("opus", ""));
    CHECK(typed("/model fable").empty());
    const std::string info = typed("/info");
    CHECK(info.find("fable ` \u2192 ` claude-fable-5-2") != std::string::npos);
    // Two Fables of one version: each listed by its label; `fable` is the 1M row, the full id the standard one.
    responder.two = true;
    CHECK(typed("/model opus").empty() && typed("/model fable").empty() && now("fable", ""));
    CHECK(typed("/model claude-fable-5-2").empty() && now("claude-fable-5-2", ""));
    const std::string both = typed("/model");
    CHECK(both.find("fable (standard) ` \u2192 ` claude-fable-5-2") != std::string::npos &&
          both.find("fable (1M) ` \u2192 ` claude-fable-5-2") != std::string::npos);
    for (const auto& entry : store.find(1)->transcript) CHECK(entry->text.find('[') == std::string::npos);
}

void actions_stop_kind() {
    Actions a;
    a.add(act(ActionKind::Stop, sid("ada"), ""));
    const std::vector<Action> parsed = Actions::parse(a.init_diff());
    CHECK(parsed.size() == 1 && parsed[0].kind == ActionKind::Stop && parsed[0].session == 1 && parsed[0].text.empty());
}

// Every kind of action goes up and comes back as it was: its kind, session, AI and text; the kind past set effort
// is refused.
void actions_session_kinds() {
    Actions a;
    a.add(act(ActionKind::Create, 3, "", "ada"));
    a.add(act(ActionKind::Ensure, 0, "", "bo"));
    a.add(act(ActionKind::SetAccount, 7, "work"));
    a.add(act(ActionKind::SetModel, 7, "opus"));
    a.add(act(ActionKind::SetEffort, 7, "high"));
    const std::vector<Action> parsed = Actions::parse(a.init_diff());
    CHECK(parsed == a.held());
    CHECK(parsed.size() == 5 && parsed[0].session == 3 && parsed[0].aiName == "ada");
    CHECK(parsed[1].kind == ActionKind::Ensure && parsed[1].aiName == "bo" && parsed[1].session == 0);
    CHECK(parsed[4].kind == ActionKind::SetEffort && parsed[4].text == "high");
    bool threw = false;
    try {
        Actions::parse(std::string("\x01\x01\x09\x01\x00\x00", 6));
    } catch (const BadDiff&) {
        threw = true;
    }
    CHECK(threw);
}

// A session as the server makes it: clean, nothing in it yet (SessionInfo::clean).
SessionInfo madeClean(SessionInfo info) {
    info.clean = true;
    return info;
}

// Projection on the wire, including the nonzero initial generation.
SessionInfo newSessionView(SessionInfo info) {
    info.stopGeneration = 1;
    return madeClean(std::move(info));
}

// An ensure makes a session only for an AI that has none: two windows ensuring one AI give it one session, and
// both are counted. Ids are minted from 1, in order.
void hub_ensure_makes_one() {
    MemoryStore store;
    RecordingResponder r;
    Hub hub(store, Limits{}, &r);
    std::string why;
    CHECK(hub.apply(ensure(1, "ada"), &why, "w1"));
    CHECK(hub.apply(ensure(1, "ada"), &why, "w2"));
    CHECK(hub.apply(ensure(2, "bo"), &why, "w1"));
    CHECK(hub.apply(ensure(2, "bo"), &why, "w2"));
    CHECK(store.size() == 2 && store.nextId() == 3);
    CHECK(store.applied("w1") == 2 && store.applied("w2") == 2);
    CHECK(hub.state().find(1)->info == newSessionView(SessionInfo{"ada", "harness-ada", "acct", "m0", "e0"}));
    CHECK(hub.state().find(2)->info.aiName == "bo");
    CHECK(hub.state().first("ada")->id == 1 && hub.state().first("cy") == nullptr);
    // refused, counted, nothing made: an AI named by nothing, or past the limit, or text carried
    CHECK(!hub.apply(ensure(3, ""), &why, "w1"));
    CHECK(!hub.apply(ensure(4, std::string(65, 'x')), &why, "w1"));
    CHECK(!hub.apply(numbered(5, act(ActionKind::Ensure, 0, "x", "cy")), &why, "w1"));
    CHECK(store.size() == 2 && store.applied("w1") == 5);
}

// A create makes a new session, even for an AI that has one, copying the account, model and effort of the session
// it names, or the AI's defaults; one naming a session the server does not hold is refused and counted.
void hub_create_copies_settings() {
    MemoryStore store;
    RecordingResponder r;
    Hub hub(store, Limits{}, &r);
    std::string why;
    CHECK(hub.apply(create(1, "ada", 0), &why, "w"));
    CHECK(hub.apply(numbered(2, act(ActionKind::SetModel, 1, "opus")), &why, "w"));
    CHECK(hub.apply(numbered(3, act(ActionKind::SetEffort, 1, "high")), &why, "w"));
    CHECK(hub.apply(numbered(4, act(ActionKind::SetAccount, 1, "work")), &why, "w"));
    CHECK(hub.apply(create(5, "ada", 1), &why, "w"));
    CHECK(hub.apply(create(6, "bo", 1), &why, "w"));    // another AI: its own harness, the settings copied
    CHECK(!hub.apply(create(7, "ada", 9), &why, "w"));
    CHECK(why == "no session 9 to copy");
    CHECK(store.size() == 3 && store.applied("w") == 7);
    CHECK(hub.state().find(2)->info == newSessionView(SessionInfo{"ada", "harness-ada", "work", "opus", "high"}));
    CHECK(hub.state().find(3)->info == newSessionView(SessionInfo{"bo", "harness-bo", "work", "opus", "high"}));
    // the AI's first session is still the lowest id
    CHECK(hub.state().first("ada")->id == 1);
    // without a responder, the default harness and no settings
    MemoryStore plain;
    Hub bare(plain);
    CHECK(bare.apply(create(1, "ada", 0)));
    CHECK(bare.state().find(1)->info == newSessionView(infoOf("ada")));
}

// Ids are never reused: the store's counter outlives the hub, and a session once made stays.
void hub_ids_never_reused() {
    MemoryStore store;
    {
        Hub hub(store);
        withSessions(hub, {"ada", "bo"});
    }
    Hub again(store);
    CHECK(again.state().sessions().size() == 2);
    CHECK(again.apply(create(0, "ada", 0)));
    CHECK(again.state().find(3) != nullptr && store.nextId() == 4);
    // a store refuses to make a session out of order, or one it holds again
    std::string why;
    CHECK(!store.commit(9, {infoChange(infoOf("cy"))}, "", 0, &why));
    CHECK(!store.commit(5, {infoChange(infoOf("cy"))}, "", 0, &why));
    CHECK(store.commit(4, {infoChange(infoOf("cy"))}, "", 0, &why));
    CHECK(store.commit(2, {infoChange(infoOf("bo"))}, "", 0, &why));   // held: its info, replaced
    CHECK(store.size() == 4 && store.nextId() == 5);
    // a step that does not start with the info makes no session
    CHECK(!store.commit(5, {SessionChange{entry(EntryKind::Person, "x"), {}}, infoChange(infoOf("cy"))}, "", 0, &why));
    CHECK(store.size() == 4);
}

// A send, queue, stop or set naming a session the server does not hold changes nothing and makes nothing: refused
// and counted.
void hub_unknown_session_refused() {
    MemoryStore store;
    RecordingResponder r;
    Hub hub(store, Limits{}, &r);
    std::string why;
    const ActionKind kinds[] = {ActionKind::Send, ActionKind::Queue, ActionKind::Stop, ActionKind::SetModel};
    std::uint64_t n = 0;
    for (ActionKind k : kinds) {
        CHECK(!hub.apply(numbered(++n, act(k, 1, k == ActionKind::Stop ? "" : "x")), &why, "w"));
        CHECK(why == "no session 1");
    }
    CHECK(store.size() == 0 && store.applied("w") == 4 && hub.state().sessions().empty());
    CHECK(r.sentTo.empty() && r.configuredTo.empty());
}

// A set changes the session's account, model or effort, durably, and only then tells the responder; a value too long
// or not printable is refused with a notice; the value it already has changes nothing. A change of account is the
// person's switch, told to the responder once after configured() (accountSwitched: the AI is told to go on; Glenn,
// 2026-12-04); a refused switch, the same account again or a change of model is not. Plant: drop the accountSwitched
// call in Hub::set, or make it unconditional.
void hub_settings() {
    MemoryStore store;
    RecordingResponder r;
    Hub hub(store, Limits{}, &r);
    std::string why;
    CHECK(hub.apply(ensure(1, "ada"), &why, "w"));
    CHECK(hub.apply(numbered(2, act(ActionKind::SetModel, 1, "sonnet")), &why, "w"));
    CHECK(store.find(1)->info.model == "sonnet" && hub.state().find(1)->info.model == "sonnet");
    CHECK(r.configuredTo.size() == 1 && r.configuredTo[0].first == 1 && r.configuredTo[0].second.model == "sonnet");
    CHECK(hub.apply(numbered(3, act(ActionKind::SetModel, 1, "sonnet")), &why, "w"));   // already so
    CHECK(r.configuredTo.size() == 1);
    CHECK(!hub.apply(numbered(4, act(ActionKind::SetEffort, 1, std::string(65, 'e'))), &why, "w"));
    CHECK(why.find("The effort was not changed") != std::string::npos);
    CHECK(!hub.apply(numbered(5, act(ActionKind::SetAccount, 1, "a\nb")), &why, "w"));
    CHECK(hub.state().find(1)->entries.size() == 2 && hub.state().find(1)->entries[1]->kind == EntryKind::Notice);
    CHECK(store.find(1)->info.effort == "e0" && store.find(1)->info.account == "acct");
    CHECK(r.switchedTo.empty());                                                        // a model, a refusal: none
    CHECK(hub.apply(numbered(6, act(ActionKind::SetAccount, 1, "")), &why, "w"));      // back to the default
    CHECK(store.find(1)->info.account.empty() && r.configuredTo.size() == 2);
    CHECK(r.switchedTo == std::vector<SessionId>{1});                                  // the switch: once
    CHECK(hub.apply(numbered(7, act(ActionKind::SetAccount, 1, "")), &why, "w"));      // already so
    CHECK(r.switchedTo == std::vector<SessionId>{1});
    CHECK(store.applied("w") == 7);
}

// A pending model-specific limit survives a reconnect. A stale or duplicate choice
// must never charge another subscription or launch the interrupted work twice.
void hub_model_limit_choice() {
    for (const bool changeAccount : {true, false}) {
        MemoryStore store;
        DriverState paused;
        paused.nextTurn = 4;
        paused.modelLimitPending = true;
        paused.continuationPrompt = "continue my work";
        paused.exhaustedAccounts = {"one"};
        CHECK(store.commit(1, {infoChange({"ada", "claude", "one", "fable", ""}),
            SessionChange{nullptr, {}, paused}}, {}, 0, nullptr));

        Hub hub(store);
        accounts::Registry registry;
        registry.accounts = {{"one", "claude"}, {"other", "codex"}, {"two", "claude"}};
        registry.ais = {{"ada", {"one", "other", "two"}, "one"}};
        hub.useAccounts(registry, nullptr);
        hub.reportSignedIn("one", true);
        hub.reportSignedIn("other", true);
        hub.reportSignedIn("two", true);

        Sessions mirror;
        mirror.apply_string(hub.state().init_diff());
        const auto& offer = mirror.find(1)->info;
        CHECK(offer.limitRequest == 4 && offer.limitAccount == "two" && offer.limitModel == "opus");

        auto select = act(ActionKind::ResolveLimit, 1, changeAccount ? "account" : "model",
            changeAccount ? offer.limitAccount : offer.limitModel);
        select.account = offer.account;
        select.request = offer.limitRequest;
        Actions actions(1);
        actions.add(select);
        select = Actions::parse(actions.init_diff()).at(0);
        // An account change, or the same model again, waits for the choice (a /model to another model is the
        // person's choice: hub_model_switch_ends_the_hold).
        for (const auto& [kind, text] : {std::pair{ActionKind::SetAccount, "other"}, std::pair{ActionKind::SetModel,
                                                                                          "fable"}}) {
            std::string why;
            CHECK(!hub.apply(act(kind, 1, text), &why));
            CHECK(why.find("pending model-limit choice") != std::string::npos);
        }
        auto stale = select;
        stale.request--;
        CHECK(!hub.apply(stale));
        stale = select;
        stale.aiName = "arbitrary";
        CHECK(!hub.apply(stale));
        CHECK(store.find(1)->driver == paused);

        if (changeAccount) {
            stale = select;
            stale.aiName = "other";  // a different provider cannot serve this model
            CHECK(!hub.apply(stale));
            hub.reportSignedIn("one", false);
            hub.reportSignedIn("two", false);
            CHECK(hub.state().find(1)->info.limitRequest == 4);
            CHECK(hub.state().find(1)->info.limitAccount.empty() && hub.state().find(1)->info.limitModel.empty());
            CHECK(!hub.apply(select));
            CHECK(store.find(1)->driver == paused);
            hub.reportSignedIn("one", true);
            hub.reportSignedIn("two", true);
        }

        CHECK(hub.apply(select, nullptr, "w"));
        const auto* result = store.find(1);
        CHECK(result->info.harness == "claude");
        CHECK(result->info.model == (changeAccount ? "fable" : "opus"));
        CHECK(result->info.account == (changeAccount ? "two" : "one"));
        CHECK(result->driver.continuationPrompt == paused.continuationPrompt);
        CHECK(result->driver.exhaustedAccounts.empty() == !changeAccount);
        CHECK(!result->driver.modelLimitPending && !hub.state().find(1)->info.limitRequest);
        CHECK(store.applied("w") == select.num);
        Hub restarted(store);
        CHECK(!restarted.apply(select));
        CHECK(store.find(1)->transcript.size() == 1);
    }
}

// The server's switch at a Fable limit (Glenn, 2026-12-02: "If you are out of fable on Claude, please automatically
// switch to opus." and "(and put up a notification)"; Hub::switchModelAfterLimit, OutOfCredits.tla AutoSwitch): the
// session goes to Opus on the same account at the same effort, the interrupted work goes on there (the hold ends, the
// continuation stays), the transcript says so, an unseen session raises a notification, and nothing of the account
// changes: no account marked out, no move. A session with no hold, or not on Claude, is left as it is.
void hub_model_limit_auto_switch() {
    MemoryStore store;
    DriverState paused;
    paused.nextTurn = 4;
    paused.modelLimitPending = true;
    paused.continuationPrompt = "continue my work";
    paused.exhaustedAccounts = {"one"};
    CHECK(store.commit(1, {infoChange({"ada", "claude", "one", "fable", "medium"}),
        SessionChange{nullptr, {}, paused}}, {}, 0, nullptr));
    RecordingResponder r;
    Hub hub(store, Limits{}, &r);
    accounts::Registry registry;
    registry.accounts = {{"one", "claude"}, {"two", "claude"}};
    registry.ais = {{"ada", {"one", "two"}, "one"}};
    hub.useAccounts(registry, nullptr);
    hub.reportSignedIn("one", true);
    hub.reportSignedIn("two", true);
    const std::string words = hub.switchModelAfterLimit(1);
    CHECK(words == "Switched to Opus (medium): out of Fable credits");
    const auto* result = store.find(1);
    CHECK(result->info.model == "opus" && result->info.effort == "medium" && result->info.account == "one");
    CHECK(!result->driver.modelLimitPending && result->driver.continuationPrompt == "continue my work");
    CHECK(result->driver.exhaustedAccounts.empty());
    CHECK(!result->transcript.empty() && result->transcript.back()->kind == EntryKind::Notice &&
          result->transcript.back()->text == words);
    CHECK(r.configuredTo.size() == 1 && r.configuredTo[0].second.model == "opus");
    // The notification: no window views the session, so it is marked, with the switch's words.
    const AttentionMark mark = hub.attention().mark(1);
    CHECK(mark.level == AttentionLevel::NeedsYou && mark.text == "Ada switched to Opus: out of Fable credits");
    // Nothing of the account: not known out, no "Out of credits".
    CHECK(hub.creditChecks().known("one").verdict != CreditVerdict::Out);
    CHECK(!hub.state().find(1)->credits.out);
    // Done once: no hold now, so nothing more.
    CHECK(hub.switchModelAfterLimit(1).empty() && r.configuredTo.size() == 1);
    // A session on another harness is left to its choice.
    MemoryStore other;
    CHECK(other.commit(1, {infoChange({"bo", "codex", "c", "gpt", ""}), SessionChange{nullptr, {}, paused}}, {}, 0,
        nullptr));
    Hub codex(other);
    CHECK(codex.switchModelAfterLimit(1).empty() && other.find(1)->driver.modelLimitPending);
}

// The person's /model while a model limit holds the work (Glenn, 2026-12-02; Hub::set, OutOfCredits.tla SwitchModel):
// to another model, the hold ends at once, the work goes on on the new model, and the switch is said; /effort alone,
// or the same model again, leaves the hold. A /model with no hold still prints nothing (Glenn, 2026-11-30: "I don't
// want the model change stuff printing").
void hub_model_switch_ends_the_hold() {
    MemoryStore store;
    DriverState paused;
    paused.nextTurn = 4;
    paused.modelLimitPending = true;
    paused.continuationPrompt = "continue my work";
    paused.exhaustedAccounts = {"one"};
    CHECK(store.commit(1, {infoChange({"ada", "claude", "one", "fable", "medium"}),
        SessionChange{nullptr, {}, paused}}, {}, 0, nullptr));
    RecordingResponder r;
    Hub hub(store, Limits{}, &r);
    std::string why;
    CHECK(hub.apply(act(ActionKind::SetEffort, 1, "high"), &why));
    CHECK(store.find(1)->driver.modelLimitPending && store.find(1)->info.effort == "high");
    CHECK(!hub.apply(act(ActionKind::SetModel, 1, "fable"), &why));
    CHECK(store.find(1)->driver.modelLimitPending);
    const std::size_t before = store.find(1)->transcript.size();
    auto pick = act(ActionKind::SetModel, 1, "opus");
    CHECK(hub.apply(pick, &why));
    const auto* result = store.find(1);
    CHECK(result->info.model == "opus" && !result->driver.modelLimitPending);
    CHECK(result->driver.continuationPrompt == "continue my work" && result->driver.exhaustedAccounts.empty());
    CHECK(result->transcript.size() == before + 1 && result->transcript.back()->text.starts_with("Switched to Opus"));
    CHECK(!r.configuredTo.empty() && r.configuredTo.back().second.model == "opus");
    // No hold: a /model prints nothing.
    CHECK(hub.apply(act(ActionKind::SetModel, 1, "sonnet"), &why));
    CHECK(store.find(1)->info.model == "sonnet" && store.find(1)->transcript.size() == before + 1);
}

void hub_stop_reaches_the_responder_once() {
    MemoryStore store;
    RecordingResponder r;
    Hub hub(store, Limits{}, &r);
    std::string why;
    // a session the server does not hold: refused, counted, and no session made
    CHECK(!hub.apply(Action{1, ActionKind::Stop, sid("ada"), "", "", {}}, &why, "w"));
    CHECK(why == "no session 1");
    CHECK(store.applied("w") == 1);
    CHECK(store.find(sid("ada")) == nullptr && hub.state().find(sid("ada")) == nullptr);
    CHECK(r.stopped.empty() && r.sentTo.empty());
    CHECK(hub.apply(ensure(2, "ada"), &why, "w"));
    CHECK(hub.apply(Action{3, ActionKind::Send, sid("ada"), "", "hi", {}}, &why, "w"));
    // a stop that carries text: refused, counted, and not passed on
    why.clear();
    CHECK(!hub.apply(Action{4, ActionKind::Stop, sid("ada"), "", "x", {}}, &why, "w"));
    CHECK(why == "a stop that carried text was not applied: a stop carries none");
    CHECK(store.applied("w") == 4);
    CHECK(r.stopped.empty());
    // a stop: to the responder, once, with nothing in the store
    const std::size_t entries = store.find(sid("ada"))->transcript.size();
    CHECK(hub.apply(Action{5, ActionKind::Stop, sid("ada"), "", "", {}}, &why, "w"));
    CHECK(r.stopped == std::vector<SessionId>{1});
    CHECK(r.sentTo.back() == "1 committed");
    CHECK(store.applied("w") == 5);
    CHECK(store.find(sid("ada"))->transcript.size() == entries);
    // the same number again is the store's to refuse, before the blank slate (Hub::apply) does anything: the Applier
    // never gives it twice
    CHECK(!hub.apply(Action{5, ActionKind::Stop, sid("ada"), "", "", {}}, &why, "w"));
    CHECK(r.stopped.size() == 1 && r.sentTo.back() == "1 committed");
}

void hub_stop_without_responder() {
    MemoryStore store;
    Hub hub(store);
    withSessions(hub, {"ada"});
    CHECK(hub.apply(Action{1, ActionKind::Send, sid("ada"), "", "hi", {}}));
    const Sessions before = hub.state();
    CHECK(hub.apply(Action{2, ActionKind::Stop, sid("ada"), "", "", {}}));
    SessionView expected = *before.find(1);
    ++expected.info.stopGeneration;
    CHECK(*hub.state().find(1) == expected);
}

// One window starts an upload. A second stops the AI in a different session before that upload gets a number.
// Exercise both schema directions and a server restart. A refusal consumes the number, never the stop.
void hub_cross_window_stop() {
    MemoryStore store;
    Hub hub(store);
    withSessions(hub, {"ada", "bea"});
    CHECK(hub.apply(Action{0, ActionKind::Create, 1, "ada", "", {}}));
    Sessions window;
    window.apply_string(hub.state().init_diff());
    const auto stamp = window.find(1)->info.stopGeneration;
    CHECK(stamp == 1 && window.find(3)->info.stopGeneration == stamp);
    Actions uploading;
    for (auto kind : {ActionKind::Send, ActionKind::Queue, ActionKind::TakeQueue}) {
        auto pending = act(kind, 1, kind == ActionKind::TakeQueue ? "" : "late");
        pending.stopGeneration = stamp;
        uploading.add(pending);
    }
    Action choice = act(ActionKind::ResolveLimit, 1, "account");
    choice.stopGeneration = stamp;
    choice.request = 17;
    uploading.add(choice);
    CHECK(hub.apply(Action{1, ActionKind::Stop, 3, "", "", {}}, nullptr, "other"));
    window.apply_string(hub.state().diff_from(window));
    CHECK(window.find(1)->info.stopGeneration == stamp + 1);
    CHECK(window.find(2)->info.stopGeneration == stamp);
    CHECK(hub.apply(Action{2, ActionKind::Stop, 3, "", "", {}}, nullptr, "other"));
    Hub restored(store);
    CHECK(restored.state().find(1)->info.stopGeneration == stamp + 2);
    std::string why;
    for (const Action& sent : Actions::parse(uploading.init_diff())) {
        CHECK(!restored.apply(sent, &why, "phone"));
        CHECK(why.find("not sent") != std::string::npos && store.applied("phone") == sent.num);
        CHECK(restored.stopped("ada") && store.find(1)->queue.empty());
        const auto& lines = store.find(1)->transcript;
        CHECK(lines.size() == sent.num && lines.back()->kind == EntryKind::Notice && lines.back()->answer &&
              lines.back()->text == why);
    }
    Sessions receipt;
    receipt.apply_string(restored.stateFor("", "phone").init_diff());
    CHECK(receipt.staleActions() == (std::vector<std::uint64_t>{1, 2}));
    CHECK(restored.stateFor("", "other").staleActions().empty());
    Action fresh{5, ActionKind::Send, 1, "", "after", {}};
    fresh.staleSeen = 2;
    fresh.stopGeneration = stamp + 3; // ahead guess must still be accepted
    CHECK(restored.apply(fresh, &why, "phone") && !restored.stopped("ada"));
    CHECK(restored.stateFor("", "phone").staleActions().empty());
    fresh.num++;
    fresh.stopGeneration = stamp + 1;
    CHECK(!restored.apply(fresh, &why, "phone")); // a later prompt never makes an old send current
    fresh.num++;
    fresh.stopGeneration = 0;
    CHECK(restored.apply(fresh, &why, "phone")); // a pre-generation window
}

void hub_queue_goes_to_the_responder() {
    MemoryStore store;
    RecordingResponder r;
    Hub hub(store, Limits{}, &r);
    withSessions(hub, {"ada"});
    CHECK(hub.apply(Action{1, ActionKind::Queue, sid("ada"), "", "later", {}}));
    CHECK(hub.state().find(sid("ada"))->queue == std::vector<std::string>{"later"});
    r.deliver = true;
    CHECK(hub.apply(Action{2, ActionKind::Queue, sid("ada"), "", "now", {}}));
    // the oldest left the queue, as the person's entry; the new one waits
    const SessionView* t = hub.state().find(sid("ada"));
    CHECK(t->queue == std::vector<std::string>{"now"});
    CHECK(t->entries.size() == 1 && t->entries[0]->kind == EntryKind::Person && t->entries[0]->text == "now");
    CHECK(r.sentTo.size() == 2 && r.sentTo[1] == "1 committed");
}

// No limit on the prompts queued for a busy AI (Glenn, 2026-11-30: "There should be no limit of queued messages"):
// with the default limits, 100 prompts of 400 bytes each (40,000 bytes, past the 32 KiB the old limit held) are all
// queued, none refused, in the order sent, in the hub's state and the store alike.
void hub_queue_has_no_limit() {
    MemoryStore store;
    RecordingResponder r;
    Hub hub(store, Limits{}, &r);
    withSessions(hub, {"ada"});
    std::vector<std::string> want;
    std::size_t bytes = 0;
    for (std::uint64_t i = 1; i <= 100; ++i) {
        std::string text = "q" + std::to_string(i) + " ";
        text.resize(400, 'x');
        bytes += text.size();
        std::string why;
        CHECK(hub.apply(Action{i, ActionKind::Queue, sid("ada"), "", text, {}}, &why));
        CHECK(why.empty());
        want.push_back(std::move(text));
    }
    CHECK(bytes > 32 * 1024);
    CHECK(hub.state().find(sid("ada"))->queue == want);
    CHECK(store.find(sid("ada"))->queue == want);
    CHECK(hub.state().find(sid("ada"))->entries.empty());     // no notice: nothing was refused
}

void memory_store_take_refusals() {
    MemoryStore store;
    std::string why;
    CHECK(store.commit(1, {infoChange(infoOf("ada"))}, "", 0, &why));
    CHECK(!store.commit(1, {takeQueued()}, "", 0, &why));
    CHECK(why == "session 1: a take from a queue with nothing left in it");
    // two takes of one prompt: the second finds nothing, and the step is taken whole or not at all
    CHECK(!store.commit(1, {SessionChange{nullptr, "one"}, takeQueued(), takeQueued()}, "", 0, &why));
    CHECK(store.find(1)->queue.empty());
    CHECK(store.commit(1, {SessionChange{nullptr, "one"}, SessionChange{nullptr, "two"}}, "", 0, &why));
    CHECK(store.commit(1, {takeQueued()}, "", 0, &why));
    CHECK(store.find(1)->queue == std::vector<std::string>{"two"});
}

void hub_open_entry() {
    MemoryStore store;
    Limits limits;
    limits.text = 8;
    Hub hub(store, limits);
    CHECK(!hub.setOpen(sid("ada"), "part"));                 // a session the store does not hold
    CHECK(hub.state().find(sid("ada")) == nullptr);
    withSessions(hub, {"ada"});
    CHECK(hub.apply(Action{1, ActionKind::Send, sid("ada"), "", "hi", {}}));
    CHECK(!hub.setOpen(sid("ada"), "123456789"));            // past the text limit
    CHECK(!hub.setOpen(sid("ada"), ""));                     // none to drop
    CHECK(hub.setOpen(sid("ada"), "part"));
    const SessionView* t = hub.state().find(sid("ada"));
    CHECK(t->entries.size() == 3 && !t->entries.back()->closed && t->entries.back()->text == "part");
    CHECK(t->entries.back()->kind == EntryKind::AI);
    CHECK(store.find(sid("ada"))->transcript.size() == 2);   // in memory only
    CHECK(!hub.setOpen(sid("ada"), "part"));                 // no change
    CHECK(hub.setOpen(sid("ada"), "part two"));
    CHECK(hub.state().find(sid("ada"))->entries.back()->text == "part two");
    CHECK(hub.setOpen(sid("ada"), ""));
    CHECK(hub.state().find(sid("ada"))->entries.size() == 2);
    // a new hub over the same store has none: the open entry is not durable
    CHECK(hub.setOpen(sid("ada"), "lost"));
    Hub again(store, limits);
    CHECK(again.state().find(sid("ada"))->entries.size() == 2);
}

std::vector<AIInfo> ais2();

// A session's activity and a tool line cross the wire; a change of activity alone is a change of the state; an
// activity this build does not know reads busy.
void sessions_activity_and_tool_lines() {
    std::vector<EntryRef> t = {entry(EntryKind::Person, "q"), entry(EntryKind::Tool, "Bash: ls src")};
    SessionView busy = tailFor("ada", t, {}, Tail{});
    busy.activity = Activity::Busy;
    SessionView down = busy;
    down.activity = Activity::Down;
    const Sessions a({std::make_shared<const SessionView>(busy)});
    const Sessions b({std::make_shared<const SessionView>(down)});
    CHECK(!(a == b));
    Sessions c;
    c.apply_string(a.init_diff());
    CHECK(c == a && c.find(sid("ada"))->activity == Activity::Busy);
    CHECK(c.find(sid("ada"))->entries[1]->kind == EntryKind::Tool);
    const std::string d = b.diff_from(a);
    CHECK(!d.empty());
    c.apply_string(d);
    CHECK(c == b && c.find(sid("ada"))->activity == Activity::Down);
    // An activity a later version adds reads busy: wire_unit_versions.
}

// Two sessions, ada with an open reply and a queued prompt and bo idle, for the state file tests.
Sessions mainState(const std::string& open) {
    const std::vector<EntryRef> ada = {entry(EntryKind::Person, "Why did the nightly go red?"),
        entry(EntryKind::AI, "Looking at the log."), entry(EntryKind::Notice, "Stopped.")};
    const std::vector<EntryRef> bo = {entry(EntryKind::Person, "hi")};
    SessionView a = tailOf(1, SessionInfo{"ada", "claude", "work", "opus", "high"}, ada, {"after that, the PR"}, Tail{},
        entry(EntryKind::AI, open, false));
    SessionView b = tailOf(2, SessionInfo{"bo", "claude", "", "", ""}, bo, {}, Tail{});
    return Sessions({std::make_shared<const SessionView>(a), std::make_shared<const SessionView>(b)});
}

std::string fixture(const std::string& name) {
    std::ifstream in(std::string(NEXUS_SYNC_FIXTURES) + "/" + name, std::ios::binary);
    CHECK(static_cast<bool>(in));
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

// The mirror gives each entry its index on the server (Entry::origin, 1 + the index; 0 for the window's own), which
// the find bar's cursor keys by.
void mirror_gives_each_entry_its_server_index() {
    Model m({{"ada", "m"}});
    Mirror mirror;
    auto v = std::make_shared<SessionView>();
    v->id = 1;
    v->info = SessionInfo{"ada", "claude", {}, {}, {}};
    v->first = 4;
    v->entries = {entry(EntryKind::Person, "hi"), entry(EntryKind::Bus, "nexus/emma\nStatus\n\nAll green.")};
    mirror.apply(m, Sessions({v}));
    const auto& t = m.tab(0).transcript;
    CHECK(t.size() == 3);   // the notice of the four not shown, then the two
    if (t.size() != 3) return;
    CHECK(t[0].origin == 0 && t[1].origin == 5 && t[2].origin == 6 && t[2].kind == EntryKind::Bus);
}

// The server's dashboards cross the wire as SessionsDiff.dashboards, appended to the tables: whole in
// every diff, read back as sent and in order, for none, one and several; equal states diff to nothing, and a change to
// the list alone (an address, a name, the order, one fewer) makes a diff.
void sessions_dashboards_appended() {
    using List = std::vector<Dashboard>;
    const List one{{"Dashboard", "http://100.64.0.1:8080/"}};
    const List several{{"Dashboard", "http://100.64.0.1:8080/"}, {"Build farm", "https://ci.example/board"},
        {"\xc3\x9c" "n\xc3\xaf" "code", "http://h:1/"}};
    for (std::uint32_t format : {kMinPeer, kStateFormat}) {
        for (const List& list : {List{}, one, several}) {
            Sessions a;
            a.setFormat(format);
            a.setDashboards(list);
            Sessions b;
            b.setFormat(format);
            b.apply_string(a.init_diff());
            CHECK(b.dashboards() == list);
            CHECK(b == a && a.diff_from(b).empty());
        }
        Sessions a;
        a.setFormat(format);
        a.setDashboards(several);
        Sessions b;
        b.setFormat(format);
        b.apply_string(a.init_diff());
        List moved = several;
        moved[0].url = "http://100.64.0.2:8080/";
        List renamed = several;
        renamed[1].name = "CI";
        const List reordered{several[2], several[0], several[1]};
        const List fewer{several[0], several[2]};
        Sessions at = a;
        List identified = several;
        identified[0].id = "sprint";
        for (const List& next : {identified, moved, renamed, reordered, fewer, List{}, one}) {
            Sessions changed = at;
            changed.setDashboards(next);
            CHECK(!(changed == at) && !changed.diff_from(at).empty());
            b.apply_string(changed.diff_from(at));
            CHECK(b.dashboards() == next);
            at = changed;
        }
    }
}

// The instance crosses the wire with its session: a diff that sends one session carries its instance, and a kept one
// keeps its own.
void sessions_instance_appended() {
    auto with = [](const std::string& ada, const std::string& bo) {
        std::vector<SessionRef> v;
        for (const auto& [name, inst] : {std::pair<std::string, std::string>{"ada", ada}, {"bo", bo}}) {
            SessionView t = tailOf(sid(name), SessionInfo{name, "claude", "work", "", "", inst},
                {entry(EntryKind::Person, "hi")}, {}, Tail{});
            v.push_back(std::make_shared<const SessionView>(std::move(t)));
        }
        return Sessions(std::move(v));
    };
    SessionView one = tailOf(sid("ada"), SessionInfo{"ada", "claude", "work", "", "", "studio"},
        {entry(EntryKind::Person, "hi")}, {}, Tail{});
    Sessions b({std::make_shared<const SessionView>(one)});
    Sessions c;
    c.apply_string(b.init_diff());
    CHECK(c == b && c.find(sid("ada"))->info.instance == "studio");
    // One session sent, one kept.
    const Sessions both = with("studio", "");
    const Sessions moved = with("studio", "laptop");
    Sessions d;
    d.apply_string(both.init_diff());
    CHECK(d == both);
    d.apply_string(moved.diff_from(both));
    CHECK(d == moved && d.find(sid("bo"))->info.instance == "laptop" && d.find(sid("ada"))->info.instance == "studio");
}

// The link's format is the older of the two stated, and a floor refuses an older end in one plain line: below 6 today
// (kMinPeer).
void link_formats_agree() {
    CHECK(linkFormat(1, kStateFormat) == 1);
    CHECK(linkFormat(kStateFormat, 1) == 1);
    CHECK(linkFormat(kStateFormat + 5, kStateFormat) == kStateFormat);
    CHECK(!windowRefusal(kMinPeer - 1).empty() && !serverRefusal(kMinPeer - 1).empty());
    CHECK(windowRefusal(kMinPeer).empty() && serverRefusal(kMinPeer).empty());
    CHECK(windowRefusal(kStateFormat).empty() && serverRefusal(kStateFormat).empty());
    const std::string window = windowRefusal(1, 2);
    CHECK(window.find("too old") != std::string::npos && window.find('\n') == std::string::npos);
    const std::string server = serverRefusal(1, 2);
    CHECK(server.find("nexus-server is too old") != std::string::npos && server.find("nexus-server stop") !=
        std::string::npos && server.find('\n') == std::string::npos);
}

// Each end's Hello against the other's: refused only when the other's proto is below this end's min_peer, in one plain
// line naming which end is too old; every other pairing works, at the older of the two protos. The Hello as text reads
// back as it was, and text that is not a Hello is refused with why.
void hello_min_peer() {
    const Hello now = kHello;
    CHECK(now.proto == kStateFormat && now.minPeer == kMinPeer);
    // A window and a server of any two protos at or above the other's min_peer: no refusal either way.
    for (std::uint32_t w = 1; w <= 6; ++w) {
        for (std::uint32_t s = 1; s <= 6; ++s) {
            const Hello window{w, 1};
            const Hello server{s, 1};
            CHECK(refusalOfWindow(window, server).empty() && refusalOfServer(server, window).empty());
            CHECK(linkFormat(w, s) == (w < s ? w : s));
        }
    }
    // A server that works only with windows from proto 5: a window of 4 is refused by the server, and told to update
    // nexus; one of 5 or 6 is served.
    const Hello strictServer{6, 5};
    const std::string old = refusalOfWindow(Hello{4, 1}, strictServer);
    CHECK(old.find("This window is too old") == 0 && old.find("update nexus.") != std::string::npos);
    CHECK(old.find('\n') == std::string::npos);
    CHECK(refusalOfWindow(Hello{5, 1}, strictServer).empty() && refusalOfWindow(Hello{6, 1}, strictServer).empty());
    // A window that works only with servers from proto 5: a server of 4 is refused, by the window and, when the
    // server hears the window's Hello, by the server too, with the same line, which says to update nexus-server.
    const Hello strictWindow{6, 5};
    const std::string fromWindow = refusalOfServer(Hello{4, 1}, strictWindow);
    const std::string fromServer = refusalOfWindow(strictWindow, Hello{4, 1});
    CHECK(fromWindow.find("nexus-server is too old") == 0 && fromWindow == fromServer);
    CHECK(refusalOfServer(Hello{5, 1}, strictWindow).empty());
    // An end from before Hello: it speaks the format it stated, and works with every older one. This build refuses it
    // either way round (below kMinPeer and kOldestServer); two such ends would link to each other.
    CHECK(statedFormat(0) == (Hello{1, 1}) && statedFormat(3) == (Hello{3, 1}));
    CHECK(!refusalOfWindow(statedFormat(0)).empty() && !refusalOfServer(statedFormat(3)).empty());
    CHECK(refusalOfServer(statedFormat(3), statedFormat(3)).empty());
    // The text form.
    Hello read;
    std::string why;
    CHECK(readHello(helloText(Hello{7, 2}), &read, &why) && read == (Hello{7, 2}));
    for (const std::string& bad : {std::string(), std::string("0"), std::string("zz"), std::string("ABCD"),
                                   std::string("00"), helloText(Hello{0, 1}), std::string(2000, 'a')}) {
        why.clear();
        CHECK(!readHello(bad, &read, &why) && !why.empty() && why.find('\n') == std::string::npos);
    }
}

// Format 4: an entry whose kind this build does not know reads as a notice, never failing the read; here one whose
// writer set no kind (None, as a later version's kind reads; wire_unit_versions sends a real later kind).
void sessions_unknown_kind_is_a_notice() {
    const std::string bytes = synctest::craftedUnsetKindDiff();
    CHECK(!bytes.empty());
    Sessions read;
    read.apply_string(bytes);
    const SessionView* v = read.find(1);
    CHECK(v != nullptr && v->entries.size() == 1);
    if (v != nullptr && v->entries.size() == 1) {
        CHECK(v->entries[0]->kind == EntryKind::Notice && v->entries[0]->text == "a later kind");
        CHECK(v->activity == Activity::Idle);   // absent: its declared default
    }
}

// Format 4 carries text as schema's text, well-formed UTF-8 with no zero byte. Text that is not reaches the window with
// each such byte as U+FFFD, the diff never refused; an open entry of such text grows by whole sends (never an offset
// into bytes the window holds otherwise), and the window's entry keeps up.
void sessions_text_not_utf8() {
    const std::string bad = std::string("ok \xff\x00 and \xc3", 11);
    const std::string shown = "ok \xEF\xBF\xBD\xEF\xBF\xBD and \xEF\xBF\xBD";
    auto state = [](const std::string& text, bool closed, bool queued = true) {
        SessionView v = tailFor("ada", {entry(EntryKind::AI, text, closed)},
            queued ? std::vector<std::string>{text} : std::vector<std::string>{}, Tail{});
        return Sessions({std::make_shared<const SessionView>(std::move(v))});
    };
    const Sessions a = state(bad, false);
    const Sessions b = state(bad + " more", false);
    const Sessions c = state(bad + " more, done", true);
    Sessions window;
    window.apply_string(a.init_diff());
    window.apply_string(b.diff_from(a));
    window.apply_string(c.diff_from(b));
    const SessionView* v = window.find(sid("ada"));
    CHECK(v != nullptr && v->entries.size() == 1);
    if (v != nullptr && v->entries.size() == 1) {
        CHECK(v->entries[0]->text == shown + " more, done" && v->entries[0]->closed);
        CHECK(v->queue == std::vector<std::string>{shown + " more, done"});
    }
    // Good text still grows by its tail alone.
    const Sessions g1 = state(std::string(3000, 'g'), false, false);
    const Sessions g2 = state(std::string(3000, 'g') + "h", false, false);
    CHECK(g2.diff_from(g1).size() < 400);
    Sessions k = g1;
    k.apply_string(g2.diff_from(g1));
    CHECK(k == g2);
}

// An open entry whose text ends inside a UTF-8 character, then grows to complete it. The window holds the cut text with
// U+FFFD (three bytes where the server's has one), so the growth goes whole; before, it went as a growth from the
// server's length, which the window refused on every diff from that state, and the window froze.
void sessions_growth_across_a_split_character() {
    const auto state = [](const std::string& text, bool closed) {
        SessionView v = tailFor("ada", {entry(EntryKind::AI, text, closed)}, {}, Tail{});
        return Sessions({std::make_shared<const SessionView>(std::move(v))});
    };
    const Sessions s0;
    const Sessions s1 = state("ab\xC3", false);
    const Sessions s2 = state("ab\xC3\xA9", false);
    const Sessions s3 = state("ab\xC3\xA9 and more", true);
    Sessions window = s0;
    window.apply_string(s1.diff_from(s0));
    const SessionView* held = window.find(sid("ada"));
    CHECK(held != nullptr && held->entries.size() == 1 && held->entries[0]->text == "ab\xEF\xBF\xBD");
    // mosh diffs each newer state from the one the window acknowledged, s1, until the window acknowledges another.
    for (const Sessions* next : {&s2, &s3}) {
        Sessions w = window;
        bool refused = false;
        try {
            w.apply_string(next->diff_from(s1));
        } catch (const BadDiff&) {
            refused = true;
        }
        CHECK(!refused);
        CHECK(!refused && w == *next);
    }
    // And from s2, whose text is whole, the growth goes as its tail alone.
    Sessions w = window;
    w.apply_string(s2.diff_from(s1));
    const std::string d = s3.diff_from(s2);
    w.apply_string(d);
    CHECK(w == s3);
}

bool refusedAsBadDiff(const std::function<void()>& f, const std::string& saying) {
    try {
        f();
    } catch (const BadDiff& e) {
        return std::string(e.what()).find(saying) != std::string::npos;
    }
    return false;
}

// The bytes of a diff and the bytes a read allocates for it.
long long wireBytes(const std::string& bytes) {
    return static_cast<long long>(bytes.size());
}

// The most like items whose diff, `of(count)`, measures at most `cap` by `size` (its bytes, or what a read allocates for
// it), with that diff and the one of one item more, which measures past it. Measured on this build, never typed in: an
// estimate from two small counts (a part per item and a fixed part), then stepped to the boundary, since a length's
// varint grows by a byte or two between the small counts and the large one.
struct AtTheCap {
    std::size_t count = 0;
    std::string within;   // of(count): measures at most cap
    std::string past;     // of(count + 1): measures past it
    bool found = false;
};

// The count of like items at which `of(count)` reaches `cap` by `size`, estimated from two small counts (a part per item
// and a fixed part); 0 when they do not measure.
std::size_t estimatedAt(const std::function<std::string(std::size_t)>& of, long long (*size)(const std::string&),
    long long cap) {
    const long long a = size(of(1000));
    const long long b = size(of(2000));
    const long long per = (b - a) / 1000;
    if (a <= 0 || per <= 0) {
        return 0;
    }
    return static_cast<std::size_t>((cap - (b - 2000 * per)) / per);
}

AtTheCap atTheCap(const std::function<std::string(std::size_t)>& of, long long (*size)(const std::string&),
    long long cap) {
    AtTheCap out;
    std::size_t n = estimatedAt(of, size, cap);
    if (n == 0) {
        return out;
    }
    std::string at = of(n);
    std::string next = of(n + 1);
    for (int steps = 0; steps < 16; ++steps) {
        if (size(at) > cap) {
            next = std::move(at);
            at = of(--n);
        } else if (size(next) <= cap) {
            at = std::move(next);
            next = of(++n + 1);
        } else {
            out.count = n;
            out.within = std::move(at);
            out.past = std::move(next);
            out.found = true;
            return out;
        }
    }
    return out;
}

// The caps on a format 4 read (sync/codec.h): a diff of up to kMaxDiffBytes reads, one byte more is refused before it
// is measured; a region of up to kMaxReadBytes is allocated, one byte more is refused before it is; and bytes crafted to
// load into far more than they are (many tiny elements) are refused whole, the state left as it was.
void format4_read_caps() {
    const std::string longer = "longer than the link carries";
    const std::string past = "one read allocates";
    CHECK(!refusedAsBadDiff([] { codec::checkDiffSize(codec::kMaxDiffBytes, "diff"); }, longer));
    CHECK(refusedAsBadDiff([] { codec::checkDiffSize(codec::kMaxDiffBytes + 1, "diff"); }, longer));
    CHECK(!refusedAsBadDiff([] {
        codec::checkReadSize(1000, static_cast<std::int64_t>(codec::kMaxReadBytes), "diff");
    }, past));
    CHECK(refusedAsBadDiff([] {
        codec::checkReadSize(1000, static_cast<std::int64_t>(codec::kMaxReadBytes) + 1, "diff");
    }, past));
    CHECK(refusedAsBadDiff([] { codec::checkReadSize(1000, -1, "diff"); }, "does not load"));

    // A real diff of exactly kMaxDiffBytes: one open entry, its text sized to make the diff that long.
    const auto withText = [](std::size_t n) {
        SessionView v = tailFor("ada", {entry(EntryKind::AI, std::string(n, 't'), false)}, {}, Tail{});
        return Sessions({std::make_shared<const SessionView>(std::move(v))});
    };
    std::size_t n = codec::kMaxDiffBytes - 4096;
    std::string full = withText(n).init_diff();
    for (int tries = 0; tries < 16 && full.size() != codec::kMaxDiffBytes; ++tries) {
        n = n + codec::kMaxDiffBytes - full.size();
        full = withText(n).init_diff();
    }
    CHECK(full.size() == codec::kMaxDiffBytes);
    Sessions got;
    got.apply_string(full);
    CHECK(got == withText(n));
    Sessions before = got;
    CHECK(refusedAsBadDiff([&] { got.apply_string(full + "x"); }, longer));
    CHECK(got == before);
    CHECK(refusedAsBadDiff([&] { (void)Actions::parse(std::string(codec::kMaxDiffBytes + 1, 'a')); }, longer));

    // Crafted: sessions the window is told it holds unchanged, each an id alone, which loads into a whole session: one
    // more than load within kMaxReadBytes, in a diff far under kMaxDiffBytes. Refused, and the window keeps its state.
    // The counts here and below come from the sizes measured on this build, never typed in, so a field added to a table
    // moves them with it (paste_url moved a sign-in flow from 56 bytes loaded to 64, #859).
    const auto sessionsOf = [](std::size_t count) {
        codec::SessionsChange many;
        many.sessions.resize(count);
        for (std::size_t i = 0; i < count; ++i) {
            many.sessions[i].id = i + 1;
        }
        return codec::writeTables(many);
    };
    const AtTheCap sessionsRead = atTheCap(sessionsOf, synctest::sessionsLoadBytes,
        static_cast<long long>(codec::kMaxReadBytes));
    CHECK(sessionsRead.found);
    const std::string& crafted = sessionsRead.past;
    CHECK(crafted.size() <= codec::kMaxDiffBytes);
    CHECK(synctest::sessionsLoadBytes(crafted) > static_cast<long long>(codec::kMaxReadBytes));
    int unknown = 0;
    CHECK(refusedAsBadDiff([&] { (void)codec::readTables(crafted, &unknown); }, past));
    Sessions small = withText(10);
    const Sessions kept = small;
    CHECK(refusedAsBadDiff([&] { small.apply_string(crafted); }, past));
    CHECK(small == kept);

    // The sign-in's field under the same caps. A flow that is an id alone loads into several times its bytes, more than
    // the four times kMaxReadBytes allows a diff of kMaxDiffBytes, so near kMaxDiffBytes the flows pass kMaxReadBytes:
    // the most flows that load within it read, as any diff under both caps does; one flow more, still under the link's
    // cap, is past what one read allocates and is refused; one flow more than the link carries is refused before it is
    // measured. The window keeps its state either way.
    const auto flowsOf = [](std::size_t count) {
        codec::SessionsChange flows;
        flows.offers.resize(count);
        for (std::size_t i = 0; i < count; ++i) {
            flows.offers[i].id = i + 1;
        }
        return codec::writeTables(flows);
    };
    const AtTheCap flowsRead = atTheCap(flowsOf, synctest::sessionsLoadBytes,
        static_cast<long long>(codec::kMaxReadBytes));
    CHECK(flowsRead.found);
    const std::string& within = flowsRead.within;
    CHECK(within.size() <= codec::kMaxDiffBytes);
    CHECK(synctest::sessionsLoadBytes(within) <= static_cast<long long>(codec::kMaxReadBytes));
    CHECK(codec::readTables(within, &unknown).offers.size() == flowsRead.count);
    const std::string& pastFlows = flowsRead.past;
    CHECK(pastFlows.size() <= codec::kMaxDiffBytes);
    CHECK(synctest::sessionsLoadBytes(pastFlows) > static_cast<long long>(codec::kMaxReadBytes));
    CHECK(refusedAsBadDiff([&] { (void)codec::readTables(pastFlows, &unknown); }, past));
    CHECK(refusedAsBadDiff([&] { small.apply_string(pastFlows); }, past));
    CHECK(small == kept);
    // Past the link's cap by a few flows, so a length's varint a byte longer than the estimate's cannot hold it under.
    const std::size_t linkCarries = estimatedAt(flowsOf, wireBytes, static_cast<long long>(codec::kMaxDiffBytes));
    CHECK(flowsRead.count < linkCarries);   // else no count is under the link's cap and past the read's
    const std::string longerFlows = flowsOf(linkCarries + 4);
    CHECK(longerFlows.size() > codec::kMaxDiffBytes);
    CHECK(refusedAsBadDiff([&] { (void)codec::readTables(longerFlows, &unknown); }, longer));
    CHECK(refusedAsBadDiff([&] { small.apply_string(longerFlows); }, longer));
    CHECK(small == kept);
}

// The format 4 read path under damage: fixed seeds, a few thousand mutated copies of real sessions diffs and actions
// diffs (bits flipped, bytes changed, cut short, bytes added and removed, lengths overwritten). Every read either takes
// the bytes or throws BadDiff and nothing else; a refused read leaves the state as it was; and a state or actions it
// takes write back out and read again as the same.
std::string mutated(const std::string& m, Rng& rng) {
    std::string out = m;
    const std::size_t rounds = 1 + rng.below(3);
    for (std::size_t r = 0; r < rounds; ++r) {
        if (out.empty()) {
            out.push_back(static_cast<char>(rng.below(256)));
            continue;
        }
        const std::size_t at = rng.below(out.size());
        switch (rng.below(7)) {
            case 0:
                out[at] = static_cast<char>(out[at] ^ static_cast<char>(1u << rng.below(8)));
                break;
            case 1:
                out[at] = static_cast<char>(rng.below(256));
                break;
            case 2:
                out.resize(at);
                break;
            case 3:
                out.insert(out.begin() + static_cast<std::ptrdiff_t>(at), static_cast<char>(rng.below(256)));
                break;
            case 4:
                out.erase(at, 1);
                break;
            case 5:
                for (std::size_t k = at; k < out.size() && k < at + 8; ++k) {
                    out[k] = static_cast<char>(0xFF);
                }
                break;
            default:
                out.insert(at, out.substr(rng.below(out.size()), 1 + rng.below(16)));
                break;
        }
    }
    return out;
}

void format4_read_fuzz() {
    int accepted = 0;
    int refused = 0;
    int other = 0;
    // Sessions: pairs of states from random histories, the diff of the later from the earlier, with secret requests in
    // some, and the server's list of AIs in every form: none known, known and empty, a list arriving, and a list
    // that changes (a name that is not ASCII, and a long one, among them).
    for (std::uint64_t seed = 1; seed <= 6; ++seed) {
        Rng rng{seed};
        History h;
        std::vector<Sessions> states{Sessions()};
        for (int i = 0; i < 30; ++i) {
            h.step(rng);
            states.push_back(h.state());
        }
        Sessions to = states.back();
        if (seed % 2 == 0) {
            SecretRequest q;
            q.id = seed;
            q.account = "acct";
            q.what = "a token";
            q.asker = 1;
            q.askerName = "ada";
            q.why = "to log in";
            to.setRequests({q});
        }
        Sessions from = states[states.size() / 2];
        const std::vector<ServerAI> before = {{"ada"}, {"bo"}};
        const std::vector<ServerAI> after = {{"bo"}, {"zhi y\xc7\x8e w\xc3\xa9n"}, {std::string(200, 'c')}};
        switch (seed % 4) {
            case 0:
                break;                      // no list on either side, as from a server before it
            case 1:
                to.setAIs(after);       // a list arriving
                break;
            case 2:
                from.setAIs(before);    // a list that changes
                to.setAIs(after);
                break;
            default:
                from.setAIs(before);    // known, then known and empty
                to.setAIs({});
                break;
        }
        // The sign-in flows (format 5): in half the seeds, one seen by every window and one held by this window, its
        // URL as bytes; so the fuzz reaches SessionsDiff.signins, its caps and its bytes field.
        if (seed % 3 != 0) {
            SignInOffer everyone;
            everyone.id = seed;
            everyone.account = "acct";
            everyone.provider = "claude";
            everyone.opener = "*";
            everyone.host = "studio";
            SignInOffer held = everyone;
            held.id = seed + 1;
            held.opener = "claim-test";
            held.url = SecretValue("https://sign-in.test/authorize?state=test-state");
            to.setOffers({everyone, held});
            if (seed == 1) {
                // SEC-16: pasteUrl-only SignInOffer exercises wiping() arena and wipingAlloc guards integer overflow.
                SignInOffer pasteOnly = everyone;
                pasteOnly.id = seed + 2;
                pasteOnly.opener = "claim-paste";
                pasteOnly.pasteUrl = SecretValue("https://sign-in.test/paste?state=test-paste");
                codec::SessionsChange pasteOnlyChange;
                pasteOnlyChange.offers = {pasteOnly};
                int pasteUnknown = 0;
                CHECK(codec::readTables(codec::writeTables(pasteOnlyChange), &pasteUnknown).offers ==
                      std::vector<SignInOffer>{pasteOnly});
                CHECK(codec::shared::wipingAlloc(nullptr, std::numeric_limits<int64_t>::max()) == nullptr);
            }
        }
        const std::string diff = to.diff_from(from);
        Sessions check = from;
        check.apply_string(diff);
        CHECK(check == to);
        for (int k = 0; k < 500; ++k) {
            const std::string m = mutated(diff, rng);
            Sessions w = from;
            try {
                w.apply_string(m);
                ++accepted;
                Sessions again;
                again.apply_string(w.init_diff());
                CHECK(again == w);
                Sessions step = from;
                step.apply_string(w.diff_from(from));
                CHECK(step == w);
            } catch (const BadDiff&) {
                ++refused;
                CHECK(w == from);
            } catch (const std::exception& e) {
                ++other;
                std::fprintf(stderr, "format4_read_fuzz: sessions seed %llu case %d threw %s\n",
                    static_cast<unsigned long long>(seed), k, e.what());
            }
        }
    }
    // Actions: held actions of every kind, a secret's answer and a sign-in callback's query among them, as the window
    // sends them.
    for (std::uint64_t seed = 11; seed <= 14; ++seed) {
        Rng rng{seed};
        Actions held(1);
        for (int i = 0; i < 12; ++i) {
            Action a = act(static_cast<ActionKind>(1 + rng.below(static_cast<std::uint64_t>(kLastActionKind))),
                1 + rng.below(3), randomText(rng), kTabNames[rng.below(3)]);
            a.account = rng.chance(2) ? "acct" : "";
            a.request = rng.below(4);
            if (a.kind == ActionKind::SecretAnswer) {
                a.secret = SecretValue("hunter2");
            }
            if (a.kind == ActionKind::SignInCallback) {
                a.secret = SecretValue("code=test-code&state=test-state");
            }
            held.add(std::move(a));
        }
        const std::string diff = held.diff_from(Actions(1));
        for (int k = 0; k < 500; ++k) {
            const std::string m = mutated(diff, rng);
            Actions w(1);
            try {
                const std::vector<Action> got = Actions::parse(m);
                CHECK(!got.empty() || m.empty());   // no bytes is no actions; any bytes hold at least one
                if (!got.empty()) {
                    int unknown = 0;
                    const std::vector<Action> again =
                        codec::readActionsTables(codec::writeActionsTables(got.front().num, got, 0), &unknown);
                    CHECK(again == got);
                }
                w.apply_string(m);
                ++accepted;
            } catch (const BadDiff&) {
                ++refused;
                CHECK(w == Actions(1));
            } catch (const std::exception& e) {
                ++other;
                std::fprintf(stderr, "format4_read_fuzz: actions seed %llu case %d threw %s\n",
                    static_cast<unsigned long long>(seed), k, e.what());
            }
        }
    }
    CHECK(other == 0);
    CHECK(accepted > 0 && refused > 0);
}

// A state file says its format and is read in it: this build's round trip; one of a later format read as this build
// reads a later server's; and refused, in one line, what is not a state file, and a state below the floor (kMinPeer).
void state_files() {
    Sessions busy = mainState("The nightly");
    std::string why;
    Sessions read;
    CHECK(stateFile(busy).rfind("nexus-state " + std::to_string(kStateFormat) + "\n", 0) == 0);
    CHECK(readStateFile(stateFile(busy), &read, &why) && read == busy);
    CHECK(readStateFile("nexus-state 6\n" + busy.init_diff(), &read, &why) && read == busy);
    CHECK(readStateFile("nexus-state 9\n" + busy.init_diff(), &read, &why) && read == busy);
    for (const std::string& bad : {std::string(), std::string("nexus-state\n"), std::string("nexus-state 0\n"),
                                   std::string("nexus-state 2x\n"), busy.init_diff()}) {
        why.clear();
        CHECK(!readStateFile(bad, &read, &why) && why.find("not a state file") == 0 && why.find('\n') ==
              std::string::npos);
    }
    why.clear();
    CHECK(!readStateFile("nexus-state 6\nnot a diff", &read, &why) && why.find("not a state of format 6") == 0);
    for (std::uint32_t old = 1; old < kMinPeer; ++old) {
        why.clear();
        CHECK(!readStateFile("nexus-state " + std::to_string(old) + "\n" + busy.init_diff(), &read, &why));
        CHECK(why == "a state of format " + std::to_string(old) + ", older than this build reads (6 on)");
    }
}

// The hub's activity of a session: in memory only, Idle until set, refused for a session the store does not hold.
void hub_activity() {
    MemoryStore store;
    Hub hub(store);
    CHECK(!hub.setActivity(sid("ada"), Activity::Busy));
    withSessions(hub, {"ada", "bo"});
    CHECK(hub.state().find(sid("ada"))->activity == Activity::Idle);
    CHECK(!hub.setActivity(sid("ada"), Activity::Idle));     // no change
    const SessionRef bo = hub.state().sessions()[1];
    CHECK(hub.setActivity(sid("ada"), Activity::Busy));
    CHECK(hub.state().find(sid("ada"))->activity == Activity::Busy);
    CHECK(hub.state().sessions()[1] == bo);                  // the other session is shared, untouched
    CHECK(!hub.setActivity(sid("ada"), Activity::Busy));
    CHECK(hub.setActivity(sid("ada"), Activity::Down));
    CHECK(hub.state().find(sid("ada"))->activity == Activity::Down);
    // it stays as the session changes
    CHECK(hub.apply(Action{1, ActionKind::Send, sid("ada"), "", "hi", {}}));
    CHECK(hub.state().find(sid("ada"))->activity == Activity::Down);
    CHECK(hub.setActivity(sid("ada"), Activity::Idle));
    CHECK(hub.state().find(sid("ada"))->activity == Activity::Idle);
    // a new hub over the same store starts Idle: not durable
    CHECK(hub.setActivity(sid("bo"), Activity::Busy));
    Hub again(store);
    CHECK(again.state().find(sid("bo"))->activity == Activity::Idle);
}

void mirror_signed_out_console() {
    Model model(ais2());
    Mirror mirror;
    std::vector<EntryRef> rows = {entry(EntryKind::AI, "previous conversation")};
    auto update = [&] {
        auto session = tailFor("ada", rows, {}, Tail{});
        session.info.account = "work";
        mirror.apply(model, Sessions({std::make_shared<const SessionView>(session)}));
    };
    update();
    model.set_draft(0, "new draft");
    model.restore_held(0, "pending prompt");
    model.append(1, Entry{EntryKind::AI, "other console"});
    rows.push_back(entry(EntryKind::AI, "Signed out of work in nexus."));
    update();
    CHECK(model.tab(0).transcript.size() == 2);
    rows.push_back(entry(EntryKind::Notice, "Signed out of work in nexus."));
    rows.push_back(entry(EntryKind::Notice, "work needs signing in: show nexus's window (its hotkey) to sign in in the browser"));
    update();
    update();
    CHECK(model.tab(0).transcript.empty());
    CHECK(model.tab(0).draft == "new draft" && model.tab(0).held == "pending prompt");
    CHECK(model.tab(1).transcript.size() == 1);
    rows.push_back(entry(EntryKind::AI, "new conversation"));
    update();
    CHECK(model.tab(0).transcript.size() == 1 && model.tab(0).transcript.front().text == "new conversation");
}

// The mirror holds the activity of the session a tab shows from the last state applied that held it.
void mirror_activity() {
    Model m(ais2());
    Mirror mirror;
    const std::size_t id = m.tab(0).id;
    CHECK(mirror.activity(id) == nullptr);
    std::vector<EntryRef> t = {entry(EntryKind::Person, "q")};
    SessionView v = tailFor("ada", t, {}, Tail{});
    v.activity = Activity::Busy;
    CHECK(mirror.apply(m, Sessions({std::make_shared<const SessionView>(v)})));
    CHECK(mirror.activity(id) != nullptr && *mirror.activity(id) == Activity::Busy);
    CHECK(!mirror.apply(m, Sessions({std::make_shared<const SessionView>(v)})));    // the same: no change
    v.activity = Activity::Idle;
    CHECK(mirror.apply(m, Sessions({std::make_shared<const SessionView>(v)})));     // the activity alone changed
    CHECK(*mirror.activity(id) == Activity::Idle);
    CHECK(mirror.activity(m.tab(1).id) == nullptr);          // bo's: no state has held one
    CHECK(mirror.apply(m, Sessions()));                       // a state without the session
    CHECK(mirror.activity(id) == nullptr);
}

// A state without the tab's session takes its open entry with it: no growing text is left to draw beside the grey
// cursor.
void mirror_drops_open_with_the_session() {
    Model m(ais2());
    Mirror mirror;
    const std::size_t id = m.tab(0).id;
    SessionView v = tailFor("ada", {entry(EntryKind::Person, "q")}, {}, Tail{}, entry(EntryKind::AI, "gro", false));
    v.activity = Activity::Busy;
    CHECK(mirror.apply(m, Sessions({std::make_shared<const SessionView>(v)})));
    CHECK(mirror.open(id) != nullptr && mirror.open(id)->text == "gro");
    CHECK(mirror.apply(m, Sessions()));
    CHECK(mirror.open(id) == nullptr);
    CHECK(mirror.activity(id) == nullptr);
    CHECK(!mirror.apply(m, Sessions()));      // nothing left to drop
}

// The state cursor from the server's state only: Lost (the hollow outline, never the idle grey) whenever the link is
// lost or no state has held the session, so never blue or grey on stale state; otherwise the session's activity, which
// a link quiet for less than kQuietMs keeps (a working AI stays blue through a heartbeat's gap).
void cursor_from_the_servers_state() {
    Model m(ais2());
    Mirror mirror;
    const std::size_t id = m.tab(0).id;
    CHECK(cursorOf(LinkPhase::Connected, 0, mirror, id) == CursorState::Lost);     // no session yet
    CHECK(cursorLook(cursorOf(LinkPhase::Connected, 0, mirror, id)) == CursorLook::Outline);
    SessionView v = tailFor("ada", {}, {}, Tail{});
    for (Activity a : {Activity::Busy, Activity::Working, Activity::Idle, Activity::Down}) {
        v.activity = a;
        mirror.apply(m, Sessions({std::make_shared<const SessionView>(v)}));
        const CursorState want = a == Activity::Busy ? CursorState::Busy
            : a == Activity::Working ? CursorState::Working
            : a == Activity::Idle ? CursorState::Idle : CursorState::Down;
        CHECK(cursorOf(LinkPhase::Connected, 0, mirror, id) == want);
        for (std::uint64_t quiet = 1000; quiet < kQuietMs; quiet += 1000)
            CHECK(cursorOf(LinkPhase::Connected, quiet, mirror, id) == want);
        CHECK(cursorOf(LinkPhase::Connected, kQuietMs - 1, mirror, id) == want);
        CHECK(cursorOf(LinkPhase::Connected, kQuietMs, mirror, id) == CursorState::Lost);
        CHECK(cursorOf(LinkPhase::Connecting, 0, mirror, id) == CursorState::Lost);
        CHECK(cursorOf(LinkPhase::Failed, 0, mirror, id) == CursorState::Lost);
        for (std::uint64_t quiet : {kQuietMs, kQuietMs * 10})
            CHECK(cursorLook(cursorOf(LinkPhase::Connected, quiet, mirror, id)) == CursorLook::Outline);
    }
    CHECK(!linkLost(LinkPhase::Connected, kQuietMs - 1));
    CHECK(linkLost(LinkPhase::Connected, kQuietMs));
}

// Out of credits (Glenn, 2026-11-30; server/credits.h, models/OutOfCredits.tla): the server's hub holds it in memory and
// sends it with the session, never as a transcript entry; it crosses the link and a state file whole; the window's
// mirror holds it, so the tab shows one bubble however often it is sent, and none once it is not; the cursor is red at
// rest while out and pulses red while a turn checks, then is as before once the credits are back.
void out_of_credits_reaches_the_window() {
    MemoryStore store;
    Hub hub(store);
    withSessions(hub, {"ada"});
    const SessionId ada = sid("ada");
    const std::size_t entries = hub.state().find(ada)->entries.size();
    CHECK(hub.state().find(ada)->credits == Credits{});
    CHECK(hub.setCredits(ada, Credits{true, 1796090400, {}}));
    CHECK(!hub.setCredits(ada, Credits{true, 1796090400, {}}));       // the same: no change, nothing more
    CHECK(hub.state().find(ada)->credits == (Credits{true, 1796090400, {}}));
    CHECK(hub.state().find(ada)->entries.size() == entries);      // never an entry
    CHECK(!hub.setCredits(99, Credits{true, 0, {}}));                 // a session the store does not hold has none
    // Over the link and in a state file, whole; not out, no reset time travels.
    Sessions read;
    std::string why;
    CHECK(readStateFile(stateFile(hub.state()), &read, &why) && read == hub.state());
    CHECK(read.find(ada)->credits == (Credits{true, 1796090400, {}}));
    // The account that ran out, named as the bubble shows it (Glenn, 2026-11-30: "Out of credits on <account email>"):
    // the supervisor gives the account's name and the hub sends its email, else its label, else the name. It crosses
    // the link and a state file with the rest; not out, none travels.
    {
        MemoryStore named;
        Hub h(named);
        withSessions(h, {"ada"});
        const SessionId id = sid("ada");
        CHECK(h.setCredits(id, Credits{true, 1796090400, "first"}));
        CHECK(h.state().find(id)->credits == (Credits{true, 1796090400, "first"}));     // no registry: the name
        accounts::Registry registry;
        accounts::Account mailed;
        mailed.name = "first";
        mailed.provider = "claude";
        mailed.label = "Work";
        mailed.email = "ada@example.com";
        accounts::Account labelled;
        labelled.name = "second";
        labelled.provider = "claude";
        labelled.label = "Home";
        registry.accounts = {mailed, labelled};
        h.useAccounts(registry, nullptr);
        CHECK(h.setCredits(id, Credits{true, 1796090400, "first"}));
        CHECK(h.state().find(id)->credits == (Credits{true, 1796090400, "ada@example.com"}));
        CHECK(!h.setCredits(id, Credits{true, 1796090400, "first"}));
        Sessions back;
        std::string whyNot;
        CHECK(readStateFile(stateFile(h.state()), &back, &whyNot) && back == h.state());
        CHECK(back.find(id)->credits.account == "ada@example.com");
        CHECK(h.setCredits(id, Credits{true, 0, "second"}));
        CHECK(h.state().find(id)->credits == (Credits{true, 0, "Home"}));
        CHECK(h.setCredits(id, Credits{false, 0, "second"}));
        CHECK(h.state().find(id)->credits == Credits{});
    }
    // The window: one state, out, whatever arrives again; the transcript untouched; no cursor while out, the check
    // included (Glenn, 2026-11-30: "I don't need to see a red cursor when out of credits. No cursor is fine."); a
    // driver that is broken while out (the server says Down only then, Supervisor::shownActivity) stays red.
    Model m(ais2());
    Mirror mirror;
    const std::size_t id = m.tab(0).id;
    SessionView v = tailFor("ada", {entry(EntryKind::Person, "go")}, {}, Tail{});
    v.credits = Credits{true, 1796090400, "ada@example.com"};
    v.activity = Activity::Down;
    CHECK(mirror.apply(m, Sessions({std::make_shared<const SessionView>(v)})));
    const std::size_t shown = m.tab(0).transcript.size();
    for (int i = 0; i < 3; ++i) mirror.apply(m, Sessions({std::make_shared<const SessionView>(v)}));
    CHECK(m.tab(0).transcript.size() == shown);
    CHECK(mirror.credits(id) == (Credits{true, 1796090400, "ada@example.com"}));
    CHECK(cursorOf(LinkPhase::Connected, 0, mirror, id) == CursorState::Down);
    CHECK(cursorLook(cursorOf(LinkPhase::Connected, 0, mirror, id)) == CursorLook::Red);     // broken while out
    for (Activity a : {Activity::Busy, Activity::Working}) {
        v.activity = a;
        CHECK(mirror.apply(m, Sessions({std::make_shared<const SessionView>(v)})));
        const CursorState want = a == Activity::Busy ? CursorState::Busy : CursorState::Working;
        CHECK(cursorOf(LinkPhase::Connected, 0, mirror, id) == want);
        CHECK(cursorLook(want) == CursorLook::Pulse);
        CHECK(!showsOutOfCredits(want, mirror.credits(id)));
        CHECK(cursorOf(LinkPhase::Failed, 0, mirror, id) == CursorState::Lost);    // lost stays lost
    }
    // Idle while out: the grey pip under the bubble (Glenn, 2026-12-10, re-5627d95c: "I always want to see the grey
    // pip, even if out of credits."), never the working strip.
    v.activity = Activity::Idle;
    CHECK(mirror.apply(m, Sessions({std::make_shared<const SessionView>(v)})));
    CHECK(cursorLook(cursorOf(LinkPhase::Connected, 0, mirror, id)) == CursorLook::Grey);
    CHECK(showsOutOfCredits(cursorOf(LinkPhase::Connected, 0, mirror, id), mirror.credits(id)));
    // The credits back: the bubble goes, and the cursor is as before.
    v.credits = Credits{};
    v.activity = Activity::Busy;
    CHECK(mirror.apply(m, Sessions({std::make_shared<const SessionView>(v)})));
    CHECK(!mirror.credits(id).out);
    CHECK(cursorOf(LinkPhase::Connected, 0, mirror, id) == CursorState::Busy);
    CHECK(hub.setCredits(ada, Credits{}));
    CHECK(hub.state().find(ada)->credits == Credits{});
    // The reset line: in local time, short, and none without a reset time.
    std::tm local{};
    local.tm_year = 126;
    local.tm_mon = 11;
    local.tm_mday = 1;
    local.tm_wday = 2;
    local.tm_hour = 4;
    local.tm_min = 5;
    // The words are the shipped profile's (ui_text credits_resets_at) and the names the clock's (config.json clock).
    const nexus::UiText words;
    const nexus::UiClockNames names;
    const auto line = [&](const std::tm& at) { return resetsAtLine(at, words.credits_resets_at, names); };
    CHECK(line(local) == "Resets at Tue 1 Dec, 4:05 AM");
    local.tm_hour = 16;
    local.tm_min = 30;
    CHECK(line(local) == "Resets at Tue 1 Dec, 4:30 PM");
    local.tm_hour = 0;
    CHECK(line(local) == "Resets at Tue 1 Dec, 12:30 AM");
    local.tm_hour = 12;
    CHECK(line(local) == "Resets at Tue 1 Dec, 12:30 PM");
    CHECK(resetsAtLine(std::uint64_t(0), words.credits_resets_at, names).empty());
    CHECK(resetsAtLine(std::uint64_t(1796090400), words.credits_resets_at, names).rfind("Resets at ", 0) == 0);
    // A profile's own pattern and names reach the line: no day or month name of nexus's own is left in it.
    nexus::UiClockNames french;
    french.weekdays[2] = "mar.";
    french.months[11] = "déc.";
    french.pm = "";
    CHECK(resetsAtLine(local, "Réinitialisé le {weekday} {day} {month} {year} à {hour24}:{minute}{ampm}", french) ==
          "Réinitialisé le mar. 1 déc. 2026 à 12:30");
}

// The compaction bubble (docs/compaction.md): a harness's compaction that is running is the session's `compacting`,
// held in memory and never an entry; it crosses the link and a state file with the rest and reaches the window's
// mirror; a compaction that ended is one entry marked `compaction`, which reaches the window's Entry; and Nexus's own
// /compact answers with an entry marked the same. Plant: drop `compacting` from Hub's view or the codec, or the
// `compaction` mark from the mirror's Entry, and this fails.
void compaction_reaches_the_window() {
    MemoryStore store;
    Hub hub(store);
    withSessions(hub, {"ada"});
    const SessionId ada = sid("ada");
    const std::size_t entries = hub.state().find(ada)->entries.size();
    CHECK(!hub.state().find(ada)->compacting);
    CHECK(hub.setCompacting(ada, true));
    CHECK(!hub.setCompacting(ada, true));                       // the same: no change
    CHECK(hub.state().find(ada)->compacting);
    CHECK(hub.state().find(ada)->entries.size() == entries);    // never an entry
    CHECK(!hub.setCompacting(99, true));                        // a session the store does not hold has none
    Sessions read;
    std::string why;
    CHECK(readStateFile(stateFile(hub.state()), &read, &why) && read == hub.state());
    CHECK(read.find(ada)->compacting);
    // The window: compacting while the server says so, and a compaction's entry reaches the model marked.
    Model m(ais2());
    Mirror mirror;
    const std::size_t id = m.tab(0).id;
    SessionView v = tailFor("ada", {entry(EntryKind::Person, "go")}, {}, Tail{});
    v.compacting = true;
    CHECK(mirror.apply(m, Sessions({std::make_shared<const SessionView>(v)})));
    CHECK(mirror.compacting(id));
    auto done = std::make_shared<SessionEntry>(*entry(EntryKind::Notice, "Context compacted."));
    done->compaction = true;
    v = tailFor("ada", {entry(EntryKind::Person, "go"), done}, {}, Tail{});
    v.compacting = false;
    CHECK(mirror.apply(m, Sessions({std::make_shared<const SessionView>(v)})));
    CHECK(!mirror.compacting(id));
    CHECK(!m.tab(0).transcript.empty() && m.tab(0).transcript.back().compaction);
    CHECK(!m.tab(0).transcript.front().compaction);
    CHECK(hub.setCompacting(ada, false));
    CHECK(!hub.state().find(ada)->compacting);
    // Nexus's own /compact, idle: nothing is written into the conversation (AGENTS.md "The server writes nothing of
    // its own into a conversation"); the server log has one line, and the AI is told at its next turn. Red with the
    // old "Context compacted for the next turn." answer planted back in Hub::applyMessage.
    {
        RecordingResponder responder;
        MemoryStore s2;
        Hub h(s2, Limits{}, &responder, [] { return std::string(); });
        std::vector<std::string> logged;
        h.quietLogWith([&](const std::string& l) { logged.push_back(l); });
        withSessions(h, {"ada"});
        const auto before = s2.find(1)->transcript.size();
        CHECK(h.apply(act(ActionKind::Send, 1, "/compact")));
        const auto* s = s2.find(1);
        CHECK(s->transcript.size() == before && s->driver.summary);
        CHECK((logged == std::vector<std::string>{"session 1 (ada): compacted by the person's /compact"}));
    }
}
void sessions_tail_carries_open_apart() {
    std::vector<EntryRef> t;
    for (int i = 0; i < 5; ++i) {
        t.push_back(entry(EntryKind::Person, std::to_string(i)));
    }
    const SessionView v = tailFor("ada", t, {}, Tail{2, 1000}, entry(EntryKind::AI, "open", false));
    CHECK(v.first == 3 && v.entries.size() == 3 && v.total() == 6);
    CHECK(v.entries[0]->text == "3" && v.entries[1]->text == "4" && !v.entries[2]->closed);
    // an open entry past the byte budget still comes with the newest closed one
    const SessionView big = tailFor("ada", t, {}, Tail{2, 10}, entry(EntryKind::AI, std::string(100, 'x'), false));
    CHECK(big.first == 3 && big.entries.size() == 3 && big.entries[1]->text == "4");
    const SessionView none = tailFor("ada", {}, {}, Tail{2, 10}, entry(EntryKind::AI, "o", false));
    CHECK(none.first == 0 && none.entries.size() == 1);
}

// ---- the window's mirror ----

std::vector<AIInfo> ais2() {
    return {{"ada", "m1"}, {"bo", "m2"}};
}

Sessions stateOf(const std::string& name, const std::vector<EntryRef>& t, std::vector<std::string> queue,
                 Tail tail = {}) {
    return Sessions({std::make_shared<const SessionView>(tailFor(name, t, std::move(queue), tail))});
}

void mirror_appends_in_order_once() {
    Model m(ais2(), {"sprint"});
    Mirror mirror;
    std::vector<EntryRef> t = {entry(EntryKind::Person, "hi"), entry(EntryKind::AI, kReceived)};
    CHECK(mirror.apply(m, stateOf("ada", t, {})));
    CHECK(m.tab(1).transcript.size() == 2 && m.tab(1).transcript[1].text == kReceived);
    CHECK(!mirror.apply(m, stateOf("ada", t, {})));     // the same state again: nothing
    CHECK(m.tab(1).transcript.size() == 2);
    t.push_back(entry(EntryKind::Person, "more"));
    mirror.apply(m, stateOf("ada", t, {}));
    CHECK(m.tab(1).transcript.size() == 3 && m.tab(1).transcript[2].text == "more");
    CHECK(m.tab(2).transcript.empty());
    CHECK(mirror.seen(m.tab(1).id).next == 3);
}

void mirror_marks_entries_not_received() {
    Model m(ais2());
    Mirror mirror;
    std::vector<EntryRef> t;
    for (int i = 0; i < 10; ++i)
        t.push_back(entry(EntryKind::Person, std::to_string(i)));
    mirror.apply(m, stateOf("bo", t, {}, Tail{3, 1000}));
    const auto& tr = m.tab(1).transcript;
    CHECK(tr.size() == 4);
    CHECK(tr[0].kind == EntryKind::Notice && tr[0].text == notShownNotice(7));
    CHECK(tr[1].text == "7" && tr[3].text == "9");
    CHECK(notShownNotice(1) == "1 earlier entry not shown");
    // The person holds a bubble while the window has the tail only (a reconnect after a restart): the whole history
    // arriving redraws the transcript and never eats the held bubble (Glenn, 2026-12-02: "sometimems the bubble gets
    // eaten"). Planted: mirror.cpp clearing with clear_transcript, and this fails.
    m.set_draft(1, "line one");
    CHECK(m.hold_draft(1));
    m.set_draft(1, "line two");
    CHECK(m.hold_draft(1));
    CHECK(mirror.apply(m, stateOf("bo", t, {})));
    CHECK(m.tab(1).held == "line one\n\nline two");
    CHECK(!mirror.missingHistory(m.tab(1).id) && tr.size() == 10);
    for (unsigned i = 0; i < 10; ++i) CHECK(tr[i].text == std::to_string(i));
}

void mirror_bus_grants_reconcile_cached_history() {
    Model m(ais2());
    Mirror mirror;
    const auto id = m.tab(0).id;
    auto inbox = tailFor("ada", {}, {}, {});
    CHECK(!visibleBus("ada\nbroadcast", inbox));
    CHECK(visibleBus("peer\nbroadcast", inbox));
    inbox.busSenders = std::vector<std::string>{"ada", "peer"};
    CHECK(!visibleBus("ada\nbroadcast", inbox));
    CHECK(visibleBus("peer\nbroadcast", inbox));
    const auto hidden = entry(EntryKind::Bus, "");
    const auto old = entry(EntryKind::Bus, "old\noutside the newest tail");
    const auto first = entry(EntryKind::Bus, "peer\nfirst");
    const auto second = entry(EntryKind::Bus, "peer\nsecond");
    const auto tool = entry(EntryKind::Tool, "work");
    const auto open = entry(EntryKind::AI, "stream", false);
    SessionView v = tailFor("ada", {}, {}, {});
    auto apply = [&] { return mirror.apply(m, Sessions({std::make_shared<const SessionView>(v)})); };
    auto texts = [&] {
        std::vector<std::string> result;
        for (const auto& row : m.tab(0).transcript) result.push_back(row.text);
        return result;
    };
    v.first = 2;
    v.entries = {old, entry(EntryKind::Person, "old\nlookalike"), entry(EntryKind::AI, "reply"), first, second};
    CHECK(apply());  // legacy server, no roster
    m.append(0, Entry{EntryKind::Notice, "local"});
    m.set_draft(0, "held");
    m.hold_draft(0);
    m.set_draft(0, "typing");
    CHECK(mirror.apply(m, Sessions{}));  // disconnect

    v.first = 5;
    v.entries = {hidden, hidden, tool, open};
    v.busSenders = std::vector<std::string>{};
    v.queue = {"queued"};
    CHECK(apply());
    const std::vector<std::string> ordinary{notShownNotice(2), "old\nlookalike", "reply", "local", "work"};
    CHECK(texts() == ordinary);
    CHECK(m.tab(0).transcript.size() == ordinary.size() && m.tab(0).transcript[1].kind == EntryKind::Person &&
          m.tab(0).transcript.back().kind == EntryKind::Tool);
    CHECK(m.tab(0).held == "held" && m.tab(0).draft == "typing" && m.tab(0).queue == v.queue);
    CHECK(mirror.seen(id).next == 8 && mirror.open(id) == open.get());
    const auto generation = m.tab(0).transcriptGeneration;
    CHECK(!apply() && m.tab(0).transcriptGeneration == generation);

    v.busSenders = std::vector<std::string>{"old", "peer"};
    v.entries = {first, second, tool, open};
    CHECK(apply());  // a restored roster also recovers the previously displayed row outside this tail
    const std::vector<std::string> restored{notShownNotice(2), old->text, "old\nlookalike", "reply", first->text,
        second->text, "local", "work"};
    CHECK(texts() == restored);
    CHECK(m.tab(0).transcriptGeneration == generation + 1);
    CHECK(mirror.seen(id).next == 8 && mirror.open(id) == open.get());
    CHECK(!apply());
    v.first = 2;
    v.entries = {old, entry(EntryKind::Person, "old\nlookalike"), entry(EntryKind::AI, "reply"),
        first, second, tool, open};
    CHECK(!apply());  // receiving the older entry again does not duplicate it
    CHECK(texts() == restored);
    CHECK(mirror.seen(id).next == 8 && mirror.open(id) == open.get());
}

void mirror_skips_masked_bus_slots_and_respects_clear() {
    Model m(ais2());
    Mirror mirror;
    const auto id = m.tab(0).id;
    SessionView v = tailFor("ada", {}, {}, {});
    auto apply = [&] { return mirror.apply(m, Sessions({std::make_shared<const SessionView>(v)})); };
    const auto peer = entry(EntryKind::Bus, "peer\nbody");
    const auto closed = entry(EntryKind::AI, "closed");
    v.busSenders = std::vector<std::string>{};
    v.entries = {entry(EntryKind::Bus, ""), closed};
    CHECK(apply());
    CHECK(m.tab(0).transcript.size() == 1 && m.tab(0).transcript[0].text == closed->text);
    CHECK(mirror.seen(id).next == 2);
    v.first = 1;
    v.entries = {closed};
    v.busSenders = std::vector<std::string>{"peer"};
    CHECK(!apply());  // no body was ever received for the masked slot
    CHECK(m.tab(0).transcript.size() == 1);
    v.first = 0;
    v.entries = {peer, closed};
    CHECK(apply());  // an expanded tail now supplies its body
    CHECK(m.tab(0).transcript.size() == 2 && m.tab(0).transcript[0].text == peer->text);
    m.clear_transcript(0);
    mirror.clearOpen(id);
    v.busSenders.reset();  // another roster transition after the local clear
    v.entries = {peer, closed, peer};
    CHECK(apply());
    CHECK(m.tab(0).transcript.size() == 1 && m.tab(0).transcript[0].text == peer->text);
    CHECK(mirror.seen(id).next == 3);
    v.busSenders = std::vector<std::string>{};
    CHECK(apply());  // the roster governs even a nonempty bus row
    CHECK(m.tab(0).transcript.empty() && mirror.seen(id).next == 3);
}

void mirror_waits_for_open_entry() {
    Model m(ais2());
    Mirror mirror;
    std::vector<EntryRef> t = {entry(EntryKind::Person, "q"), entry(EntryKind::AI, "part", false)};
    mirror.apply(m, stateOf("ada", t, {}));
    CHECK(m.tab(0).transcript.size() == 1);
    t.back() = entry(EntryKind::AI, "part and the rest", true);
    mirror.apply(m, stateOf("ada", t, {}));
    CHECK(m.tab(0).transcript.size() == 2 && m.tab(0).transcript[1].text == "part and the rest");
}

void mirror_queue_keeps_draft() {
    Model m(ais2());
    Mirror mirror;
    m.set_draft(0, "typing");
    mirror.apply(m, stateOf("ada", {}, {"one", "two"}));
    CHECK(m.tab(0).queue == std::vector<std::string>({"one", "two"}));
    CHECK(m.tab(0).draft == "typing");
    CHECK(m.tab(0).transcript.empty());
    mirror.apply(m, stateOf("ada", {}, {"one", "two", "three"}));
    CHECK(m.tab(0).queue.size() == 3 && m.tab(0).queue[2] == "three");
}

Sessions openState(const std::vector<EntryRef>& t, EntryRef open, Tail tail = {}) {
    return Sessions({std::make_shared<const SessionView>(tailFor("ada", t, {}, tail, std::move(open)))});
}

void mirror_holds_open_entry_apart() {
    Model m(ais2());
    Mirror mirror;
    const std::size_t id = m.tab(0).id;
    std::vector<EntryRef> t = {entry(EntryKind::Person, "q")};
    CHECK(mirror.open(id) == nullptr);
    CHECK(mirror.apply(m, openState(t, entry(EntryKind::AI, "pa", false))));
    CHECK(m.tab(0).transcript.size() == 1);
    CHECK(mirror.open(id) != nullptr && mirror.open(id)->text == "pa" && !mirror.open(id)->closed);
    CHECK(mirror.seen(id).next == 1);
    CHECK(!mirror.apply(m, openState(t, entry(EntryKind::AI, "pa", false))));  // the same: no change
    CHECK(mirror.apply(m, openState(t, entry(EntryKind::AI, "part", false))));  // grown
    CHECK(mirror.open(id)->text == "part" && m.tab(0).transcript.size() == 1);
    // closed: appended once, and no longer held
    t.push_back(entry(EntryKind::AI, "part one"));
    CHECK(mirror.apply(m, openState(t, nullptr)));
    CHECK(mirror.open(id) == nullptr);
    CHECK(m.tab(0).transcript.size() == 2 && m.tab(0).transcript[1].text == "part one");
    CHECK(!mirror.apply(m, openState(t, nullptr)));
    CHECK(m.tab(0).transcript.size() == 2);
    // a window away for longer than the tail: the notice, the newest closed entry, and the open one held
    for (int i = 0; i < 6; ++i) {
        t.push_back(entry(EntryKind::Person, std::to_string(i)));
    }
    CHECK(mirror.apply(m, openState(t, entry(EntryKind::AI, "o", false), Tail{1, 1000})));
    const auto& tr = m.tab(0).transcript;
    CHECK(tr.size() == 4 && tr[2].text == notShownNotice(5) && tr[3].text == "5");
    CHECK(mirror.open(id)->text == "o");
}

void mirror_queue_follows_the_servers() {
    Model m(ais2());
    Mirror mirror;
    m.set_draft(0, "typing");
    mirror.apply(m, stateOf("ada", {}, {"one", "two"}));
    // the server took the oldest and queued another
    CHECK(mirror.apply(m, stateOf("ada", {}, {"two", "three"})));
    CHECK(m.tab(0).queue == std::vector<std::string>({"two", "three"}));
    CHECK(m.tab(0).draft == "typing");
    // took both
    CHECK(mirror.apply(m, stateOf("ada", {}, {})));
    CHECK(m.tab(0).queue.empty());
    // equal prompts: the queue still ends as the server's
    mirror.apply(m, stateOf("ada", {}, {"x", "x"}));
    CHECK(mirror.apply(m, stateOf("ada", {}, {"x"})));
    CHECK(m.tab(0).queue == std::vector<std::string>({"x"}));
    CHECK(!mirror.apply(m, stateOf("ada", {}, {"x"})));
    CHECK(m.tab(0).draft == "typing");
}

void mirror_ignores_other_tabs() {
    Model m(ais2(), {"sprint"});
    Mirror mirror;
    CHECK(!mirror.apply(m, stateOf("zed", {entry(EntryKind::Person, "x")}, {"q"})));
    for (std::size_t i = 0; i < m.tab_count(); ++i)
        CHECK(m.tab(i).transcript.empty() && m.tab(i).queue.empty());
}

// The session a tab shows is the window's own: its AI's first (lowest id) in the first state that holds one, and
// that one from then on, whatever sessions the AI gets later; nothing until then.
void mirror_shows_first_session() {
    Model m(ais2());
    Mirror mirror;
    const std::size_t ada = m.tab(0).id;
    CHECK(mirror.session(ada) == 0 && sessionOf(m, 0, mirror) == 0);
    CHECK(!mirror.apply(m, Sessions()));
    CHECK(mirror.session(ada) == 0);
    auto view = [](SessionId id, const std::string& name, const std::string& text) {
        return std::make_shared<const SessionView>(tailOf(id, infoOf(name), {entry(EntryKind::Person, text)}, {},
                                                          Tail{}));
    };
    CHECK(mirror.apply(m, Sessions({view(2, "bo", "b"), view(4, "ada", "four"), view(6, "ada", "six")})));
    CHECK(mirror.session(ada) == 4 && sessionOf(m, 0, mirror) == 4 && sessionOf(m, 1, mirror) == 2);
    CHECK(m.tab(0).transcript.size() == 1 && m.tab(0).transcript[0].text == "four");
    // a later state with a lower id for the AI (never so on one server, but the choice stays put)
    CHECK(!mirror.apply(m, Sessions({view(1, "ada", "one"), view(2, "bo", "b"), view(4, "ada", "four")})));
    CHECK(mirror.session(ada) == 4 && m.tab(0).transcript.size() == 1);
    CHECK(sessionOf(m, 9, mirror) == 0);
}

// Several sessions of one AI in its tab (AGENTS.md "Sessions"; models/TabSessions.tla): the person picks one of the
// AI's sessions (Mirror::show), and the tab shows it from its start, its draft and held message kept for it; a state
// that still holds it keeps it there; a session of another AI, or one the window does not hold, changes nothing. The
// held bubble is the session's own (Glenn, 2026-12-05: "... switch back and between, and the queues remain there,
// inside each session.").
void mirror_shows_a_chosen_session() {
    Model m(ais2());
    Mirror mirror;
    const std::size_t ada = m.tab(0).id;
    auto view = [](SessionId id, const std::string& name, const std::string& text) {
        return std::make_shared<const SessionView>(tailOf(id, infoOf(name), {entry(EntryKind::Person, text)}, {},
                                                          Tail{}));
    };
    const Sessions state({view(1, "ada", "one"), view(2, "bo", "b"), view(4, "ada", "four")});
    CHECK(mirror.apply(m, state));
    CHECK(mirror.session(ada) == 1 && m.tab(0).transcript.size() == 1 && m.tab(0).transcript[0].text == "one");
    m.set_draft(0, "typed");
    m.hold_draft(0);
    m.set_draft(0, "more");
    CHECK(!mirror.show(m, 0, 2, state));            // bo's
    CHECK(!mirror.show(m, 0, 9, state));            // not held
    CHECK(!mirror.show(m, 0, 1, state));            // the one it shows
    CHECK(mirror.session(ada) == 1 && m.tab(0).transcript.size() == 1);
    CHECK(mirror.show(m, 0, 4, state));
    CHECK(mirror.session(ada) == 4 && m.tab(0).transcript.empty());
    // Each session has its own draft and held message: session 4 has neither yet; 1's are kept for it.
    CHECK(m.tab(0).draft.empty() && m.tab(0).held.empty() && mirror.heldOf(m, 1) == "typed");
    mirror.apply(m, state);
    CHECK(m.tab(0).transcript.size() == 1 && m.tab(0).transcript[0].text == "four");
    CHECK(!mirror.apply(m, state) && mirror.session(ada) == 4);    // the choice stays
    CHECK(!mirror.show(m, 1, 1, state));             // bo's tab cannot show ada's session
    m.set_draft(0, "held for four");
    m.hold_draft(0);
    m.set_draft(0, "for four");
    CHECK(mirror.show(m, 0, 1, state) && m.tab(0).draft == "more" && m.tab(0).held == "typed");
    CHECK(mirror.show(m, 0, 4, state) && m.tab(0).draft == "for four" && m.tab(0).held == "held for four");
    // The shown one closed: the AI's first, from its start, the draft written for the closed one kept to send there.
    CHECK(mirror.apply(m, Sessions({view(1, "ada", "one"), view(2, "bo", "b")})));
    CHECK(mirror.session(ada) == 1 && m.tab(0).transcript.size() == 1 && m.tab(0).transcript[0].text == "one");
    // The closed one's held message stays to send there, after the neighbour's own.
    CHECK(m.tab(0).draft == "for four" && m.tab(0).held == "typed\n\nheld for four");
}

// Command-N: the create copies the session the tab shows, and the tab shows the AI's first session above the mark as
// soon as a state holds it; a later choice of the person's ends the wait. A tab with no session yet, the primary
// conversation's, a second press while the first's session has not come, and a full server make none.
void mirror_awaits_a_new_session() {
    Model m(ais2());
    Mirror mirror;
    const std::size_t ada = m.tab(0).id;
    auto view = [](SessionId id, const std::string& name, const std::string& text) {
        return std::make_shared<const SessionView>(tailOf(id, infoOf(name), {entry(EntryKind::Person, text)}, {},
                                                          Tail{}));
    };
    Action create;
    SessionId mark = 0;
    std::string why;
    CHECK(!newSession(Sessions(), "ada", 0, 0, &create, &mark, &why) && why.find("no session") != std::string::npos);
    CHECK(!newSession(Sessions(), kPrimaryChat, 3, 0, &create, &mark, &why) && why.find("primary") != std::string::npos);
    const Sessions one({view(1, "ada", "one"), view(2, "bo", "b"), view(3, "ada", "three")});
    mirror.apply(m, one);
    CHECK(newSession(one, "ada", mirror.session(ada), mirror.awaiting(ada), &create, &mark, &why));
    CHECK(create.kind == ActionKind::Create && create.aiName == "ada" && create.session == 1 && mark == 3);
    mirror.awaitNew(ada, mark, 7);
    CHECK(mirror.awaiting(ada) == 3);
    // A second press before the new session comes makes no second one, and says nothing.
    why = "left over";
    CHECK(!newSession(one, "ada", mirror.session(ada), mirror.awaiting(ada), &create, &mark, &why) && why.empty());
    // As many sessions as the server keeps open: none more is asked for (the server would refuse it).
    std::vector<SessionRef> full;
    for (SessionId id = 1; id <= Limits{}.sessions; ++id) full.push_back(view(id, "ada", "s"));
    CHECK(!newSession(Sessions(full), "ada", 1, 0, &create, &mark, &why) && why.find("at most 16") != std::string::npos);
    full.pop_back();
    CHECK(newSession(Sessions(full), "ada", 1, 0, &create, &mark, &why) && mark == Limits{}.sessions - 1);
    CHECK(!mirror.apply(m, one) && mirror.session(ada) == 1);      // not made yet
    // Another AI's newer session is not it.
    const Sessions two({view(1, "ada", "one"), view(2, "bo", "b"), view(3, "ada", "three"), view(4, "bo", "four")});
    CHECK(!mirror.apply(m, two) && mirror.session(ada) == 1);
    const Sessions made({view(1, "ada", "one"), view(2, "bo", "b"), view(3, "ada", "three"), view(4, "bo", "four"),
                         view(5, "ada", "")});
    m.set_draft(0, "half written");
    CHECK(mirror.apply(m, made));
    CHECK(mirror.session(ada) == 5 && mirror.awaiting(ada) == 0);
    CHECK(m.tab(0).draft.empty());                   // a new session's prompt starts empty; 1's draft is kept
    CHECK(mirror.show(m, 0, 1, made) && m.tab(0).draft == "half written");
    CHECK(mirror.show(m, 0, 5, made) && m.tab(0).draft.empty());
    // The person's pick before the new one comes ends the wait.
    mirror.awaitNew(ada, 5, 8);
    CHECK(mirror.show(m, 0, 3, made) && mirror.awaiting(ada) == 0);
    const Sessions more({view(1, "ada", "one"), view(3, "ada", "three"), view(6, "ada", "six")});
    mirror.apply(m, more);
    CHECK(mirror.session(ada) == 3);
    // A create the server answered with no session (refused, or closed before this window saw it) ends the wait: a
    // session made later elsewhere does not take the tab.
    mirror.awaitNew(ada, 6, 9);
    Sessions answered({view(1, "ada", "one"), view(3, "ada", "three"), view(6, "ada", "six")});
    answered.setNextAction(9);
    mirror.apply(m, answered);
    CHECK(mirror.awaiting(ada) == 6);       // not answered yet: action 9 is the next the server takes
    answered.setNextAction(10);
    mirror.apply(m, answered);
    CHECK(mirror.awaiting(ada) == 0 && mirror.session(ada) == 3);
    const Sessions later({view(1, "ada", "one"), view(3, "ada", "three"), view(6, "ada", "six"), view(7, "ada", "")});
    mirror.apply(m, later);
    CHECK(mirror.session(ada) == 3);
}

// The window's words for session labels, as the shipped ui_text gives them (session_unnamed, session_new_prompt).
const SessionWords kSessionWords{"new session", "Let's begin"};

// The list of an AI tab's live sessions: the AI's only, newest first, the shown one marked, labelled by the newest
// prompt's first line (cut at kSessionLabelChars characters, between UTF-8 sequences) or "new session".
void session_rows_newest_first() {
    auto view = [](SessionId id, const std::string& name, std::vector<EntryRef> entries, Activity a = Activity::Idle) {
        SessionView v = tailOf(id, infoOf(name), std::move(entries), {}, Tail{});
        v.activity = a;
        return std::make_shared<const SessionView>(std::move(v));
    };
    const std::string longLine(60, 'x');
    const std::string accents = std::string(47, 'a') + "\xC3\xA9\xC3\xA9";
    const Sessions state({view(1, "ada", {entry(EntryKind::Person, "first"), entry(EntryKind::AI, "ok"),
                                          entry(EntryKind::Person, "\n  fix the build  \nthen more")}),
                          view(2, "bo", {entry(EntryKind::Person, "bo's")}),
                          view(3, "ada", {}, Activity::Busy),
                          view(5, "ada", {entry(EntryKind::Person, longLine)}, Activity::Down),
                          view(6, "ada", {entry(EntryKind::Person, accents)})});
    const auto rows = sessionRows(state, "ada", 3, kSessionWords);
    CHECK(rows.size() == 4);
    CHECK(rows[0].id == 6 && rows[1].id == 5 && rows[2].id == 3 && rows[3].id == 1);
    CHECK(rows[2].shown && !rows[0].shown && !rows[1].shown && !rows[3].shown);
    CHECK(rows[3].label == "first" && rows[2].label == "new session");
    CHECK(rows[1].label == std::string(48, 'x') + "…" && rows[1].activity == Activity::Down);
    CHECK(rows[0].label == std::string(47, 'a') + "\xC3\xA9…");
    CHECK(rows[2].activity == Activity::Busy);
    CHECK(sessionRows(state, kPrimaryChat, 1, kSessionWords).empty() && sessionRows(state, "cy", 0, kSessionWords).empty());
    // A session from before names whose first prompt is a slash command (a /name typed to a build that did not know it,
    // sent to the AI as a prompt): that prompt names nothing; the next one does, else "new session". Plant: drop the
    // slash check in sessionLabel's fallback, and the label is "/name x".
    const Sessions old({view(7, "ada", {entry(EntryKind::Person, "/name x"), entry(EntryKind::Person, "fix it")}),
                        view(8, "ada", {entry(EntryKind::Person, "  /name only")})});
    const auto oldRows = sessionRows(old, "ada", 7, kSessionWords);
    CHECK(oldRows.size() == 2 && oldRows[0].label == "new session" && oldRows[1].label == "fix it");
}

// A session's name: the person's (/name) over the harness's over the first prompt's, kept on the server. The first
// prompt names it once (a slash command names nothing, a later prompt changes nothing); /name <words> names it and /name
// clear clears it, silently; /name alone changes nothing and answers with the name; nothing goes to the AI; the
// harness's name (Hub::harnessNamed) shows unless the person named it; a new session copies no name. The name is written
// in the prompt's own record, never a second one (one record per client action: models/LoopPass.tla, pass_walk's
// traces deadlocked on a second). Plant: drop nameFromPrompt's call in Hub::applyMessage, and the name checks fail;
// commit the name on its own after the prompt's, and the record count fails.
void session_names() {
    struct CountingStore : MemoryStore {
        int commits = 0;
        bool commit(SessionId id, const std::vector<SessionChange>& changes, const std::string& client, std::uint64_t num,
                    std::string* why) override {
            ++commits;
            return MemoryStore::commit(id, changes, client, num, why);
        }
    };
    RecordingResponder responder;
    CountingStore store;
    Hub hub(store, Limits{}, &responder, [] { return std::string(); });
    withSessions(hub, {"ada"});
    hub.apply(act(ActionKind::Send, 1, "/info"));
    CHECK(store.find(1)->info.promptName.empty());
    const int before = store.commits;
    hub.apply(act(ActionKind::Send, 1, "  \n  Profile the physics step  \nand more"));
    CHECK(store.find(1)->info.promptName == "Profile the physics step");
    CHECK(store.commits == before + 1);
    hub.apply(act(ActionKind::Send, 1, "something else"));
    CHECK(store.find(1)->info.promptName == "Profile the physics step");
    auto label = [&] { return sessionRows(hub.state(), "ada", 1, kSessionWords).at(0).label; };
    CHECK(label() == "Profile the physics step");
    const auto sent = responder.sentTo.size();
    // Silent: /name and a bare /name change the name and write nothing into the transcript, no answer and no notice
    // (Glenn, 2026-12-04: "i don't want to see shit like that."), and nothing goes to the driver (1.0.19 sent
    // "/name inky" to the AI as a message).
    const auto lines = store.find(1)->transcript.size();
    hub.apply(act(ActionKind::Send, 1, "/name Physics"));
    CHECK(store.find(1)->info.name == "Physics" && label() == "Physics");
    CHECK(store.find(1)->transcript.size() == lines);
    CHECK(responder.sentTo.size() == sent);
    // A bare /name changes nothing and answers with the name the session menu shows, in one answer bubble like
    // /usage's (Glenn, 2026-12-05: "when I go "/name" without a name, I want you to just print out the name in a
    // bubble. Like for usage."), sent or queued.
    for (const ActionKind kind : {ActionKind::Send, ActionKind::Queue}) {
        const auto had = store.find(1)->transcript.size();
        hub.apply(act(kind, 1, "/name"));
        const auto* s = store.find(1);
        CHECK(s->info.name == "Physics" && label() == "Physics");
        CHECK(s->transcript.size() == had + 1 && s->transcript.back()->kind == EntryKind::Notice &&
              s->transcript.back()->answer && s->transcript.back()->text == "**Name**\nPhysics");
        CHECK(responder.sentTo.size() == sent && s->queue.empty());
    }
    // /name clear clears it, silently, as /goal clear does (Glenn, 2026-12-02: "/goal clear").
    const auto answered = store.find(1)->transcript.size();
    hub.apply(act(ActionKind::Queue, 1, "/name clear"));
    CHECK(store.find(1)->info.name.empty() && label() == "Profile the physics step");
    CHECK(store.find(1)->transcript.size() == answered);
    CHECK(responder.sentTo.size() == sent && store.find(1)->queue.empty());
    // With no name of its own, a bare /name answers with the name the menu shows: here the first prompt's.
    hub.apply(act(ActionKind::Send, 1, "/name"));
    CHECK(store.find(1)->transcript.back()->text == "**Name**\nProfile the physics step");
    // The harness's name stands between them (Hub::harnessNamed, from its driver's name line), cut as a label is.
    CHECK(hub.harnessNamed(1, "  physics-step  \nmore"));
    CHECK(store.find(1)->info.harnessName == "physics-step" && label() == "physics-step");
    CHECK(!hub.harnessNamed(1, "physics-step") && !hub.harnessNamed(99, "physics-step"));
    hub.apply(act(ActionKind::Send, 1, "/name Physics"));
    CHECK(label() == "Physics");
    // A rename in the harness follows it underneath, and the person's name still shows.
    CHECK(hub.harnessNamed(1, "step timing") && store.find(1)->info.harnessName == "step timing" && label() == "Physics");
    // A new session copying this one has no name.
    CHECK(hub.apply(create(0, "ada", 1)));
    const auto rows = sessionRows(hub.state(), "ada", 1, kSessionWords);
    CHECK(rows.size() == 2 && rows[0].label == "new session");
    CHECK(shortName(std::string(60, 'x')) == std::string(48, 'x') + "\u2026" && shortName(" \n\t ").empty());
    // Command-N's opening prompt (Action::opening) names nothing: the session is a new session until the person's own
    // first prompt, which names it (Glenn, 2026-12-04: "Do not call the session let's begin :)", "it is new session
    // until i actually type something"). It still goes to the AI as the person's prompt. Plant: drop `!action.opening`
    // in Hub::applyMessage's naming, and the label is "Let's begin".
    const SessionId made = rows[0].id;
    auto opening = act(ActionKind::Send, made, "Let's begin");
    opening.opening = true;
    const auto toAI = responder.sentTo.size();
    CHECK(hub.apply(opening));
    CHECK(responder.sentTo.size() == toAI + 1 && store.find(made)->info.promptName.empty());
    CHECK(sessionRows(hub.state(), "ada", 1, kSessionWords).at(0).label == "new session");
    hub.apply(act(ActionKind::Send, made, "Tune the solver"));
    CHECK(store.find(made)->info.promptName == "Tune the solver");
    CHECK(sessionRows(hub.state(), "ada", 1, kSessionWords).at(0).label == "Tune the solver");
}

// Command-N's opening prompt goes to the AI and is never on the screen (Glenn, 2026-12-05: "when a new session starts
// with cmd-N, I don't want to see this. 'Let's begin' should only go to the AI, not on the screen."): the responder is
// sent it as any prompt (its driver gets it as the first prompt) and the transcript keeps no person's entry of it, so
// no state any window loads holds it; what the send makes after it (the reply) is kept. A send that is not the opening,
// of the same text, still shows; and a hub with no responder writes no entry for it either. Plants: drop the erase in
// Hub::applyMessage (the opening shows); erase every person's entry of the step (the typed one goes too); drop the
// `!action.opening` in the no-responder branch.
void opening_prompt_reaches_the_ai_unseen() {
    struct PromptsResponder : RecordingResponder {
        std::vector<std::string> prompts;
        std::vector<SessionChange> send(SessionId id, const std::string& prompt) override {
            prompts.push_back(prompt);
            return RecordingResponder::send(id, prompt);
        }
    };
    const auto people = [](const StoredSession* s) {
        std::vector<std::string> out;
        for (const auto& e : s->transcript)
            if (e->kind == EntryKind::Person) out.push_back(e->text);
        return out;
    };
    {
        PromptsResponder responder;
        MemoryStore store;
        Hub hub(store, Limits{}, &responder, [] { return std::string(); });
        withSessions(hub, {"ada"});
        auto opening = act(ActionKind::Send, 1, "Let's begin");
        opening.opening = true;
        CHECK(hub.apply(opening));
        CHECK((responder.prompts == std::vector<std::string>{"Let's begin"}));
        CHECK(people(store.find(1)).empty());
        CHECK(!store.find(1)->transcript.empty() && store.find(1)->transcript.back()->kind == EntryKind::AI);
        for (const auto& view : hub.state().sessions())
            for (const auto& e : view->entries) CHECK(!(e->kind == EntryKind::Person && e->text == "Let's begin"));
        // The person's own prompt shows as ever, even the same words.
        CHECK(hub.apply(act(ActionKind::Send, 1, "Let's begin")));
        CHECK(hub.apply(act(ActionKind::Send, 1, "Fix the build")));
        CHECK((responder.prompts == std::vector<std::string>{"Let's begin", "Let's begin", "Fix the build"}));
        CHECK((people(store.find(1)) == std::vector<std::string>{"Let's begin", "Fix the build"}));
    }
    {   // No responder: the placeholder reply alone.
        MemoryStore store;
        Hub hub(store);
        withSessions(hub, {"ada"});
        auto opening = act(ActionKind::Send, 1, "Let's begin");
        opening.opening = true;
        CHECK(hub.apply(opening));
        CHECK(people(store.find(1)).empty() && store.find(1)->transcript.size() == 1);
    }
}

// A server from before Action::opening names the session from Command-N's opening prompt: the window passes that name
// and that first prompt over, and labels it from the person's first typed prompt, else the unnamed word; a session whose
// state starts past its first entry is labelled as before. Plant: drop the promptName check in sessionLabel, and the
// label is "Let's begin".
void session_label_passes_the_opening_prompt() {
    auto view = [](SessionId id, std::vector<EntryRef> entries, std::string promptName) {
        SessionInfo info = infoOf("ada");
        info.promptName = std::move(promptName);
        return std::make_shared<const SessionView>(tailOf(id, info, std::move(entries), {}, Tail{}));
    };
    const Sessions state({view(1, {entry(EntryKind::Person, "Let's begin"), entry(EntryKind::AI, "Hello")}, "Let's begin"),
                          view(2, {entry(EntryKind::Person, "Let's begin"), entry(EntryKind::AI, "Hello"),
                                   entry(EntryKind::Person, "Fix the build")}, "Let's begin"),
                          view(3, {entry(EntryKind::Person, "Fix the build")}, "Fix the build")});
    const auto rows = sessionRows(state, "ada", 1, kSessionWords);
    CHECK(rows.size() == 3 && rows[2].label == "new session" && rows[1].label == "Fix the build" &&
          rows[0].label == "Fix the build");
    // No opening configured: nothing is passed over.
    const auto plain = sessionRows(state, "ada", 1, SessionWords{"new session", ""});
    CHECK(plain.size() == 3 && plain[2].label == "Let's begin");
    // The unnamed word is the configuration's.
    CHECK(sessionRows(state, "ada", 1, SessionWords{"fresh", "Let's begin"}).at(2).label == "fresh");
}

// ---- the window's rules ----

void link_status_lines() {
    CHECK(linkStatus(LinkPhase::Connecting, "studio", 0, "") == "Connecting to studio");
    CHECK(linkStatus(LinkPhase::Failed, "studio", 0, "ssh failed") == "studio: ssh failed");
    CHECK(linkStatus(LinkPhase::Connected, "studio", 5999, "").empty());
    CHECK(linkStatus(LinkPhase::Connected, "studio", 12500, "") == "No contact with studio for 12 s");
}

void take_prompt_rules() {
    Model m(ais2(), {"sprint"});
    std::string text;
    std::string why;
    CHECK(!takePrompt(m, 0, 100, &text, &why));             // the sprint tab
    m.set_draft(1, " \t");
    CHECK(!takePrompt(m, 1, 100, &text, &why));             // blank
    CHECK(m.tab(1).draft == " \t" && why.empty());
    m.set_draft(1, std::string(2049, 'x'));
    CHECK(!takePrompt(m, 1, 2048, &text, &why));            // too long
    CHECK(why == "This prompt is 3 KiB; the limit is 2 KiB.");
    m.set_draft(1, " hi ");
    CHECK(takePrompt(m, 1, 100, &text, &why));
    CHECK(text == " hi " && m.tab(1).draft.empty() && m.tab(1).transcript.empty());
    CHECK(!takePrompt(m, 9, 100, &text, &why));
    CHECK(blankText("") && blankText(" \r\n\t\v\f") && !blankText(" a"));
}

// ---- the AIs: the server's list over the wire, and the window's tabs from it ----

std::string tabNames(const Model& m) {
    std::string out;
    for (std::size_t i = 0; i < m.tab_count(); ++i) {
        const Tab& t = m.tab(i);
        out += (i != 0 ? " " : "") + (t.kind == TabKind::Dashboard ? std::string("[sprint]")
            : t.kind == TabKind::Terminal ? std::string("[term]") : t.name);
    }
    return out;
}

std::vector<AIInfo> listOf(std::initializer_list<const char*> names) {
    std::vector<AIInfo> out;
    for (const char* n : names) {
        out.push_back(AIInfo{n, {}});
    }
    return out;
}

// The server's list crosses format 4 whole in each diff that changes it: set, changed, emptied (known, none) and
// unset (a server that holds no AIs file). A diff carries it only when the state changed.
void ais_cross_the_wire() {
    Sessions empty;
    Sessions two({std::make_shared<const SessionView>(tailOf(1, infoOf("ada"), {}, {}, Tail{}))});
    const std::vector<ServerAI> choices = {
        {"ada", {{"work", "Work", true, "dev+work@example.test"}, {"home"}}}, {"bo"}};
    // The generated format-5 writer at ef5e86c carried the name, label and sign-in state.
    Sessions previous;
    previous.apply_string(fixture("account-choice-before-email.init"));
    const std::vector<ServerAI> previousChoices = {{"ada", {{"work", "Work", true}}}};
    CHECK(previous.ais() == previousChoices && previous.unknown() == 0);
    two.setAIs(choices);
    Sessions read;
    read.apply_string(two.diff_from(empty));
    CHECK(read == two && read.aisKnown() && read.unknown() == 0);
    CHECK(read.ais() == choices);
    Sessions one = two;
    one.setAIs({ServerAI{"bo"}});
    CHECK(!one.diff_from(two).empty());
    read.apply_string(one.diff_from(two));
    CHECK(read == one && (read.ais() == std::vector<ServerAI>{{"bo"}}));
    Sessions none = one;
    none.setAIs({});
    read.apply_string(none.diff_from(one));
    CHECK(read == none && read.aisKnown() && read.ais().empty());
    Sessions unset = none;
    unset.clearAIs();
    read.apply_string(unset.diff_from(none));
    CHECK(read == unset && !read.aisKnown());
    CHECK(two.diff_from(two).empty());
}

// A diff carries the list only when it changed from the state diffed from: a state whose sessions changed and whose
// list did not (the same list, or an equal one set apart) sends no AIs, and the reader keeps the list it held.
void ais_sent_only_when_changed() {
    std::vector<ServerAI> many;
    for (int i = 0; i < 2000; ++i) {
        many.push_back(ServerAI{"ai-" + std::to_string(i)});
    }
    Sessions before({std::make_shared<const SessionView>(tailOf(1, infoOf("ada"), {}, {}, Tail{}))});
    before.setAIs(many);
    Sessions read;
    read.apply_string(before.diff_from(Sessions()));
    CHECK(read == before && read.ais().size() == 2000);
    Sessions plain({std::make_shared<const SessionView>(tailOf(1, infoOf("ada"), {}, {}, Tail{})),
                    std::make_shared<const SessionView>(tailOf(2, infoOf("bo"), {}, {}, Tail{}))});
    plain.setAIs(many);
    Sessions after = plain;              // shares the list with plain
    Sessions apart = plain;
    apart.setAIs(many);              // an equal list, set apart
    Sessions noList({std::make_shared<const SessionView>(tailOf(1, infoOf("ada"), {}, {}, Tail{}))});
    Sessions noListAfter({std::make_shared<const SessionView>(tailOf(1, infoOf("ada"), {}, {}, Tail{})),
                          std::make_shared<const SessionView>(tailOf(2, infoOf("bo"), {}, {}, Tail{}))});
    const std::size_t bare = noListAfter.diff_from(noList).size();
    CHECK(after.diff_from(before).size() == bare);
    CHECK(apart.diff_from(before).size() == bare);
    read.apply_string(after.diff_from(before));
    CHECK(read == after && read.ais().size() == 2000 && read.aisKnown());
}

// The list of AIs under the read caps (sync/codec.h): 10,000 AIs of 64-byte names, far more than a person sets
// up, make a diff well inside kMaxDiffBytes that reads back whole; and a diff that claims a list too long for the
// bytes that carry it is refused, the window keeping the list it had.
void ais_within_the_caps() {
    std::vector<ServerAI> many;
    for (int i = 0; i < 10000; ++i) {
        std::string name = "ai-" + std::to_string(i);
        name.resize(64, 'x');
        many.push_back(ServerAI{name});
    }
    Sessions big;
    big.setAIs(many);
    const std::string diff = big.diff_from(Sessions());
    CHECK(diff.size() < codec::kMaxDiffBytes / 4);
    Sessions read;
    read.apply_string(diff);
    CHECK(read == big && read.ais().size() == 10000);
    // The same bytes cut short: refused, and the state is the one before.
    Sessions small;
    small.setAIs({ServerAI{"ada"}});
    Sessions held;
    held.apply_string(small.diff_from(Sessions()));
    const Sessions kept = held;
    CHECK(refusedAsBadDiff([&] { held.apply_string(diff.substr(0, diff.size() / 2)); }, ""));
    CHECK(held == kept);
}

// The AIs a window shows: the server's list when the state has one, in its order, each once; otherwise the AIs
// of the state's sessions, in session order, each once, with the model the session names.
void ais_of_a_state() {
    auto view = [](SessionId id, const std::string& name) {
        SessionInfo info = infoOf(name);
        info.model = "m-" + name;
        return std::make_shared<const SessionView>(tailOf(id, info, {}, {}, Tail{}));
    };
    Sessions state({view(1, "bo"), view(2, "ada"), view(3, "bo")});
    std::vector<AIInfo> f = aisOf(state);
    CHECK(f.size() == 2 && f[0].name == "bo" && f[0].model == "m-bo" && f[1].name == "ada");
    state.setAIs({ServerAI{"cy"}, ServerAI{"ada"}, ServerAI{"cy"}, ServerAI{""}});
    f = aisOf(state);
    CHECK(f.size() == 2 && f[0].name == "cy" && f[1].name == "ada" && f[0].model.empty());
    state.setAIs({});
    CHECK(aisOf(state).empty());
}

// The strip follows the server's list: each AI gets a tab at the end of the AIs' zone, in the saved order then
// the list's; an AI that leaves the list loses its tab, with what it held; the tabs standing keep their order.
void apply_ais_follows_the_list() {
    Model m({}, {"sprint"});
    m.add_terminal();
    AIChanges c = applyAIs(m, listOf({"ada", "bo", "cy"}), true, {"cy", "gone", "ada"});
    CHECK(tabNames(m) == "[sprint] cy ada bo [term]");
    CHECK((c.added == std::vector<std::string>{"cy", "ada", "bo"}) && c.removed.empty());
    CHECK(m.tab(m.active()).kind == TabKind::Terminal);     // the active tab stays active
    // The same list again changes nothing.
    c = applyAIs(m, listOf({"ada", "bo", "cy"}), true, {});
    CHECK(c.added.empty() && c.removed.empty() && tabNames(m) == "[sprint] cy ada bo [term]");
    // The person's order is kept; a new AI goes at the end of the AIs.
    CHECK(m.move_tab(3, 1));
    c = applyAIs(m, listOf({"ada", "bo", "cy", "di"}), true, {"di"});
    CHECK(tabNames(m) == "[sprint] bo cy ada di [term]" && (c.added == std::vector<std::string>{"di"}));
    // ada leaves: her tab goes, with its transcript and draft, and its id is reported.
    const std::size_t adaId = m.tab(3).id;
    CHECK(m.append(3, Entry{EntryKind::AI, "said"}) && m.set_draft(3, "unsent"));
    CHECK(m.select_tab(4) && m.select_tab(3));
    c = applyAIs(m, listOf({"bo", "cy", "di"}), true, {});
    CHECK(tabNames(m) == "[sprint] bo cy di [term]");
    CHECK(c.added.empty() && (c.removed == std::vector<std::size_t>{adaId}));
    CHECK(m.tab(m.active()).name == "di");     // she was active: the tab selected before her shows
    // She comes back: a new tab, empty, with a new id.
    c = applyAIs(m, listOf({"bo", "cy", "di", "ada"}), true, {});
    CHECK(tabNames(m) == "[sprint] bo cy di ada [term]" && m.tab(4).id != adaId);
    CHECK(m.tab(4).transcript.empty() && m.tab(4).draft.empty());
    // An empty list empties the AIs' zone.
    c = applyAIs(m, {}, true, {});
    CHECK(tabNames(m) == "[sprint] [term]" && c.removed.size() == 4);
}

// From an older server (no list), the AIs of its sessions are added and none is removed: an AI whose sessions
// are gone keeps its tab, as the window always did.
void apply_ais_without_a_list_only_adds() {
    Model m({});
    AIChanges c = applyAIs(m, listOf({"ada"}), false, {});
    CHECK(tabNames(m) == "ada" && m.active() == 0 && c.added.size() == 1);
    c = applyAIs(m, listOf({"bo"}), false, {});
    CHECK(tabNames(m) == "ada bo" && c.removed.empty());
    c = applyAIs(m, {}, false, {});
    CHECK(tabNames(m) == "ada bo" && c.added.empty() && c.removed.empty());
}

// A state holding the server's list `names`.
Sessions listState(std::initializer_list<const char*> names) {
    Sessions s;
    std::vector<ServerAI> list;
    for (const char* n : names) {
        list.push_back(ServerAI{n});
    }
    s.setAIs(std::move(list));
    return s;
}

// Model::add_ais and Model::remove_ais are the loops of add_ai and remove_ai (last first) in one pass:
// over random strips, selections and histories, the same tabs, ids, active tab and history.
void batch_ais_are_the_loops() {
    Rng rng{20261115};
    for (int round = 0; round < 3000; ++round) {
        Model a({}, rng.chance(2) ? std::vector<std::string>{"sprint"} : std::vector<std::string>{});
        const int steps = static_cast<int>(rng.below(12));
        for (int s = 0; s < steps; ++s) {
            switch (rng.below(4)) {
                case 0: a.add_ai(AIInfo{"f" + std::to_string(rng.below(8)), {}}); break;
                case 1: a.add_terminal(); break;
                case 2: if (a.tab_count() != 0) { a.select_tab(rng.below(a.tab_count())); } break;
                default: if (a.tab_count() != 0) { a.remove_ai(rng.below(a.tab_count())); } break;
            }
        }
        Model b = a;
        const auto same = [](const Model& x, const Model& y) {
            if (x.tab_count() != y.tab_count() || x.active() != y.active() ||
                    x.selection_history() != y.selection_history()) {
                return false;
            }
            for (std::size_t i = 0; i < x.tab_count(); ++i) {
                if (x.tab(i).id != y.tab(i).id || x.tab(i).name != y.tab(i).name) {
                    return false;
                }
            }
            return true;
        };
        // Remove a random set: the loop, last first, against the one pass.
        std::vector<char> gone(64, 0);
        for (char& g : gone) {
            g = rng.chance(2) ? 1 : 0;
        }
        std::vector<std::size_t> loopRemoved;
        for (std::size_t i = a.tab_count(); i-- > 0;) {
            if (a.tab(i).kind == TabKind::AI && gone[a.tab(i).id % gone.size()] != 0) {
                loopRemoved.insert(loopRemoved.begin(), a.tab(i).id);
                a.remove_ai(i);
            }
        }
        const std::vector<std::size_t> passRemoved = b.remove_ais(
            [&gone](const Tab& t) { return gone[t.id % gone.size()] != 0; });
        CHECK(same(a, b) && loopRemoved == passRemoved);
        // Add a random list, names repeated and empty among them.
        std::vector<AIInfo> more;
        const std::size_t count = rng.below(6);
        for (std::size_t k = 0; k < count; ++k) {
            more.push_back(AIInfo{rng.chance(6) ? std::string() : "f" + std::to_string(rng.below(10)), {}});
        }
        std::vector<std::string> loopAdded;
        for (const AIInfo& f : more) {
            if (a.add_ai(f)) {
                loopAdded.push_back(f.name);
            }
        }
        const std::vector<std::string> passAdded = b.add_ais(more);
        CHECK(same(a, b) && loopAdded == passAdded);
    }
}

// An AI's name the window shows is the server's rule for one: a name that breaks it gets no tab and is reported
// once, the rest of the list kept in order.
void ai_names_are_checked() {
    CHECK(aiNameShown("ada") && aiNameShown("a.b-c_9") && aiNameShown(std::string(64, 'x')));
    CHECK(!aiNameShown("") && !aiNameShown(std::string(65, 'x')) && !aiNameShown("a\nb"));
    CHECK(!aiNameShown("tab\there") && !aiNameShown(".hidden") && !aiNameShown("-dash") &&
          !aiNameShown("two words") && !aiNameShown("ünï"));
    Sessions s = listState({"ada", "bad\nname", "bo", "bad\nname", "", "cy"});
    std::vector<std::string> dropped;
    const std::vector<AIInfo> f = aisOf(s, &dropped);
    CHECK(f.size() == 3 && f[0].name == "ada" && f[1].name == "bo" && f[2].name == "cy");
    CHECK(dropped.size() == 2 && dropped[0] == "bad\nname" && dropped[1].empty());
    Sessions old({std::make_shared<const SessionView>(tailOf(1, infoOf("ok"), {}, {}, Tail{})),
                  std::make_shared<const SessionView>(tailOf(2, infoOf("no\x01"), {}, {}, Tail{}))});
    dropped.clear();
    CHECK(aisOf(old, &dropped).size() == 1 && dropped.size() == 1);
    // The strip takes the same rule: no tab for the bad name, and the take reports it.
    Model m({});
    AIStrip strip;
    const StripTake t = strip.take(m, s);
    CHECK(tabNames(m) == "ada bo cy" && t.dropped.size() == 2 && t.past == 0);
    // Past kMaxAITabs (the most an ais.json holds) the rest have no tab, and are counted; a repeat counts once.
    Sessions many;
    std::vector<ServerAI> list;
    for (std::size_t i = 0; i < kMaxAITabs + 44; ++i) {
        list.push_back(ServerAI{"f" + std::to_string(i)});
    }
    list.push_back(ServerAI{"f299"});
    many.setAIs(list);
    std::size_t past = 0;
    const std::vector<AIInfo> shown = aisOf(many, nullptr, &past);
    CHECK(shown.size() == kMaxAITabs && past == 44 && shown.back().name == "f255");
    Model big({});
    AIStrip bigStrip;
    CHECK(bigStrip.take(big, many).past == 44 && big.tab_count() == kMaxAITabs);
}

// What the person typed to an AI the server's list leaves out is kept by name and given back with a new tab for an
// AI of that name: one AI removed and back; every AI gone (an empty list) and the list back; an empty
// draft is not kept. Nothing kept is lost: a kept draft for an AI that never returns stays.
void drafts_outlive_their_tabs() {
    Model m({});
    AIStrip strip;
    strip.take(m, listState({"ada", "bo", "cy"}));
    CHECK(m.set_draft(0, "to ada") && m.set_draft(1, "to bo"));
    StripTake t = strip.take(m, listState({"ada", "cy"}));
    CHECK(tabNames(m) == "ada cy" && t.keptChanged && strip.kept().size() == 1 && strip.kept().at("bo") == "to bo");
    t = strip.take(m, listState({"ada", "bo", "cy"}));
    CHECK(tabNames(m) == "ada cy bo" && t.keptChanged && strip.kept().empty());
    CHECK(m.tab(2).draft == "to bo" && m.tab(0).draft == "to ada");
    // Every AI gone, then back: every draft back, the empty one not kept.
    t = strip.take(m, listState({}));
    CHECK(tabNames(m).empty() && t.keptChanged && strip.kept().size() == 2);
    t = strip.take(m, listState({"cy", "bo", "ada"}));
    CHECK(tabNames(m) == "cy bo ada" && strip.kept().empty());
    CHECK(m.tab(1).draft == "to bo" && m.tab(2).draft == "to ada" && m.tab(0).draft.empty());
    // An AI that never comes back keeps its draft, whatever else comes and goes.
    m.set_draft(0, "to cy");
    strip.take(m, listState({"bo", "ada"}));
    strip.take(m, listState({"bo"}));
    strip.take(m, listState({"bo", "dee"}));
    CHECK(strip.kept().size() == 2 && strip.kept().at("cy") == "to cy" && strip.kept().at("ada") == "to ada");
    // Drafts kept from before (a launch) are given back as their AIs arrive.
    Model again({});
    AIStrip relaunched({}, std::string(), strip.kept());
    relaunched.take(again, listState({"cy"}));
    CHECK(again.tab(0).draft == "to cy" && relaunched.kept().size() == 1);
}

// A state whose AIs are the ones last taken costs nothing: the same list (by pointer) or, from an older server,
// the same sessions' AIs, takes no step. A new list with the same names runs and changes nothing.
void strip_takes_only_a_change() {
    Model m({});
    AIStrip strip;
    Sessions s = listState({"ada", "bo"});
    CHECK(strip.take(m, s).ran);
    Sessions copy = s;
    CHECK(!strip.take(m, s).ran && !strip.take(m, copy).ran);
    Sessions equal = listState({"ada", "bo"});
    const StripTake t = strip.take(m, equal);
    CHECK(t.ran && t.added.empty() && t.removed.empty() && tabNames(m) == "ada bo");
    Sessions unknown;
    CHECK(strip.take(m, unknown).ran && !strip.take(m, unknown).ran);
    Sessions older({std::make_shared<const SessionView>(tailOf(1, infoOf("cy"), {}, {}, Tail{}))});
    CHECK(strip.take(m, older).ran && tabNames(m) == "ada bo cy");
    Sessions grown({std::make_shared<const SessionView>(tailOf(1, infoOf("cy"), {}, {}, Tail{}))});
    CHECK(!strip.take(m, grown).ran);
}

void primary_chat_follows_its_session() {
    Model model({});
    AIStrip strip;
    Mirror mirror;
    std::vector<Action> sent;
    Sessions received;
    const auto deliver = [&](const Sessions& server) {
        received.apply_string(server.diff_from(received));
        takeAIs(strip, model, mirror, received, [&](Action a) { sent.push_back(std::move(a)); });
        mirror.apply(model, received);
    };
    const Sessions empty = listState({});
    deliver(empty);
    const auto roster = received.aisList();
    CHECK(model.tab_count() == 0 && sent.empty());

    const std::string primary(kPrimaryChat);
    const auto hostSession = std::make_shared<const SessionView>(
        tailOf(7, infoOf(primary), {entry(EntryKind::Person, "Hello")}, {}, Tail{}));
    Sessions bound({hostSession});
    bound.shareAIs(empty);
    deliver(bound);
    CHECK(received.aisKnown() && received.ais().empty() && received.aisList() == roster);
    CHECK(sent.empty());
    CHECK(model.tab_count() == 1);
    if (model.tab_count() != 1) return;
    const auto tabId = model.tab(0).id;
    // Named for its harness's product (Glenn, 2026-12-01: "the name according to each harness"), never "Chat".
    CHECK(model.tab(0).name == primary && model.tab(0).displayName() == "Claude");
    CHECK(sessionOf(model, 0, mirror) == 7 && model.tab(0).transcript.size() == 1 &&
          model.tab(0).transcript.front().text == "Hello");

    const auto namedSession = std::make_shared<const SessionView>(
        tailOf(8, infoOf("fern"), {entry(EntryKind::AI, "Named reply")}, {}, Tail{}));
    Sessions both({hostSession, namedSession});
    both.setAIs({{"fern"}});
    deliver(both);
    CHECK(model.tab_count() == 2);
    if (model.tab_count() != 2) return;
    const std::size_t chat = model.tab(0).name == primary ? 0 : 1;
    const std::size_t named = 1 - chat;
    CHECK(model.tab(chat).id == tabId && sessionOf(model, chat, mirror) == 7);
    CHECK(model.tab(named).name == "fern" && sessionOf(model, named, mirror) == 8);
    CHECK(model.tab(named).transcript.size() == 1 && model.tab(named).transcript.front().text == "Named reply");
    CHECK(sent.size() == 1 && sent.front().kind == ActionKind::Ensure && sent.front().aiName == "fern");

    Model restored({}, {"sprint"});
    AIStrip saved({}, "fern", {});
    saved.take(restored, received);
    CHECK(restored.tab(restored.active()).name == "fern" && !saved.pending());

    Sessions unbound({namedSession});
    unbound.shareAIs(both);
    deliver(unbound);
    CHECK(model.tab_count() == 1 && model.tab(0).name == "fern" && sessionOf(model, 0, mirror) == 8);
    CHECK(mirror.session(tabId) == 0 && sent.size() == 1);

    Model fresh({}, {"sprint"});
    AIStrip defaultStrip;
    defaultStrip.take(fresh, unbound);
    defaultStrip.take(fresh, both);
    CHECK(fresh.tab(fresh.active()).name == primary);

    Model chosen({}, {"sprint"});
    AIStrip explicitStrip;
    explicitStrip.take(chosen, unbound);
    CHECK(chosen.tab_count() == 2);
    if (chosen.tab_count() != 2) return;
    CHECK(chosen.select_tab(chosen.tab(0).name == "fern" ? 0 : 1));
    explicitStrip.personSelected();
    explicitStrip.take(chosen, both);
    CHECK(chosen.tab(chosen.active()).name == "fern");
}

void replacement_primary_starts_with_its_own_transcript() {
    const std::string primary(kPrimaryChat);
    const auto first = std::make_shared<const SessionView>(tailOf(14, infoOf(primary),
        {entry(EntryKind::Person, "Old question"), entry(EntryKind::AI, "Old reply")},
        {"Old queue"}, Tail{}, entry(EntryKind::AI, "Old stream", false)));
    Sessions before({first});
    before.setAIs({});
    Model model({});
    AIStrip strip;
    Mirror mirror;
    takeAIs(strip, model, mirror, before, {});
    mirror.apply(model, before);
    CHECK(model.tab_count() == 1);
    if (model.tab_count() != 1) return;
    const auto original = model.tab(0).id;
    CHECK(model.set_draft(0, "For the old session"));
    CHECK(mirror.seen(original).next == 2 && mirror.open(original) != nullptr);
    CHECK(model.tab(0).queue.size() == 1);

    const auto second = std::make_shared<const SessionView>(tailOf(15, infoOf(primary),
        {entry(EntryKind::AI, "New reply")}, {}, Tail{}));
    Sessions after({second});
    after.shareAIs(before);
    before.apply_string(after.diff_from(before));
    takeAIs(strip, model, mirror, before, {});
    mirror.apply(model, before);
    CHECK(model.tab_count() == 1);
    if (model.tab_count() != 1) return;
    const auto& chat = model.tab(0);
    CHECK(chat.displayName() == "Claude" && mirror.session(chat.id) == 15);
    CHECK(chat.transcript.size() == 1 && chat.transcript.front().text == "New reply");
    CHECK(chat.draft.empty() && chat.queue.empty());
    CHECK(mirror.seen(chat.id).next == 1 && mirror.open(chat.id) == nullptr);
}

// The primary conversation's tab (docs/accounts.md, "An AI's name"): a fresh install's one tab is called by its harness's
// product, "Claude", "ChatGPT", "Gemini", "Grok" or "Muse" (Glenn, 2026-12-01), never "Chat"; by the name its AI goes
// by when setup was given one (the server's primary_name, through the wire); a rename relabels the same tab and keeps
// its conversation; a harness nexus does not know keeps "Chat". The tab's name, its identity, stays kPrimaryChat.
void primary_tab_named_for_its_harness_or_its_ai() {
    const std::string primary(kPrimaryChat);
    const std::vector<std::pair<std::string, std::string>> products{
        {"claude", "Claude"}, {"codex", "ChatGPT"}, {"antigravity", "Gemini"}, {"grok", "Grok"}, {"muse", "Muse"},
        {"someday", "Chat"}};
    for (const auto& [harness, shown] : products) {
        SessionInfo info{primary, harness, "main", {}, {}};
        Sessions server({std::make_shared<const SessionView>(tailOf(3, info, {}, {}, Tail{}))});
        server.setAIs({});
        Sessions received;
        received.apply_string(server.diff_from(received));
        Model model({});
        AIStrip strip;
        Mirror mirror;
        takeAIs(strip, model, mirror, received, {});
        CHECK(model.tab_count() == 1);
        if (model.tab_count() != 1) return;
        CHECK(model.tab(0).name == primary && model.tab(0).displayName() == shown);
    }

    // Named at setup: the tab shows the name, carried by the wire; renamed later, the same tab, the same session.
    SessionInfo named{primary, "claude", "main", {}, {}};
    named.primaryName = "Rowan";
    Sessions server({std::make_shared<const SessionView>(tailOf(4, named, {entry(EntryKind::AI, "Hi")}, {}, Tail{}))});
    server.setAIs({});
    Sessions received;
    received.apply_string(server.diff_from(received));
    CHECK(received.find(4) != nullptr && received.find(4)->info.primaryName == "Rowan");
    Model model({});
    AIStrip strip;
    Mirror mirror;
    takeAIs(strip, model, mirror, received, {});
    mirror.apply(model, received);
    CHECK(model.tab_count() == 1 && model.tab(0).displayName() == "Rowan");
    const auto id = model.tab(0).id;
    named.primaryName = "Ash";
    Sessions renamed({std::make_shared<const SessionView>(tailOf(4, named, {entry(EntryKind::AI, "Hi")}, {}, Tail{}))});
    renamed.shareAIs(server);
    received.apply_string(renamed.diff_from(received));
    takeAIs(strip, model, mirror, received, {});
    mirror.apply(model, received);
    CHECK(model.tab_count() == 1 && model.tab(0).id == id && model.tab(0).displayName() == "Ash");
    CHECK(mirror.session(id) == 4 && model.tab(0).transcript.size() == 1);
    // The name taken away: the product again.
    named.primaryName.clear();
    Sessions plain({std::make_shared<const SessionView>(tailOf(4, named, {entry(EntryKind::AI, "Hi")}, {}, Tail{}))});
    plain.shareAIs(server);
    received.apply_string(plain.diff_from(received));
    takeAIs(strip, model, mirror, received, {});
    CHECK(model.tab(0).id == id && model.tab(0).displayName() == "Claude");

    // An AI's tab: its name; a second AI of a product, "Claude-2", shown "Claude 2"; a dashboard as it is.
    Model ais({{"Rowan", ""}, {"Claude-2", ""}}, {"Gemini-2"});
    for (std::size_t i = 0; i < ais.tab_count(); ++i) {
        const Tab& t = ais.tab(i);
        if (t.name == "Rowan") CHECK(t.displayName() == "Rowan");
        if (t.name == "Claude-2") CHECK(t.kind == TabKind::AI && t.displayName() == "Claude 2");
        if (t.name == "Gemini-2") CHECK(t.kind == TabKind::Dashboard && t.displayName() == "Gemini-2");
    }
}

// The tab saved as selected waits for its AI: selected when the AI's tab arrives, unless the person chose a
// tab first; a list from the server that does not name it ends the wait, the selection as it was.
void saved_tab_waits_for_its_ai() {
    Model m({}, {"sprint"});
    AIStrip strip({"bo", "ada"}, "ada", {});
    CHECK(strip.pending());
    strip.take(m, Sessions());                                  // a first state with nothing in it
    CHECK(strip.pending() && m.active() == 0);
    strip.take(m, listState({"ada", "bo"}));
    CHECK(!strip.pending() && tabNames(m) == "[sprint] bo ada" && m.active() == 2);
    // The person chose first: the saved tab is not selected.
    Model n({}, {"sprint"});
    AIStrip chose({}, "ada", {});
    chose.personSelected();
    chose.take(n, listState({"ada"}));
    CHECK(n.active() == 0 && !chose.pending());
    // The server's list without the saved AI: the wait ends, the selection stays.
    Model o({}, {"sprint"});
    AIStrip absent({}, "zed", {});
    absent.take(o, listState({"ada"}));
    CHECK(!absent.pending() && o.active() == 0 && absent.taken());
    // An older server's sessions without it: the wait goes on, since its AI may yet have a session.
    Model p({}, {"sprint"});
    AIStrip waiting({}, "zed", {});
    waiting.take(p, Sessions({std::make_shared<const SessionView>(tailOf(1, infoOf("ada"), {}, {}, Tail{}))}));
    CHECK(waiting.pending() && p.active() == 0);
}

// `nexus --server H --tab N` past the tabs at launch waits for the server's AIs, bounded, before it judges N.
void tab_given_waits_for_the_ais() {
    CHECK(tabWaitsForAIs(true, true, 3, 1));        // tab 3 of the sprint tab alone: wait
    CHECK(!tabWaitsForAIs(true, true, 1, 1));       // there already
    CHECK(!tabWaitsForAIs(true, false, 3, 1));      // no server: no AIs will come, judged at once
    CHECK(!tabWaitsForAIs(false, true, 3, 1));      // no --tab
    Model m({}, {"sprint"});
    AIStrip strip;
    CHECK(tabWaitGoesOn(strip, false, 1000, 21000));    // nothing heard yet
    strip.take(m, Sessions());                          // a state with no list and no session: still waiting
    CHECK(tabWaitGoesOn(strip, false, 1500, 21000));
    CHECK(!tabWaitGoesOn(strip, true, 1500, 21000));    // the link failed: judged now
    CHECK(!tabWaitGoesOn(strip, false, 21000, 21000));  // out of time: judged now
    strip.take(m, listState({"ada", "bo"}));            // the AIs came: tab 3 is bo's
    CHECK(!tabWaitGoesOn(strip, false, 2000, 21000));
    CHECK(m.select_tab(2) && m.tab(2).name == "bo");
}

// A removed AI's tab is forgotten by the mirror: nothing of its session is held for its id.
void mirror_forgets_a_removed_tab() {
    Model m(ais2());
    Mirror mirror;
    const std::size_t ada = m.tab(0).id;
    CHECK(mirror.apply(m, stateOf("ada", {entry(EntryKind::Person, "x")}, {})));
    CHECK(mirror.session(ada) != 0 && mirror.seen(ada).next == 1);
    mirror.forget(ada);
    CHECK(mirror.session(ada) == 0 && mirror.seen(ada).next == 0 && mirror.activity(ada) == nullptr);
}

// /stop all (Glenn, 2026-12-09: "I expect the same blank slate after all tabs are closed"; his ruling at 15:15 ET,
// "Yes fine"): to a server that makes the blank slate (sync::kCapBlankSlate), one stop that says so (kStopAll), naming
// the shown session; the server stops every session of the AI and clears the rest. To a server known to lack it, a
// plain stop of every live session of the tab's AI, the shown one first, each once; none of another AI's. To a server
// whose capabilities are not known, both: the plain stops, then the blank slate's (an older server refuses it, counted).
// Stay stopped when the stop's own record fails (Johnny's walk of #1272): a stop and the person's prompt each change the
// AI's stop in the hub at once, whether or not the store keeps the record ("nexus:stopped:<ai>"), so a failed write
// never lets a stop drop held work nor strands the person's prompt; the failure is logged as an error, and the record
// is written again (Hub::deliverHeld) until it holds what the hub holds.
struct StopRecordFails : MemoryStore {
    bool fail = true;
    bool commit(SessionId id, const std::vector<SessionChange>& changes, const std::string& client, std::uint64_t num,
                std::string* why) override {
        if (fail && (client.starts_with("nexus:stopped:") || client.starts_with("nexus:stop-generation:"))) {
            if (why) *why = "the disk is full";
            return false;
        }
        return MemoryStore::commit(id, changes, client, num, why);
    }
};

void stop_holds_when_its_record_fails() {
    StopRecordFails store;
    Hub hub(store);
    std::vector<std::string> logged;
    hub.quietLogWith([&](const std::string& line) { logged.push_back(line); });
    nexus::accounts::Registry registry;
    registry.accounts = {{"one", "claude"}};
    registry.ais = {{"ada", {"one"}, "one"}};
    hub.useAccounts(registry, nullptr);
    hub.reportSignedIn("one", true);
    withSessions(hub, {"ada"});
    const SessionId ada = 1;
    std::uint64_t num = 1;
    std::string why;
    CHECK(hub.apply(numbered(num++, act(ActionKind::Stop, ada, "")), &why, "window"));
    CHECK(hub.stopped("ada"));          // the stop holds in this run, the record or not
    CHECK(store.applied("nexus:stopped:ada") == 0);
    CHECK(store.applied("nexus:stop-generation:ada") == 0 && hub.state().find(ada)->info.stopGeneration == 2);
    CHECK(std::any_of(logged.begin(), logged.end(), [](const std::string& l) {
        return l.find("ERROR") != std::string::npos && l.find("the disk is full") != std::string::npos;
    }));
    // The person's prompt ends it, the record failing still.
    CHECK(hub.apply(numbered(num++, act(ActionKind::Send, ada, "hello")), &why, "window"));
    CHECK(!hub.stopped("ada"));
    // The store takes writes again: a stop's record is written, and one that failed is written again.
    CHECK(hub.apply(numbered(num++, act(ActionKind::Stop, ada, "")), &why, "window"));
    store.fail = false;
    hub.deliverHeld();
    CHECK(store.applied("nexus:stopped:ada") % 2 == 1 && hub.stopped("ada"));
    // A hub started again reads it from the store.
    Hub again(store);
    CHECK(again.stopped("ada"));
    CHECK(store.applied("nexus:stop-generation:ada") == 2 && again.state().find(ada)->info.stopGeneration == 3);
}

void stop_all_stops_every_session_of_the_ai() {
    auto view = [](SessionId id, const std::string& name) {
        return std::make_shared<const SessionView>(tailOf(id, infoOf(name), {}, {}, Tail{}));
    };
    const Sessions state({view(1, "ada"), view(2, "bo"), view(4, "ada"), view(5, "ada")});
    const std::optional<std::string> old = std::string("merge"), blank = std::string("merge blank-slate");
    const auto stops = stopAllActions(state, "ada", 4, old);
    CHECK(stops.size() == 3);
    CHECK(stops.size() == 3 && stops[0].session == 4 && stops[1].session == 1 && stops[2].session == 5);
    CHECK(std::all_of(stops.begin(), stops.end(), [](const Action& a) {
        return a.kind == ActionKind::Stop && a.text.empty();
    }));
    CHECK(stopAllActions(state, "bo", 2, old).size() == 1);
    CHECK(stopAllActions(state, "cy", 0, old).empty());
    // The shown session is stopped even before the state holds it (a stop is never filtered by the window).
    const auto early = stopAllActions(Sessions(), "ada", 7, old);
    CHECK(early.size() == 1 && early[0].session == 7);

    // The blank slate: one action, the server's to carry out for every session of the AI.
    const auto one = stopAllActions(state, "ada", 4, blank);
    CHECK(one.size() == 1 && one[0].kind == ActionKind::Stop && one[0].session == 4 && one[0].text == kStopAll);
    // No session shown yet: it names the AI's first the state holds; none at all, nothing is sent.
    const auto first = stopAllActions(state, "ada", 0, blank);
    CHECK(first.size() == 1 && first[0].session == 1 && first[0].text == kStopAll);
    CHECK(stopAllActions(state, "cy", 0, blank).empty());
    // Not known: the plain stops, then the blank slate's.
    const auto both = stopAllActions(state, "ada", 4, std::nullopt);
    CHECK(both.size() == 4 && both[0].text.empty() && both[2].text.empty() && both[3].session == 4 &&
          both[3].text == kStopAll);
    CHECK(hasCapability(kHello.capabilities, kCapBlankSlate) && hasCapability(kHello.capabilities, kCapMerge));
}

void stop_target_rules() {
    Model m(ais2(), {"sprint"});
    Mirror mirror;
    SessionId session = 0;
    CHECK(!stopTarget(m, 1, mirror, &session) && session == 0);     // no session shown yet
    mirror.apply(m, stateOf("ada", {}, {}));
    CHECK(!stopTarget(m, 0, mirror, &session) && session == 0);     // the sprint tab
    CHECK(stopTarget(m, 1, mirror, &session) && session == 1);      // an AI's, working or not
    CHECK(!stopTarget(m, 9, mirror, &session));                     // past the tabs
    CHECK(!stopTarget(m, 2, mirror, &session));                     // an AI with no session yet
    const std::size_t terminal = m.tab_count();
    m.add_terminal();
    session = 0;
    CHECK(!stopTarget(m, terminal, mirror, &session) && session == 0);  // a terminal's
}

// The window never filters a stop: whatever the session shows and whether or not the link is up, Command-Escape on an
// AI's tab that shows a session is an action in the outbox, sent in order with the others once the link carries
// them. The server decides each against its state when it processes it.
void stop_never_filtered_by_the_window() {
    Model m(ais2(), {"sprint"});
    Mirror mirror;
    mirror.apply(m, stateOf("ada", {}, {}));    // the link was up: the tab shows ada's session
    Actions outbox;                             // the link is down: nothing leaves the window
    SessionId session = 0;
    CHECK(stopTarget(m, 1, mirror, &session) && session == 1);      // the session shows no turn
    outbox.add(act(ActionKind::Stop, session, ""));
    m.set_draft(1, "hi");
    std::string text;
    CHECK(takePrompt(m, 1, 1024, &text, nullptr));
    outbox.add(act(ActionKind::Send, sessionOf(m, 1, mirror), text));
    for (int i = 0; i < 2; ++i) {
        session = 0;
        CHECK(stopTarget(m, 1, mirror, &session) && session == 1);
        outbox.add(act(ActionKind::Stop, session, ""));
    }
    outbox.add(act(ActionKind::Stop, 7, ""));   // a session the server does not hold
    CHECK(outbox.held().size() == 5);
    // the link comes up: the whole outbox reaches the server, in order
    MemoryStore store;
    RecordingResponder r;
    Hub hub(store, Limits{}, &r);
    withSessions(hub, {"ada"});
    Applier applier;
    std::vector<std::string> outcomes;
    for (const Action& a : applier.apply(Actions::parse(outbox.init_diff()))) {
        std::string why;
        outcomes.push_back(hub.apply(a, &why, "w") ? "ok" : why);
    }
    CHECK((outcomes == std::vector<std::string>{"ok", "ok", "ok", "ok", "no session 7"}));
    CHECK((r.stopped == std::vector<SessionId>{1, 1, 1}));
    CHECK(store.applied("w") == 5);
}

// A close on the server (sync/hub.h, models/SessionLife.tla) over the MemoryStore: the session leaves the state, its
// place under the limit is free, the store keeps it, nothing reaches it again, and its responder is told once. A
// session with prompts waiting, or the AI busy in it, is not closed, with a notice that says why.
void hub_close_frees_the_place() {
    class Closing : public RecordingResponder {
    public:
        void closed(SessionId id) override { closedIds.push_back(id); }
        std::vector<SessionId> closedIds;
    };
    MemoryStore store;
    Closing r;
    Limits limits;
    limits.sessions = 2;
    Hub hub(store, limits, &r);
    withSessions(hub, {"ada", "bo"});
    std::string why;
    CHECK(!hub.apply(ensure(0, "cy"), &why) && why.find("its limit") != std::string::npos);
    // ada busy: not closed, told in its transcript.
    CHECK(hub.setActivity(1, Activity::Busy));
    CHECK(!hub.apply(act(ActionKind::Close, 1, ""), &why) && why.find("was not closed") != std::string::npos);
    CHECK(store.size() == 2 && hub.state().find(1) != nullptr && r.closedIds.empty());
    CHECK(hub.state().find(1)->entries.back()->text.find("was not closed") != std::string::npos);
    CHECK(hub.setActivity(1, Activity::Idle));
    // A close carrying text, and the primary conversation's, are refused and counted.
    CHECK(!hub.apply(act(ActionKind::Close, 1, "why"), &why) && why == "a close carries no text");
    CHECK(hub.apply(act(ActionKind::Close, 1, ""), &why));
    CHECK(store.size() == 1 && store.closed(1) && store.find(1) == nullptr);
    CHECK(store.closedIds() == std::vector<SessionId>{1});
    CHECK(hub.state().find(1) == nullptr && hub.state().first("ada") == nullptr);
    CHECK(r.closedIds == std::vector<SessionId>{1});
    CHECK(!hub.apply(act(ActionKind::Send, 1, "hi"), &why) && why.find("is closed") != std::string::npos);
    CHECK(!hub.setOpen(1, "growing") && !hub.setActivity(1, Activity::Busy));
    // An ensure for ada makes a new session, in the freed place, with the next id.
    CHECK(hub.apply(ensure(0, "ada"), &why));
    CHECK(store.size() == 2 && hub.state().first("ada") != nullptr && hub.state().first("ada")->id == 3);
    // A step to the closed session is refused by the store itself; so is a close that does not end its step.
    CHECK(!store.commit(1, {SessionChange{entry(EntryKind::Notice, "x"), {}}}, {}, 0, &why));
    CHECK(!store.commit(3, {closeChange(), SessionChange{entry(EntryKind::Notice, "x"), {}}}, {}, 0, &why));
    CHECK(store.size() == 2 && !store.closed(3));
    // An archive (Command-W, confirmed) closes bo while bo works, its queue kept in the store; its driver is ended
    // (Responder::closed), and with it the turn. Plant: drop `!archive &&` from Hub::closeSession; it is refused.
    CHECK(hub.setActivity(2, Activity::Busy));
    CHECK(hub.apply(act(ActionKind::Queue, 2, "later"), &why));
    CHECK(hub.apply(act(ActionKind::Close, 2, std::string(kArchiveClose)), &why));
    CHECK(store.closed(2) && hub.state().find(2) == nullptr);
    CHECK((r.closedIds == std::vector<SessionId>{1, 2}));
}

// Friends' mail that waited in an AI's last session tab when the person closed it with Command-W (Hub::blankSlate's
// `carried`): each
// Nexus AI's message is dropped and marked in the session it waited in, its sender's `delivery` query says DROPPED and
// its sender gets a delivery note that says what was done and never that the person did what someone else did; a
// message from an AI outside nexus (no nexus id) is dropped and logged, since nexus cannot tell its sender. A blank
// slate for `nexus-server restart-ai` says it was that verb, not the person. Plant: mark the drop in the last closed
// session found (any of the AI's), or skip the log for a message with no nexus id.
void closing_last_tab_drops_carried_mail_and_tells() {
    MemoryStore store;
    RecordingResponder responder;
    Hub hub(store, Limits{}, &responder, [] { return std::string(); });
    std::vector<std::string> logged;
    hub.quietLogWith([&](const std::string& line) { logged.push_back(line); });
    withSessions(hub, {"ada", "bo"});
    nexus::accounts::Registry registry;
    registry.accounts = {{"home", "claude", nexus::accounts::Billing::Subscription, "", false, ""}};
    registry.ais = {{"ada", {"home"}, "home"}, {"bo", {"home"}, "home"}};
    hub.useAccounts(registry, nullptr);
    const std::string id = "nx-2-0123456789abcdef0123456789abcdef";
    const std::string fromBo = "Nexus message from bo (id " + id + ")\nbo's results for ada";
    const std::string outside = "Message from carol on the message bus (id 1796003830024-0)\ncarol's note";
    DriverState waits = store.find(1)->driver;
    waits.waiting = {fromBo, outside};
    CHECK(store.commit(1, {{nullptr, {}, waits}}, "", 0, nullptr));
    std::string why;
    // Command-W (an archive): a plain close is refused while prompts wait in the session.
    CHECK(hub.apply(act(ActionKind::Close, 1, std::string(kArchiveClose)), &why));
    CHECK(store.closed(1));
    CHECK(store.applied("nexus:mail-dropped:" + id + ":1:bo") == 1);
    CHECK(hub.busDelivery(2, id).starts_with("DROPPED: "));
    CHECK(hub.busDelivery(2, id).find("the person") == std::string::npos);
    bool told = false;
    for (const std::string& note : hub.friendNotes().ready("bo", std::uint64_t(1) << 40))
        told = told || (note.find("Your message " + id + " to ada was dropped: ada was stopped,") != std::string::npos);
    CHECK(told);
    CHECK(std::any_of(logged.begin(), logged.end(), [](const std::string& l) {
        return l.find("an AI outside nexus") != std::string::npos && l.find("closed session 1") != std::string::npos &&
               l.find("cannot be told") != std::string::npos;
    }));
    // `nexus-server restart-ai`'s blank slate (Drivers::restartAI): the note names the verb, not the person.
    CHECK(hub.apply(ensure(0, "ada"), &why));
    const SessionId again = hub.state().first("ada")->id;
    const std::string id2 = "nx-2-fedcba9876543210fedcba9876543210";
    DriverState waits2 = store.find(again)->driver;
    waits2.waiting = {"Nexus message from bo (id " + id2 + ")\nbo's second note"};
    CHECK(store.commit(again, {{nullptr, {}, waits2}}, "", 0, nullptr));
    hub.blankSlate("ada", {}, "restarted by nexus-server restart-ai");
    CHECK(hub.busDelivery(2, id2).starts_with("DROPPED: "));
    bool named = false;
    for (const std::string& note : hub.friendNotes().ready("bo", std::uint64_t(1) << 40))
        if (note.find(id2) != std::string::npos)
            named = note.find("ada was restarted by nexus-server restart-ai,") != std::string::npos &&
                    note.find("the person") == std::string::npos;
    CHECK(named);
}

// A load on the server (Command-L; sync/hub.h Hub::loadSession, models/SessionLife.tla Load) over the
// MemoryStore: an archived session is open again under its own id, in the state at its place by id (creation), its
// driver clean and its responder told; a load past the limit is refused with a notice in the session the tab shows; a
// session closed for good is never loaded; the window's page of archived sessions lists the AI's, newest first by id.
// The action crosses the wire under its own name. Plants: let a load of a /close'd session through (the "closed for
// good" check fails); skip Responder::loaded (the told check fails).
void hub_load_an_archived_session() {
    class Loading : public RecordingResponder {
    public:
        void loaded(SessionId id) override { loadedIds.push_back(id); }
        std::vector<SessionId> loadedIds;
    };
    MemoryStore store;
    Loading r;
    Limits limits;
    limits.sessions = 2;
    Hub hub(store, limits, &r);
    withSessions(hub, {"ada", "bo"});
    std::string why;
    // bo's session 2 archived mid-turn, with a queued prompt; ada's 1 archived idle.
    CHECK(hub.setActivity(2, Activity::Busy));
    CHECK(hub.apply(act(ActionKind::Queue, 2, "later"), &why));
    CHECK(hub.apply(act(ActionKind::Close, 2, std::string(kArchiveClose)), &why));
    CHECK(hub.apply(act(ActionKind::Close, 1, std::string(kArchiveClose)), &why));
    CHECK(store.archived(1) && store.archived(2) && store.size() == 0);
    // ada's page names 1 alone; bo's names 2.
    const auto adaPage = hub.archivedPage("ada", 0).sessions();
    CHECK(adaPage.size() == 1 && adaPage[0]->id == 1);
    CHECK(hub.archivedPage("bo", 0).sessions().size() == 1 && hub.archivedPage("ada", 1).sessions().empty());
    // Two new sessions fill the places (ids 3 and 4); bo's load is refused, said in session 3.
    CHECK(hub.apply(ensure(0, "ada"), &why) && hub.apply(ensure(0, "bo"), &why));
    CHECK(store.size() == 2 && store.nextId() == 5);
    Action back = act(ActionKind::Load, 2, "");
    back.request = 3;
    CHECK(!hub.apply(back, &why) && why.find("was not loaded") != std::string::npos);
    CHECK(hub.state().find(3)->entries.back()->text.find("was not loaded") != std::string::npos);
    CHECK(store.archived(2) && r.loadedIds.empty());
    // Session 4 closed for good: never loaded.
    CHECK(hub.apply(act(ActionKind::Close, 4, ""), &why));
    CHECK(!hub.apply(act(ActionKind::Load, 4, ""), &why) && why.find("closed for good") != std::string::npos);
    // Room: 2 comes back under its own id, between 1 and 3 in the state (id order is creation order), clean.
    CHECK(hub.apply(act(ActionKind::Load, 2, ""), &why));
    CHECK(store.find(2) != nullptr && !store.closed(2) && !store.archived(2) && store.nextId() == 5);
    CHECK(r.loadedIds == std::vector<SessionId>{2});
    std::vector<SessionId> ids;
    for (const auto& s : hub.state().sessions()) ids.push_back(s->id);
    CHECK((ids == std::vector<SessionId>{2, 3}));
    CHECK(store.find(2)->driver.openTurn == 0 && store.find(2)->queue.empty());
    CHECK(hub.state().find(2)->entries.back()->text.find("\u2022 later") != std::string::npos);
    // ada's 1, archived idle with nothing waiting, comes back silent: its transcript as it was, no line saying so.
    CHECK(hub.apply(act(ActionKind::Close, 3, ""), &why));
    const auto lines = store.archivedSession(1)->transcript.size();
    CHECK(hub.apply(act(ActionKind::Load, 1, ""), &why));
    CHECK(store.find(1) != nullptr && store.find(1)->transcript.size() == lines);
    CHECK(hub.archivedPage("bo", 0).sessions().empty());
    // The action crosses the wire under its own name, the shown session with it.
    Actions held(1);
    Action load = act(ActionKind::Load, 1, "");
    load.request = 3;
    held.add(load);
    const auto parsed = Actions::parse(held.init_diff());
    CHECK(parsed.size() == 1 && parsed[0].kind == ActionKind::Load && parsed[0].session == 1 &&
          parsed[0].request == 3);
}

// Command-L's pick in the window (Mirror::awaitLoadShown; models/TabSessions.tla Load, LoadShown): the load's page at
// once, pending, its prompt empty; with nothing out it may go at once (loadSent); the tab shows the loaded session once
// a state holds it, by its id and not as the newest, with what was typed on the page kept; a state past the action
// that holds none ends the wait (refused), the tab back on the session it showed with its draft; a pick replaces it; a
// load of the session already awaited, or of the one shown, does nothing. Plant: match the newest above 0 rather than
// the id (the "six" check fails); clear the draft when the session comes (the "typed" check fails).
void mirror_awaits_a_loaded_session() {
    Model m(ais2());
    Mirror mirror;
    const std::size_t ada = m.tab(0).id;
    auto view = [](SessionId id, const std::string& name, const std::string& text) {
        return std::make_shared<const SessionView>(tailOf(id, infoOf(name), {entry(EntryKind::Person, text)}, {},
                                                          Tail{}));
    };
    const Sessions one({view(1, "ada", "one"), view(5, "ada", "five")});
    mirror.apply(m, one);
    CHECK(mirror.show(m, 0, 5, one));
    m.set_draft(0, "kept for five");
    CHECK(mirror.awaitLoadShown(m, 0, 3));
    CHECK(!mirror.awaitLoadShown(m, 0, 3));                 // the same load again: nothing
    CHECK(mirror.pending(ada) && mirror.loading(ada) == 3 && mirror.awaiting(ada) == 0);
    CHECK(m.tab(0).transcript.empty() && m.tab(0).draft.empty());   // the page at once
    CHECK(!mirror.outstanding(ada) && mirror.createDue(ada));       // nothing out: it may go now
    mirror.loadSent(ada, 7);
    CHECK(!mirror.createDue(ada) && mirror.loading(ada) == 3);
    m.set_draft(0, "typed");
    // Another session made meanwhile, newer than 3, is not it.
    Sessions newer({view(1, "ada", "one"), view(5, "ada", "five"), view(6, "ada", "six")});
    newer.setNextAction(7);
    mirror.apply(m, newer);
    CHECK(mirror.session(ada) == 5 && mirror.loading(ada) == 3 && mirror.pending(ada));
    Sessions back({view(1, "ada", "one"), view(3, "ada", "three"), view(5, "ada", "five"), view(6, "ada", "six")});
    back.setNextAction(8);
    CHECK(mirror.apply(m, back));
    CHECK(mirror.session(ada) == 3 && mirror.loading(ada) == 0 && !mirror.pending(ada));
    CHECK(mirror.takeWaitEnd(ada) == std::make_pair(Mirror::WaitEnd::Made, SessionId(3)));
    CHECK(m.tab(0).transcript.size() == 1 && m.tab(0).transcript[0].text == "three");
    CHECK(m.tab(0).draft == "typed");
    CHECK(!mirror.awaitLoadShown(m, 0, 3));                 // the one shown: nothing
    // Refused: answered with no session 2; the tab goes back to 3, its draft with what was typed on the page.
    CHECK(mirror.awaitLoadShown(m, 0, 2));
    mirror.loadSent(ada, 9);
    m.set_draft(0, "on the page");
    Sessions refused({view(1, "ada", "one"), view(3, "ada", "three"), view(5, "ada", "five")});
    refused.setNextAction(10);
    mirror.apply(m, refused);
    CHECK(mirror.loading(ada) == 0 && mirror.session(ada) == 3 && !mirror.pending(ada));
    CHECK(mirror.takeWaitEnd(ada).first == Mirror::WaitEnd::Refused);
    CHECK(m.tab(0).draft == "typed\non the page");
    CHECK(m.tab(0).transcript.size() == 1 && m.tab(0).transcript[0].text == "three");
    // A pick ends the wait; the load sent is kept in mind until answered, its session kept.
    m.set_draft(0, std::string());
    CHECK(mirror.awaitLoadShown(m, 0, 2));
    mirror.loadSent(ada, 11);
    CHECK(mirror.show(m, 0, 1, refused) && mirror.loading(ada) == 0);
    CHECK(mirror.outstanding(ada) && mirror.droppingLoad(ada) == 2);
}

// One create or load of a tab's with the server at a time (Rowan, 2026-12-05, inside Glenn's "command-l = LOAD";
// models/TabSessions.tla OneCreateOut, Load): Command-L pressed while Command-N's create is out shows the load's page
// at once and holds the load back; the create's page is left as a pick leaves it (its session kept when it comes,
// never shown, never archived). The load goes once the create is answered, made or refused, and its session takes
// the tab with what was typed on its page. Command-N on a load's page leaves it likewise and its create waits for the
// load. A closed load page's session is archived again when it comes. Plants: send the load while a create is out
// (createDue true at once: the first check fails); match Command-N's session by its mark only (the loaded session 2,
// above the mark 1 once it is back, is taken for the new one: the "four" check fails); drop the left page's create
// (outstanding false: "held back" fails).
void mirror_load_waits_for_the_create() {
    Model m(ais2());
    Mirror mirror;
    const std::size_t ada = m.tab(0).id;
    auto view = [](SessionId id, const std::string& text) {
        return std::make_shared<const SessionView>(tailOf(id, infoOf("ada"), {entry(EntryKind::Person, text)}, {},
                                                          Tail{}));
    };
    Sessions first({view(1, "one")});
    first.setNextAction(1);
    mirror.apply(m, first);
    CHECK(mirror.session(ada) == 1);
    // Command-N: create 1 is out, awaiting above 1.
    mirror.awaitNewShown(m, 0, 1, 1);
    CHECK(mirror.pending(ada) && mirror.awaiting(ada) == 1);
    // Command-L on its page, for archived 2 (above the mark): left, the load's page at once, held back.
    CHECK(mirror.leavePage(m, 0, first));
    CHECK(mirror.takeWaitEnd(ada).first == Mirror::WaitEnd::Left);
    CHECK(mirror.awaitLoadShown(m, 0, 2));
    CHECK(mirror.pending(ada) && mirror.loading(ada) == 2 && mirror.deferred(ada));
    CHECK(mirror.outstanding(ada) && !mirror.createDue(ada));      // held back
    m.set_draft(0, "for two");
    // A state before the create's answer: nothing goes.
    mirror.apply(m, first);
    CHECK(!mirror.createDue(ada) && mirror.pending(ada) && mirror.session(ada) == 1);
    // The create answered with session 4: kept, not shown, not archived; now the load may go.
    Sessions made({view(1, "one"), view(4, "four")});
    made.setNextAction(2);
    mirror.apply(m, made);
    CHECK(!mirror.outstanding(ada) && mirror.createDue(ada) && mirror.takeArchives().empty());
    CHECK(mirror.session(ada) == 1 && mirror.pending(ada));
    mirror.loadSent(ada, 2);
    // Session 2 back: it takes the tab (not 4, the AI's first above the old mark), with what was typed.
    Sessions loaded({view(1, "one"), view(2, "two"), view(4, "four")});
    loaded.setNextAction(3);
    mirror.apply(m, loaded);
    CHECK(mirror.session(ada) == 2 && !mirror.pending(ada) && m.tab(0).draft == "for two");
    CHECK(m.tab(0).transcript.size() == 1 && m.tab(0).transcript[0].text == "two");
    // A refused create lets the load go too: Command-N (create 3), then Command-L for archived 5 (refused create).
    m.set_draft(0, std::string());
    mirror.awaitNewShown(m, 0, 4, 3);
    CHECK(mirror.leavePage(m, 0, loaded) && mirror.awaitLoadShown(m, 0, 5) && !mirror.createDue(ada));
    Sessions refusedCreate({view(1, "one"), view(2, "two"), view(4, "four")});
    refusedCreate.setNextAction(4);
    mirror.apply(m, refusedCreate);
    CHECK(mirror.createDue(ada) && mirror.loading(ada) == 5);
    mirror.loadSent(ada, 4);
    // Command-N on the load's page: newSession sees no new session on its way; the page is left, the load kept in
    // mind, and the create waits for it.
    CHECK(mirror.newOnItsWay(ada) == 0);
    CHECK(mirror.leavePage(m, 0, refusedCreate));
    CHECK(mirror.outstanding(ada) && mirror.droppingLoad(ada) == 5);
    mirror.awaitNewDeferred(m, 0);
    CHECK(mirror.deferred(ada) && mirror.loading(ada) == 0 && !mirror.createDue(ada));
    // The load answered (5 back, kept, never archived): the create may go, above 5.
    Sessions five({view(1, "one"), view(2, "two"), view(4, "four"), view(5, "five")});
    five.setNextAction(5);
    mirror.apply(m, five);
    CHECK(mirror.createDue(ada) && mirror.takeArchives().empty() && !mirror.archived(5));
    mirror.createSent(ada, 5, 5);
    CHECK(mirror.awaiting(ada) == 5);
    // A closed load page: its session archived again when it comes, and never shown.
    Sessions six({view(1, "one"), view(2, "two"), view(4, "four"), view(5, "five"), view(6, "six")});
    six.setNextAction(6);
    mirror.apply(m, six);
    CHECK(mirror.session(ada) == 6);
    CHECK(mirror.awaitLoadShown(m, 0, 3));
    mirror.loadSent(ada, 6);
    CHECK(mirror.closeNewPage(m, 0, six) && mirror.session(ada) == 6);
    Sessions three({view(1, "one"), view(2, "two"), view(3, "three"), view(4, "four"), view(5, "five"),
                    view(6, "six")});
    three.setNextAction(7);
    mirror.apply(m, three);
    CHECK((mirror.takeArchives() == std::vector<SessionId>{3}) && mirror.session(ada) == 6);
}

// Command-L on a session again after Command-W on its load's page, the closed load still out (models/TabSessions.tla
// ReloadsClosed, LoadNotArchived, NeverShowsClosed): the second load waits behind the closed one; when that one is
// answered with the session back, the person has asked for it again, so the window does not archive it and the tab
// shows it, no load sent. Archived, a load of it sent behind the archive could be answered by a state the window
// passes over (it held the session archived), the session open and never shown. Plant: drop the `loading` clause in
// Mirror::apply's closed-page archive (takeArchives returns {3}: the first check fails).
void mirror_reload_after_closed_load_is_shown() {
    Model m(ais2());
    Mirror mirror;
    const std::size_t ada = m.tab(0).id;
    auto view = [](SessionId id, const std::string& text) {
        return std::make_shared<const SessionView>(tailOf(id, infoOf("ada"), {entry(EntryKind::Person, text)}, {},
                                                          Tail{}));
    };
    Sessions two({view(2, "two")});
    two.setNextAction(1);
    mirror.apply(m, two);
    CHECK(mirror.session(ada) == 2);
    // Command-L for archived 3, sent; Command-W on its page; Command-L for 3 again: held back behind the closed one.
    CHECK(mirror.awaitLoadShown(m, 0, 3));
    mirror.loadSent(ada, 1);
    CHECK(mirror.closeNewPage(m, 0, two) && mirror.session(ada) == 2);
    CHECK(mirror.takeWaitEnd(ada).first == Mirror::WaitEnd::Closed);
    CHECK(mirror.awaitLoadShown(m, 0, 3));
    CHECK(mirror.deferred(ada) && mirror.loading(ada) == 3 && mirror.outstanding(ada) && !mirror.createDue(ada));
    // The closed load answered: 3 is back. Not archived; the tab shows it, and no load is due.
    Sessions back({view(2, "two"), view(3, "three")});
    back.setNextAction(2);
    mirror.apply(m, back);
    CHECK(mirror.takeArchives().empty() && !mirror.archived(3));
    CHECK(mirror.session(ada) == 3 && !mirror.pending(ada) && mirror.loading(ada) == 0 && !mirror.createDue(ada));
    CHECK(mirror.takeWaitEnd(ada) == std::make_pair(Mirror::WaitEnd::Made, SessionId(3)));
    CHECK(m.tab(0).transcript.size() == 1 && m.tab(0).transcript[0].text == "three");
}

// The dirty flag over the in-memory store (sync::applyStoredStep, the same rule as store::Store::apply): a session made
// is clean, a notice keeps it so, a prompt makes it dirty for good (a later info that says clean does not undo it), and
// a clean session archives like any other ("there is only archive"). Command-N's opening prompt and the AI's answer to
// it keep it clean (Glenn, 2026-12-05: "when I cmd-w on a session, "Let's begin" is marking it dirty, and it
// shouldn't :)"); the person's first typed prompt after them makes it dirty. Plants: let a later info set clean in
// applyStoredStep (the dirty check fails); let an AI's entry dirty it (session 3 reads dirty).
void hub_clean_flag() {
    MemoryStore store;
    Hub hub(store);
    withSessions(hub, {"ada", "bo"});
    std::string why;
    CHECK(hub.state().find(1)->info.clean && hub.state().find(2)->info.clean);
    CHECK(store.commit(2, {SessionChange{entry(EntryKind::Notice, "hello"), {}}}, {}, 0, &why));
    CHECK(store.find(2)->info.clean);
    CHECK(hub.apply(act(ActionKind::Send, 1, "work"), &why));
    CHECK(!store.find(1)->info.clean && !hub.state().find(1)->info.clean);
    CHECK(store.commit(1, {infoChange(madeClean(store.find(1)->info))}, {}, 0, &why));
    CHECK(!store.find(1)->info.clean);
    CHECK(hub.apply(act(ActionKind::Close, 2, std::string(kArchiveClose)), &why));
    CHECK(store.closed(2) && hub.state().find(2) == nullptr);
    // The opening and the AI's answer to it (its reply and a tool's run, as its driver writes them): clean, and the
    // window archives it with no question; then the person types, and it is dirty for good.
    withSessions(hub, {"cy"});
    const SessionId cy = hub.state().first("cy")->id;
    auto opening = act(ActionKind::Send, cy, "Let's begin");
    opening.opening = true;
    CHECK(hub.apply(opening, &why));
    CHECK(store.commit(cy, {SessionChange{entry(EntryKind::AI, "Hello."), {}},
                            SessionChange{entry(EntryKind::Tool, "ls"), {}}}, {}, 0, &why));
    CHECK(store.find(cy)->info.clean && hub.state().find(cy)->info.clean);
    CHECK(archivesWithoutAsking(*hub.state().find(cy), "Let's begin"));
    CHECK(hub.apply(act(ActionKind::Send, cy, "Fix the build"), &why));
    CHECK(!store.find(cy)->info.clean && !archivesWithoutAsking(*hub.state().find(cy), "Let's begin"));
    // A bus message is no answer to the opening: dirty.
    withSessions(hub, {"dee"});
    const SessionId dee = hub.state().first("dee")->id;
    CHECK(store.commit(dee, {SessionChange{entry(EntryKind::Bus, "bo\nhi"), {}}}, {}, 0, &why));
    CHECK(!store.find(dee)->info.clean);
}

// Whether Command-W asks (sync::archivesWithoutAsking): not when the server holds the session clean, nor, from a server
// that does not say, when every entry from the transcript's start is a notice and nothing is queued; otherwise it asks.
// Plant: drop the `info.clean` line; the server-clean case with its start not held fails.
void archives_without_asking_rule() {
    SessionView v;
    CHECK(archivesWithoutAsking(v));                                     // nothing in it at all
    v.entries.push_back(entry(EntryKind::Notice, "made"));
    CHECK(archivesWithoutAsking(v));
    v.queue.push_back("later");
    CHECK(!archivesWithoutAsking(v));
    v.queue.clear();
    v.entries.push_back(entry(EntryKind::Person, "hi"));
    CHECK(!archivesWithoutAsking(v));
    SessionView tail;
    tail.first = 3;                                                      // its start not held: cannot tell
    tail.entries.push_back(entry(EntryKind::Notice, "x"));
    CHECK(!archivesWithoutAsking(tail));
    tail.info.clean = true;                                              // the server says
    CHECK(archivesWithoutAsking(tail));
    // Command-N's opening prompt, sent by the window itself, first, leaves it clean to the window (frame_host.cpp
    // sessionLooksClean), sent or still queued; typed again, after it, or with no opening configured, it does not.
    // Plant: drop the opening clause from archivesWithoutAsking; the sent and the queued opening fail.
    SessionView opened;
    opened.entries.push_back(entry(EntryKind::Notice, "made"));
    opened.entries.push_back(entry(EntryKind::Person, "Let's begin"));
    CHECK(archivesWithoutAsking(opened, "Let's begin"));
    CHECK(!archivesWithoutAsking(opened));                               // no opening configured
    CHECK(!archivesWithoutAsking(opened, "Begin"));
    opened.entries.push_back(entry(EntryKind::Person, "Let's begin"));   // a second one is the person's
    CHECK(!archivesWithoutAsking(opened, "Let's begin"));
    SessionView queuedOpening;
    queuedOpening.queue.push_back("Let's begin");
    CHECK(archivesWithoutAsking(queuedOpening, "Let's begin"));
    queuedOpening.queue.push_back("more");
    CHECK(!archivesWithoutAsking(queuedOpening, "Let's begin"));
    // The AI's answer to the opening, and its tools', leave it clean too (Glenn, 2026-12-05: "when I cmd-w on a session,
    // "Let's begin" is marking it dirty, and it shouldn't :)"); the person's first typed prompt after it makes it dirty.
    // Plant: let an AI's entry fail the walk in archivesWithoutAsking (keepsClean of Notice alone); `answered` asks.
    SessionView answered;
    answered.entries.push_back(entry(EntryKind::Person, "Let's begin"));
    answered.entries.push_back(entry(EntryKind::AI, "Hello"));
    answered.entries.push_back(entry(EntryKind::Tool, "ls"));
    CHECK(archivesWithoutAsking(answered, "Let's begin"));
    SessionView unseen;                                                  // a server that keeps no entry of the opening
    unseen.entries.push_back(entry(EntryKind::AI, "Hello"));
    CHECK(archivesWithoutAsking(unseen, "Let's begin"));
    answered.entries.push_back(entry(EntryKind::Person, "Fix the build"));
    CHECK(!archivesWithoutAsking(answered, "Let's begin"));
    unseen.entries.push_back(entry(EntryKind::Person, "Fix the build"));
    CHECK(!archivesWithoutAsking(unseen, "Let's begin"));
    SessionView bus;
    bus.entries.push_back(entry(EntryKind::Bus, "bo\nhi"));
    CHECK(!archivesWithoutAsking(bus, "Let's begin"));
}

// What a confirmed /close sends: a close of the session the tab shows, then an ensure of its AI; nothing from a tab that
// shows no session, a dashboard's or a terminal's.
void close_actions_rules() {
    Model m(ais2(), {"sprint"});
    Mirror mirror;
    CHECK(closeActions(m, 1, mirror).empty());      // no session shown yet
    mirror.apply(m, stateOf("ada", {}, {}));
    CHECK(closeActions(m, 0, mirror).empty());      // the sprint tab
    const auto actions = closeActions(m, 1, mirror);
    CHECK(actions.size() == 2);
    CHECK(actions.size() == 2 && actions[0].kind == ActionKind::Close && actions[0].session == 1 &&
          actions[0].text.empty());
    CHECK(actions.size() == 2 && actions[1].kind == ActionKind::Ensure && actions[1].aiName == "ada" &&
          actions[1].session == 0);
    CHECK(closeActions(m, 2, mirror).empty());      // bo shows no session
    // Command-W's: a stop of the session first (its turn stopped), then the same close, saying "archive", and the ensure.
    // The stop says "archive" too: that session's turn alone, never the blank slate a plain stop is (Glenn,
    // 2026-12-10: "its a blank slate. tabula rasa."), unless the server is known to lack kCapStopBlank.
    // Plant: drop the stop from closeActions; the first check fails.
    const auto archive = closeActions(m, 1, mirror, true);
    CHECK(archive.size() == 3 && archive[0].kind == ActionKind::Stop && archive[0].session == actions[0].session &&
          archive[0].text == kArchiveClose);
    const auto toNew = closeActions(m, 1, mirror, true, 0, std::string("merge blank-slate stop-blank"));
    CHECK(toNew.size() == 3 && toNew[0].kind == ActionKind::Stop && toNew[0].text == kArchiveClose);
    const auto toOld = closeActions(m, 1, mirror, true, 0, std::string("merge blank-slate"));
    CHECK(toOld.size() == 3 && toOld[0].kind == ActionKind::Stop && toOld[0].text.empty());
    CHECK(archive.size() == 3 && archive[1].kind == ActionKind::Close && archive[1].session == actions[0].session &&
          archive[1].text == kArchiveClose && archive[2].kind == ActionKind::Ensure && archive[2].aiName == "ada");
    CHECK(closeActions(m, 2, mirror, true).empty());
    // A close crosses the wire under its own name.
    Actions held(1);
    for (const Action& a : actions) held.add(a);
    const auto back = Actions::parse(held.init_diff());
    CHECK(back.size() == 2 && back[0].kind == ActionKind::Close && back[0].session == 1);
}

// A tab whose session the server closed shows its AI's first session in the state, from that session's start: the
// draft and held messages stay.
void mirror_follows_a_closed_session() {
    Model m(ais2());
    Mirror mirror;
    const std::size_t ada = m.tab(0).id;
    auto view = [](SessionId id, const std::string& name, const std::string& text) {
        return std::make_shared<const SessionView>(tailOf(id, infoOf(name), {entry(EntryKind::Person, text)}, {},
                                                          Tail{}));
    };
    CHECK(mirror.apply(m, Sessions({view(4, "ada", "four"), view(6, "ada", "six")})));
    CHECK(mirror.session(ada) == 4 && m.tab(0).transcript.size() == 1);
    m.set_draft(0, "typed");
    m.hold_draft(0);
    m.set_draft(0, "still typing");
    // Session 4 closed: the tab shows 6.
    CHECK(mirror.apply(m, Sessions({view(6, "ada", "six")})));
    CHECK(mirror.session(ada) == 6 && sessionOf(m, 0, mirror) == 6);
    CHECK(m.tab(0).transcript.size() == 1 && m.tab(0).transcript[0].text == "six");
    CHECK(m.tab(0).draft == "still typing" && m.tab(0).held == "typed");
    // No session of ada's at all: the tab holds nothing until the ensure's arrives.
    CHECK(mirror.apply(m, Sessions()));
    CHECK(mirror.session(ada) == 6);
    CHECK(mirror.apply(m, Sessions({view(7, "ada", "seven")})));
    CHECK(mirror.session(ada) == 7 && m.tab(0).transcript.size() == 1 && m.tab(0).transcript[0].text == "seven");
}

// Once ServerSession::shutdown closes its remote Actions state, every copy mosh holds refuses new client diffs so
// mosh's shutdown loop never advances ack_num past the last store flush.
void actions_close_refuses_new_diffs() {
    Actions initial;
    initial.trackClose();
    Actions copy = initial;
    Actions sent;
    sent.add(act(ActionKind::Send, sid("ada"), "flushed"));
    copy.apply_string(sent.init_diff());
    CHECK(copy.next() == 2);

    const Actions before = copy;
    sent.add(act(ActionKind::Send, sid("ada"), "after-stop"));
    const std::string diff = sent.diff_from(before);
    initial.close();
    Actions next = copy;
    bool threw = false;
    try {
        next.apply_string(diff);
    } catch (const BadDiff& e) {
        threw = std::string(e.what()).find("shutting down") != std::string::npos;
    }
    CHECK(threw);
    CHECK(next == before);
}

// AI-opened named session creates a visible secondary session with normalized name and opening prompt immediately,
// inheriting origin defaults without mutating origin or stealing active window tab focus.
// Mid-turn commands/notices (/usage, /model refusal, etc.) seal already-displayed growing text BEFORE the notice
// so the notice renders below the text already on screen and later AI text renders below the notice.
void mid_turn_commands_render_below_growing_text() {
    MemoryStore store;
    Hub hub(store, Limits{});
    withSessions(hub, {"emma"});
    CHECK(hub.setOpen(1, "Already displayed AI wall of text."));
    // /name answers with a notice whatever the account (a /usage with no percentage known shows nothing).
    CHECK(hub.apply(act(ActionKind::Send, 1, "/name")));
    const auto* view = hub.state().find(1);
    CHECK(view != nullptr && view->entries.size() == 2);
    CHECK(view->entries[0]->kind == EntryKind::AI && view->entries[0]->closed &&
          view->entries[0]->text == "Already displayed AI wall of text.");
    CHECK(view->entries[1]->kind == EntryKind::Notice && view->entries[1]->answer &&
          view->entries[1]->text.starts_with("**Name**\n"));
    // Subsequent streaming text after the command renders after the notice.
    CHECK(hub.setOpen(1, "Continued AI output.", true));
    view = hub.state().find(1);
    CHECK(view != nullptr && view->entries.size() == 3);
    CHECK(view->entries[2]->kind == EntryKind::AI && !view->entries[2]->closed &&
          view->entries[2]->text == "Continued AI output.");
}

// heavy: a case too slow for the per-pull-request tier (a second or more in a Debug build), run by `sync_test --heavy`
// (sync_unit_heavy, in the nightly). slow: a case of half a second or more in a macOS Debug build (several seconds
// through Android's qemu), run alone as its own test, `sync_test <case>` (sync_unit_slow_<case>; tests/sync/CMakeLists.txt
// names them, and `sync_test --check-slow <names...>` holds the two lists equal), so that no shard carries one: on
// 2026-12-05 the Android job's shards hit their 30 s limit, three times, as a slow case moved between shards when a case
// was added before it. Every other case runs in one of the shards, `sync_test --shard=K/N` (sync_unit_shard_K, on
// every pull request), by its name (shardOf), never its place in kCases: adding a case moves no other.
enum class Weight { Plain, Slow, Heavy };
struct Case {
    const char* name;
    void (*fn)();
    Weight weight = Weight::Plain;
};
constexpr Weight kHeavy = Weight::Heavy;
constexpr Weight kSlow = Weight::Slow;

const Case kCases[] = {
    {"actions_numbered_from_one", actions_numbered_from_one},
    {"actions_diff_apply_random_pairs", actions_diff_apply_random_pairs},
    {"actions_apply_is_idempotent_and_ignores_old", actions_apply_is_idempotent_and_ignores_old},
    {"actions_gap_refused", actions_gap_refused},
    {"actions_subtract", actions_subtract},
    {"actions_diff_from_misuse_throws", actions_diff_from_misuse_throws},
    {"actions_malformed_refused_unchanged", actions_malformed_refused_unchanged},
    {"applier_exactly_once", applier_exactly_once},
    {"actions_through_mosh_bookkeeping", actions_through_mosh_bookkeeping, kSlow},     // 0.5 s macOS Debug
    {"sessions_diff_apply_random_pairs", sessions_diff_apply_random_pairs, kSlow},     // 1.3 s macOS Debug
    {"sessions_open_entry_sends_only_growth", sessions_open_entry_sends_only_growth},
    {"sessions_diff_bounded_by_tail", sessions_diff_bounded_by_tail},
    {"sessions_copy_is_cheap_and_shared", sessions_copy_is_cheap_and_shared},
    {"sessions_removed_session", sessions_removed_tab},
    {"sessions_instance_appended", sessions_instance_appended},
    {"sessions_dashboards_appended", sessions_dashboards_appended},
    {"sessions_malformed_refused_unchanged", sessions_malformed_refused_unchanged},
    {"sessions_through_mosh_bookkeeping", sessions_through_mosh_bookkeeping},
    {"hub_send_and_queue", hub_send_and_queue},
    {"hub_limits", hub_limits},
    {"hub_queue_has_no_limit", hub_queue_has_no_limit},
    {"hub_shares_untouched_sessions", hub_shares_untouched_sessions},
    {"mirror_appends_in_order_once", mirror_appends_in_order_once},
    {"mirror_bus_grants_reconcile_cached_history", mirror_bus_grants_reconcile_cached_history},
    {"mirror_skips_masked_bus_slots_and_respects_clear", mirror_skips_masked_bus_slots_and_respects_clear},
    {"mirror_marks_entries_not_received", mirror_marks_entries_not_received},
    {"mirror_waits_for_open_entry", mirror_waits_for_open_entry},
    {"mirror_queue_keeps_draft", mirror_queue_keeps_draft},
    {"mirror_ignores_other_sessions", mirror_ignores_other_tabs},
    {"mirror_shows_first_session", mirror_shows_first_session},
    {"mirror_shows_a_chosen_session", mirror_shows_a_chosen_session},
    {"mirror_awaits_a_new_session", mirror_awaits_a_new_session},
    {"mirror_load_waits_for_the_create", mirror_load_waits_for_the_create},
    {"mirror_reload_after_closed_load_is_shown", mirror_reload_after_closed_load_is_shown},
    {"session_rows_newest_first", session_rows_newest_first},
    {"session_names", session_names},
    {"session_label_passes_the_opening_prompt", session_label_passes_the_opening_prompt},
    {"opening_prompt_reaches_the_ai_unseen", opening_prompt_reaches_the_ai_unseen},
    {"link_status_lines", link_status_lines},
    {"take_prompt_rules", take_prompt_rules},
    {"actions_stop_kind", actions_stop_kind},
    {"actions_session_kinds", actions_session_kinds},
    {"hub_ensure_makes_one", hub_ensure_makes_one},
    {"hub_create_copies_settings", hub_create_copies_settings},
    {"hub_ids_never_reused", hub_ids_never_reused},
    {"hub_unknown_session_refused", hub_unknown_session_refused},
    {"hub_settings", hub_settings},
    {"conversation_commands", conversation_commands},
    {"settings_are_the_sessions_own", settings_are_the_sessions_own},
    {"usage_of_acp_harnesses", usage_of_acp_harnesses},
    {"restart_reaches_only_its_ai", restart_reaches_only_its_ai},
    {"restart_under_an_older_bundle", restart_under_an_older_bundle},
    {"closing_last_tab_drops_carried_mail_and_tells", closing_last_tab_drops_carried_mail_and_tells},
    {"every_command_answered_out_of_credits_and_signed_out", every_command_answered_out_of_credits_and_signed_out,
     kSlow},  // 1.1 s macOS Debug, 9 to 17 s qemu (shard 3)
    {"model_command_forms", model_command_forms},
    {"model_command_bracketed", model_command_bracketed},
    {"hub_model_limit_choice", hub_model_limit_choice},
    {"hub_model_limit_auto_switch", hub_model_limit_auto_switch},
    {"hub_model_switch_ends_the_hold", hub_model_switch_ends_the_hold},
    {"hub_stop_reaches_the_responder_once", hub_stop_reaches_the_responder_once},
    {"hub_cross_window_stop", hub_cross_window_stop},
    {"hub_stop_without_responder", hub_stop_without_responder},
    {"hub_queue_goes_to_the_responder", hub_queue_goes_to_the_responder},
    {"memory_store_take_refusals", memory_store_take_refusals},
    {"hub_open_entry", hub_open_entry},
    {"sessions_tail_carries_open_apart", sessions_tail_carries_open_apart},
    {"mirror_holds_open_entry_apart", mirror_holds_open_entry_apart},
    {"mirror_queue_follows_the_servers", mirror_queue_follows_the_servers},
    {"ais_cross_the_wire", ais_cross_the_wire},
    {"ais_sent_only_when_changed", ais_sent_only_when_changed},
    {"hub_keeps_one_ais_list", hub_keeps_one_ais_list},
    {"hub_primary_requires_an_installer_binding", hub_primary_requires_an_installer_binding},
    {"hub_primary_session", hub_primary_session},
    {"stop_holds_when_its_record_fails", stop_holds_when_its_record_fails},
    {"ais_within_the_caps", ais_within_the_caps},
    {"ais_of_a_state", ais_of_a_state},
    {"apply_ais_follows_the_list", apply_ais_follows_the_list},
    {"apply_ais_without_a_list_only_adds", apply_ais_without_a_list_only_adds},
    {"batch_ais_are_the_loops", batch_ais_are_the_loops},
    {"ai_names_are_checked", ai_names_are_checked},
    {"drafts_outlive_their_tabs", drafts_outlive_their_tabs},
    {"strip_takes_only_a_change", strip_takes_only_a_change},
    {"primary_chat_follows_its_session", primary_chat_follows_its_session},
    {"replacement_primary_starts_with_its_own_transcript", replacement_primary_starts_with_its_own_transcript},
    {"primary_tab_named_for_its_harness_or_its_ai", primary_tab_named_for_its_harness_or_its_ai},
    {"saved_tab_waits_for_its_ai", saved_tab_waits_for_its_ai},
    {"tab_given_waits_for_the_ais", tab_given_waits_for_the_ais},
    {"mirror_forgets_a_removed_tab", mirror_forgets_a_removed_tab},
    {"stop_target_rules", stop_target_rules},
    {"stop_all_stops_every_session_of_the_ai", stop_all_stops_every_session_of_the_ai},
    {"stop_never_filtered_by_the_window", stop_never_filtered_by_the_window},
    {"hub_close_frees_the_place", hub_close_frees_the_place},
    {"hub_clean_flag", hub_clean_flag},
    {"archives_without_asking_rule", archives_without_asking_rule},
    {"close_actions_rules", close_actions_rules},
    {"hub_load_an_archived_session", hub_load_an_archived_session},
    {"mirror_awaits_a_loaded_session", mirror_awaits_a_loaded_session},
    {"mirror_follows_a_closed_session", mirror_follows_a_closed_session},
    {"sessions_activity_and_tool_lines", sessions_activity_and_tool_lines},
    {"hub_activity", hub_activity},
    {"mirror_signed_out_console", mirror_signed_out_console},
    {"mirror_activity", mirror_activity},
    {"mirror_drops_open_with_the_session", mirror_drops_open_with_the_session},
    {"mirror_gives_each_entry_its_server_index", mirror_gives_each_entry_its_server_index},
    {"link_formats_agree", link_formats_agree},
    {"hello_min_peer", hello_min_peer},
    {"sessions_unknown_kind_is_a_notice", sessions_unknown_kind_is_a_notice},
    {"sessions_text_not_utf8", sessions_text_not_utf8},
    {"sessions_growth_across_a_split_character", sessions_growth_across_a_split_character},
    {"format4_read_caps", format4_read_caps, kSlow},               // 2.9 s macOS Debug, 12.8 s qemu
    {"format4_read_fuzz", format4_read_fuzz, kHeavy},              // 3.8 s macOS Debug
    {"state_files", state_files},
    {"cursor_from_the_servers_state", cursor_from_the_servers_state},
    {"out_of_credits_reaches_the_window", out_of_credits_reaches_the_window},
    {"compaction_reaches_the_window", compaction_reaches_the_window},
    {"actions_close_refuses_new_diffs", actions_close_refuses_new_diffs},
    {"mid_turn_commands_render_below_growing_text", mid_turn_commands_render_below_growing_text},
};

// The shard of a plain case: FNV-1a of its name, modulo the shards. A case's shard depends on its name alone, so a
// case added anywhere in kCases moves no other between shards.
unsigned shardOf(const char* name, unsigned shards) {
    std::uint32_t h = 2166136261u;
    for (const char* c = name; *c; ++c) h = (h ^ static_cast<unsigned char>(*c)) * 16777619u;
    return h % shards;
}

// sync_test: every case. sync_test <case>: that case. sync_test --shard=K/N: the plain cases (neither slow nor heavy)
// whose name's shard (shardOf) is K. sync_test --heavy: the heavy cases. sync_test --list: the cases' names.
// sync_test --check-slow <names...>: whether the slow cases are exactly the names given (tests/sync/CMakeLists.txt's
// list of sync_unit_slow_<case> tests), so no slow case is left to no test and no test names a case that is not slow.
} // namespace

int main(int argc, char** argv) {
    if (argc >= 2 && std::strcmp(argv[1], "--check-slow") == 0) {
        std::set<std::string> given(argv + 2, argv + argc), slow;
        for (const Case& c : kCases)
            if (c.weight == Weight::Slow) slow.insert(c.name);
        for (const auto& n : slow)
            if (!given.contains(n)) std::fprintf(stderr, "sync_test: slow case %s has no sync_unit_slow_ test\n", n.c_str());
        for (const auto& n : given)
            if (!slow.contains(n)) std::fprintf(stderr, "sync_test: sync_unit_slow_%s names no slow case\n", n.c_str());
        return given == slow ? 0 : 1;
    }
    if (argc > 2) {
        std::fprintf(stderr, "usage: sync_test [case | --shard=K/N | --heavy | --list | --check-slow <names...>]\n");
        return 2;
    }
    if (argc == 2 && std::strcmp(argv[1], "--list") == 0) {
        for (const Case& c : kCases)
            std::printf("%s\n", c.name);
        return 0;
    }
    bool sharded = false;
    unsigned shard = 0;
    unsigned shards = 1;
    const bool heavyOnly = argc == 2 && std::strcmp(argv[1], "--heavy") == 0;
    if (argc == 2 && std::strncmp(argv[1], "--shard", 7) == 0) {
        if (std::sscanf(argv[1], "--shard=%u/%u", &shard, &shards) != 2) {
            std::fprintf(stderr, "sync_test: %s is not --shard=K/N\n", argv[1]);
            return 2;
        }
        if (shards == 0 || shard >= shards) {
            std::fprintf(stderr, "sync_test: shard %u of %u does not exist\n", shard, shards);
            return 2;
        }
        sharded = true;
    }
    std::size_t ran = 0;
    for (const Case& c : kCases) {
        if (sharded) {
            if (c.weight != Weight::Plain || shardOf(c.name, shards) != shard)
                continue;
        } else if (heavyOnly) {
            if (c.weight != Weight::Heavy)
                continue;
        } else if (argc == 2 && std::strcmp(argv[1], c.name) != 0) {
            continue;
        }
        const int before = failures;
        try {
            c.fn();
        } catch (const std::exception& e) {
            std::fprintf(stderr, "%s: threw %s\n", c.name, e.what());
            ++failures;
        }
        std::printf("%s %s\n", failures == before ? "ok  " : "FAIL", c.name);
        ++ran;
    }
    if (ran == 0) {
        // A shard or the heavy set with no case in it is as loud as a name that matches none: nothing ran.
        std::fprintf(stderr, "sync_test: no case for %s (--list lists them)\n", argc == 2 ? argv[1] : "");
        return 2;
    }
    return failures == 0 ? 0 : 1;
}
