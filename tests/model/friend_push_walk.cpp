// Trace walk: drives the push of friend status through the real hub (src/sync/hub.cpp: Hub::observeFriends,
// Hub::wakeFriends, the friend notes riding on a person's prompt in Hub::apply, and the one guard against a note inside
// a turn, Hub::notesGivable; src/sync/friend_notes.cpp under it) over a MemoryStore with a seeded random walk, and
// writes the trace as FriendPushTraceData.tla, for TLC to check against models/FriendPush.tla
// (models/FriendPushTrace.tla). No files but its output, no clock, no sockets, no processes.
//
//   friend_push_walk <seed> <steps> <out.tla> [--faulty-mid-turn | --faulty-pips | --faulty-early | --faulty-unfiltered]
//
// AIs a and b are configured at the start; c is added during the walk. The walk plays the driver layer: it tells the hub
// each AI's activity as the supervisor does (Working while its turn runs, Busy while only children of it work, Idle)
// with its children, and its responder takes every prompt and message. A person types to an AI (Hub::apply, a Send
// with a client), whose turn then opens, or which steers a turn that runs; the hub reads the AIs (observeFriends) after
// each change, and wakes the AIs a new AI's note is for (wakeFriends). Each AI has the kind human turned off, since a
// person typing is a change the model does not carry. Its clock moves in ticks of half kCoalesceMs.
//
// The steps it records, each with the code's state after it (the AIs configured, each AI's turn, children and kinds
// off, the changes held for it, the time the oldest came, the new AIs waiting to be told it, the clock):
//   give    the notes held for an AI left it: riding on a person's prompt, or in a turn of its own for a new AI
//   open    an AI's turn opens (a person's prompt to it, idle)
//   close   an AI's turn ends
//   kids    a child agent of an AI comes or goes
//   add     a new AI is configured
//   mask    an AI sets the kinds it has off (nexus_bus_status notify)
//   tick    time passes
// A person's prompt to an AI whose turn runs (a steer) is no step: nothing of the model changes, and a note given
// then is a "give" step the spec refuses.
//
// The faults, for the tests that show the check can fail:
//   --faulty-mid-turn     a driver whose activity reads idle for a moment while its turn runs, as a steer comes
//   --faulty-pips         a driver whose activity flickers to idle and back as a child starts in a running turn
//   --faulty-early        a hub whose clock runs a window ahead when it gives (held notes before their window)
//   --faulty-unfiltered   a notify the walk records but never sends

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <memory>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include "accounts/registry.h"
#include "sync/actions.h"
#include "sync/friend_notes.h"
#include "sync/hub.h"
#include "sync/sessions.h"

namespace {

using namespace nexus;

constexpr std::uint64_t kTick = sync::kCoalesceMs / 2;
const std::vector<std::string> kAIs{"a", "b", "c"};
const std::vector<std::string> kStarting{"a", "b"};
const std::vector<sync::NoteKind> kMask{sync::NoteKind::Working, sync::NoteKind::Stopped, sync::NoteKind::AiAdded};

[[noreturn]] void fail(const std::string& why) {
    std::fprintf(stderr, "friend_push_walk: %s\n", why.c_str());
    std::exit(1);
}

std::uint64_t rngState = 1;
std::uint64_t rnd(std::uint64_t n) {
    rngState ^= rngState << 13;
    rngState ^= rngState >> 7;
    rngState ^= rngState << 17;
    return rngState % n;
}

std::string q(const std::string& s) { return "\"" + s + "\""; }

enum class Fault { None, MidTurn, Pips, Early, Unfiltered };

// The driver layer as the hub sees it: every prompt and message taken.
struct Responder : sync::Responder {
    sync::SessionInfo defaults(const std::string& aiName) const override {
        return sync::SessionInfo{aiName, sync::kDefaultHarness, "", "", ""};
    }
    std::vector<sync::SessionChange> prepareBus(sync::SessionId, const std::string&, std::string& why) override {
        why.clear();
        return {};
    }
    std::vector<sync::SessionChange> send(sync::SessionId, const std::string&) override { return {}; }
    std::vector<sync::SessionChange> queue(sync::SessionId, const std::string&) override { return {}; }
    std::vector<sync::SessionChange> stop(sync::SessionId) override { return {}; }
    void sent(sync::SessionId, bool) override {}
    void configured(sync::SessionId, const sync::SessionInfo&) override {}
};

struct Ai {
    bool working = false;
    unsigned kids = 0;
    sync::KindsOff off = 0;
    sync::SessionId id = 0;
};

using Held = std::map<std::string, sync::FriendNotes::Held>;
using Joined = std::map<std::string, std::vector<sync::FriendEvent>>;

class Walk {
public:
    explicit Walk(Fault fault) : fault_(fault) {
        hub_ = std::make_unique<sync::Hub>(store_, sync::Limits{}, &responder_);
        hub_->goalsWith([this] { return now() + (early_ ? sync::kCoalesceMs : 0); });
        for (const auto& name : kStarting) registry_.ais.push_back(accounts::AI{name, {}, {}});
        if (!hub_->useAccounts(registry_, nullptr).empty()) fail("useAccounts");
        for (const auto& name : kAIs) ais_[name];
        for (const auto& name : kStarting) join(name);
        hub_->observeFriends();     // the first reading: it tells nothing
    }

    void run(std::size_t steps) {
        for (std::size_t s = 0; s < steps; ++s) step();
    }

    bool fired() const {
        switch (fault_) {
        case Fault::None:
            return heldGiven_ > 0 && joinedGiven_ > 0 && masked_ > 0 && pipsInTurn_ > 0 && steers_ > 0 &&
                   busyStops_ > 0 && busySteers_ > 0;
        case Fault::MidTurn: return midTurn_;
        case Fault::Pips: return pipsTold_;
        case Fault::Early: return early_given_;
        case Fault::Unfiltered: return unfiltered_;
        }
        return false;
    }

    void write(const char* path, std::uint64_t seed) const {
        std::ofstream out(path);
        out << "---- MODULE FriendPushTraceData ----\n"
            << "\\* Written by tests/model/friend_push_walk.cpp, seed " << seed << "\n"
            << "EXTENDS Sequences, TLC\n"
            << "TraceAIs == {\"a\", \"b\", \"c\"}\n"
            << "TraceStarting == {\"a\", \"b\"}\n"
            << "TraceMaskKinds == {\"working\", \"stopped\", \"ai-added\"}\n"
            << "TraceWindow == " << sync::kCoalesceMs / kTick << "\n"
            << "TraceMaxClock == " << clock_ << "\n"
            << "TraceMaxHeld == " << sync::kMaxHeld << "\n"
            << "Trace == <<\n";
        for (std::size_t i = 0; i < trace_.size(); ++i) out << (i ? ",\n" : "") << trace_[i];
        out << "\n>>\n====\n";
        if (!out) fail(std::string("cannot write ") + path);
    }

private:
    std::uint64_t now() const { return 1'796'000'000'000 + clock_ * kTick; }

    std::string client() { return "walk"; }

    void apply(sync::Action action) {
        action.num = ++num_;
        std::string why;
        if (!hub_->apply(action, &why, client())) fail("apply: " + why);
    }

    // A configured AI's session, and the kind human off for it (a person typing is no change of the model's).
    void join(const std::string& name) {
        sync::Action ensure;
        ensure.kind = sync::ActionKind::Ensure;
        ensure.aiName = name;
        apply(ensure);
        for (const auto& s : hub_->state().sessions())
            if (s->info.aiName == name) ais_.at(name).id = s->id;
        if (!ais_.at(name).id) fail("no session for " + name);
        if (hub_->busStatus(ais_.at(name).id, "notify off human").find("Off: human.") == std::string::npos)
            fail("notify off human for " + name);
        present_.insert(name);
    }

    // What the supervisor tells the hub: Working while its turn runs, Busy while only children work, else Idle.
    void tell(const std::string& name) {
        const Ai& ai = ais_.at(name);
        const auto activity = ai.working ? sync::Activity::Working : ai.kids ? sync::Activity::Busy : sync::Activity::Idle;
        hub_->setActivity(ai.id, activity, (ai.working ? 1 : 0) + ai.kids);
        hub_->setChildren(ai.id, ai.kids, {});
        hub_->setTurnOpen(ai.id, ai.working);
    }

    void person(const std::string& name, const std::string& text) {
        sync::Action send;
        send.kind = sync::ActionKind::Send;
        send.session = ais_.at(name).id;
        send.text = text;
        apply(send);
    }

    // The notes that left each AI between `held`/`joined` and the hub's now, each its own "give" step.
    void gives(const Held& held, const Joined& joined) {
        Held h = held;
        Joined j = joined;
        const auto& nowHeld = hub_->friendNotes().held();
        const auto& nowJoined = hub_->friendNotes().joined();
        for (const auto& name : kAIs) {
            const auto before = std::pair{held.find(name), joined.find(name)};
            const bool heldLeft = before.first != held.end() && !nowHeld.contains(name);
            const bool joinedLeft = before.second != joined.end() && !nowJoined.contains(name);
            if (!heldLeft && !joinedLeft) continue;
            const Ai& ai = ais_.at(name);
            if (ai.working) midTurn_ = true;
            if (heldLeft) {
                ++heldGiven_;
                if (now() < before.first->second.first + sync::kCoalesceMs) early_given_ = true;
                h.erase(name);
            }
            if (joinedLeft) {
                ++joinedGiven_;
                j.erase(name);
            }
            record("give", name, 0, h, j);
        }
    }

    std::string pick(bool presentOnly) {
        std::vector<std::string> from;
        for (const auto& name : kAIs)
            if (!presentOnly || present_.contains(name)) from.push_back(name);
        return from[rnd(from.size())];
    }

    void open(const std::string& name) {
        Ai& ai = ais_.at(name);
        const Held held = hub_->friendNotes().held();
        const Joined joined = hub_->friendNotes().joined();
        if (ai.working) {
            // A steer into the turn that runs: nothing changes, and no note goes in.
            ++steers_;
            const bool lag = fault_ == Fault::MidTurn;
            if (lag) {
                hub_->setActivity(ai.id, sync::Activity::Idle, 0);
                hub_->setTurnOpen(ai.id, false);
            }
            early_ = fault_ == Fault::Early;
            person(name, "steer");
            early_ = false;
            if (lag) tell(name);
            gives(held, joined);
            return;
        }
        if (ai.kids) ++busySteers_;     // Busy: a turn opens, and still no note (a child of it works)
        early_ = fault_ == Fault::Early;
        person(name, "go");
        early_ = false;
        gives(held, joined);
        ai.working = true;
        tell(name);
        hub_->observeFriends();
        record("open", name);
    }

    void step() {
        switch (rnd(fault_ == Fault::None ? 9 : 8)) {
        case 0:
        case 1:
            open(pick(true));
            return;
        case 2: {
            const auto name = pick(true);
            Ai& ai = ais_.at(name);
            if (!ai.working) return;
            ai.working = false;
            tell(name);
            hub_->observeFriends();
            record("close", name);
            return;
        }
        case 3: {
            const auto name = pick(true);
            Ai& ai = ais_.at(name);
            const unsigned was = ai.kids;
            ai.kids = ai.kids ? 0 : 1;
            if (ai.working) ++pipsInTurn_;
            if (!ai.working && was && !ai.kids) ++busyStops_;
            const auto held = hub_->friendNotes().held();
            if (fault_ == Fault::Pips && ai.working && ai.kids) {
                hub_->setActivity(ai.id, sync::Activity::Idle, 0);
                hub_->observeFriends();
            }
            tell(name);
            hub_->observeFriends();
            if (ai.working && hub_->friendNotes().held() != held) pipsTold_ = true;
            record("kids", name, ai.kids);
            return;
        }
        case 4: {
            if (rnd(4) != 0 || present_.contains("c")) return;   // added once, after the walk ran a while with two
            registry_.ais.push_back(accounts::AI{"c", {}, {}});
            if (!hub_->useAccounts(registry_, nullptr).empty()) fail("useAccounts with c");
            join("c");
            hub_->observeFriends();
            record("add", "c");
            return;
        }
        case 5: {
            if (rnd(3) != 0) return;
            const auto name = pick(true);
            Ai& ai = ais_.at(name);
            sync::KindsOff off = 0;
            std::string names;
            for (const auto kind : kMask)
                if (rnd(4) == 0) {
                    off |= sync::bit(kind);
                    names += (names.empty() ? "" : ",") + std::string(sync::kindName(kind));
                }
            if (off == ai.off) return;
            ai.off = off;
            if (fault_ != Fault::Unfiltered) {
                hub_->busStatus(ai.id, "notify on working,stopped,ai-added");
                if (!names.empty()) hub_->busStatus(ai.id, "notify off " + names);
            }
            for (const auto& [to, held] : hub_->friendNotes().held())
                for (const auto& e : held.events)
                    if (ais_.at(to).off & sync::bit(e.kind)) unfiltered_ = true;
            ++masked_;
            record("mask", name);
            return;
        }
        case 6:
            ++clock_;
            record("tick", "a");
            return;
        case 7: {   // the AIs a new AI's note wakes (Hub::serveFriendNotes)
            const Held held = hub_->friendNotes().held();
            const Joined joined = hub_->friendNotes().joined();
            early_ = fault_ == Fault::Early;
            hub_->wakeFriends();
            early_ = false;
            gives(held, joined);
            return;
        }
        default: {  // a run of turns by one AI with nobody else given anything
            const auto name = pick(true);
            for (int n = 0; n < 8; ++n) {
                Ai& ai = ais_.at(name);
                if (ai.working) {
                    ai.working = false;
                    tell(name);
                    hub_->observeFriends();
                    record("close", name);
                } else {
                    open(name);
                }
            }
            return;
        }
        }
    }

    std::string offOf(const Ai& ai) const {
        std::string out = "{";
        for (const auto kind : kMask)
            if (ai.off & sync::bit(kind)) out += (out.size() > 1 ? ", " : "") + q(sync::kindName(kind));
        return out + "}";
    }

    template <typename F>
    std::string fnOf(F f) const {
        std::string out = "(";
        for (std::size_t j = 0; j < kAIs.size(); ++j) out += (j ? " @@ " : "") + q(kAIs[j]) + " :> " + f(kAIs[j]);
        return out + ")";
    }

    void record(const std::string& op, const std::string& name, unsigned n = 0) {
        record(op, name, n, hub_->friendNotes().held(), hub_->friendNotes().joined());
    }

    void record(const std::string& op, const std::string& name, unsigned n, const Held& held, const Joined& joined) {
        std::string presentSet = "{";
        for (const auto& p : present_) presentSet += (presentSet.size() > 1 ? ", " : "") + q(p);
        presentSet += "}";
        const Ai& ai = ais_.at(name);
        const std::uint64_t base = 1'796'000'000'000;
        std::ostringstream r;
        r << "[op |-> " << q(op) << ", a |-> " << q(name) << ", n |-> " << n << ", K |-> " << offOf(ai)
          << ", present |-> " << presentSet
          << ", st |-> " << fnOf([this](const std::string& x) { return q(ais_.at(x).working ? "working" : "idle"); })
          << ", kids |-> " << fnOf([this](const std::string& x) { return std::to_string(ais_.at(x).kids); })
          << ", off |-> " << fnOf([this](const std::string& x) { return offOf(ais_.at(x)); })
          << ", held |-> " << fnOf([&](const std::string& x) {
                 std::string s = "<<";
                 if (const auto it = held.find(x); it != held.end())
                     for (std::size_t k = 0; k < it->second.events.size(); ++k) {
                         const auto& e = it->second.events[k];
                         s += (k ? ", " : "") + std::string("[k |-> ") + q(sync::kindName(e.kind)) + ", a |-> " +
                             q(e.about) + "]";
                     }
                 return s + ">>";
             })
          << ", first |-> " << fnOf([&](const std::string& x) {
                 const auto it = held.find(x);
                 return std::to_string(it == held.end() ? 0 : (it->second.first - base) / kTick);
             })
          << ", joined |-> " << fnOf([&](const std::string& x) {
                 std::string s = "<<";
                 if (const auto it = joined.find(x); it != joined.end())
                     for (std::size_t k = 0; k < it->second.size(); ++k) s += (k ? ", " : "") + q(it->second[k].about);
                 return s + ">>";
             })
          << ", clock |-> " << clock_ << "]";
        trace_.push_back(r.str());
    }

    Fault fault_;
    sync::MemoryStore store_;
    Responder responder_;
    accounts::Registry registry_;
    std::unique_ptr<sync::Hub> hub_;
    std::map<std::string, Ai> ais_;
    std::set<std::string> present_;
    std::uint64_t clock_ = 0;
    std::uint64_t num_ = 0;
    bool early_ = false;
    std::size_t heldGiven_ = 0, joinedGiven_ = 0, masked_ = 0, pipsInTurn_ = 0, steers_ = 0, busyStops_ = 0,
                busySteers_ = 0;
    bool midTurn_ = false, pipsTold_ = false, early_given_ = false, unfiltered_ = false;
    std::vector<std::string> trace_;
};

} // namespace

int main(int argc, char** argv) {
    static const std::map<std::string, Fault> faults{{"--faulty-mid-turn", Fault::MidTurn}, {"--faulty-pips", Fault::Pips},
                                                     {"--faulty-early", Fault::Early},
                                                     {"--faulty-unfiltered", Fault::Unfiltered}};
    if (argc < 4 || argc > 5 || (argc == 5 && !faults.contains(argv[4]))) {
        std::fprintf(stderr, "usage: friend_push_walk <seed> <steps> <out.tla> [--faulty-mid-turn | --faulty-pips | "
                             "--faulty-early | --faulty-unfiltered]\n");
        return 2;
    }
    const std::uint64_t seed = std::strtoull(argv[1], nullptr, 10);
    const std::size_t steps = std::strtoull(argv[2], nullptr, 10);
    const Fault fault = argc < 5 ? Fault::None : faults.at(argv[4]);
    // A walk that never did what its check is about would pass for the wrong reason: try the seed's next attempts until
    // one does.
    for (std::uint64_t attempt = 0; attempt < 200; ++attempt) {
        rngState = (seed * 1000 + attempt) * 0x9E3779B97F4A7C15ull + 1;
        Walk walk(fault);
        walk.run(steps);
        if (walk.fired()) {
            walk.write(argv[3], seed);
            return 0;
        }
    }
    fail("no walk from seed " + std::to_string(seed) + " did what its check is about in 200 attempts");
}
