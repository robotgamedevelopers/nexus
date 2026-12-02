// Trace walk: drives the push of friend status (src/sync/friend_notes.cpp, FriendNotes) with a seeded random walk and
// writes the trace as FriendPushTraceData.tla, for TLC to check against models/FriendPush.tla
// (models/FriendPushTrace.tla). No files but its output, no clock, no sockets, no processes.
//
//   friend_push_walk <seed> <steps> <out.tla> [--faulty-mid-turn | --faulty-pips | --faulty-early | --faulty-unfiltered]
//
// AIs a and b are configured at the start; c is added during the walk. The walk plays the hub's part, as
// Hub::serveFriendNotes and Hub::giveNotes do: it keeps each AI's FriendStatus (its turn and its children),
// reads every AI to FriendNotes::observe after each change with the kinds each turned off, turns kinds off with
// FriendNotes::turnedOff, and gives notes with FriendNotes::take, passing the AI's turn, at a turn about to open or to an
// AI FriendNotes::toWake names. Its clock moves in ticks of half kCoalesceMs.
//
// The steps it records, each with the code's state after it (the AIs configured, each AI's turn, children and kinds
// off, the changes held for it, the time the oldest came, the new AIs waiting to be told it, the clock):
//   open    an AI's turn opens (given what waits for it first, as Hub::giveNotes does before a prompt)
//   close   an AI's turn ends
//   kids    a child agent of an AI comes or goes
//   add     a new AI is configured
//   mask    an AI sets the kinds it has off (nexus_bus_status notify)
//   tick    time passes
//   give    an AI is given notes: its turn about to open, or woken for a new AI
//
// The faults, for the tests that show the check can fail:
//   --faulty-mid-turn     a hub that gives notes without asking whether the AI's turn runs
//   --faulty-pips         a hub that reads an AI with a child running as working (pips told as starting work)
//   --faulty-early        a hub whose clock runs a window ahead when it gives (held notes before their window)
//   --faulty-unfiltered   a hub that reads no AI's kinds off to observe

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include "sync/friend_notes.h"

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

struct Ai {
    bool working = false;
    unsigned kids = 0;
    sync::KindsOff off = 0;
};

class Walk {
public:
    explicit Walk(Fault fault) : fault_(fault) {
        for (const auto& name : kStarting) present_.insert(name);
        for (const auto& name : kAIs) ais_[name];
        observe();   // the first reading: it tells nothing
    }

    void run(std::size_t steps) {
        for (std::size_t s = 0; s < steps; ++s) step();
    }

    bool fired() const {
        switch (fault_) {
        case Fault::None: return heldGiven_ > 0 && joinedGiven_ > 0 && masked_ > 0 && pipsSteps_ > 0 && capped_;
        case Fault::MidTurn: return midTurn_;
        case Fault::Pips: return pipsTold_;
        case Fault::Early: return early_;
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
    std::uint64_t now() const { return clock_ * kTick; }

    sync::FriendStatus status(const std::string& name) const {
        const Ai& ai = ais_.at(name);
        sync::FriendStatus f;
        f.name = name;
        const bool reads = ai.working || (fault_ == Fault::Pips && ai.kids > 0);
        f.state = reads ? "working" : "idle";
        f.pips = ai.kids + (ai.working ? 1 : 0);
        f.children.assign(ai.kids, "");
        return f;
    }

    void observe() {
        std::vector<sync::FriendStatus> all;
        for (const auto& name : kAIs)
            if (present_.contains(name)) all.push_back(status(name));
        const auto off = [this](const std::string& name) { return ais_.at(name).off; };
        notes_.observe(now(), all, {}, fault_ == Fault::Unfiltered ? std::function<sync::KindsOff(const std::string&)>{}
                                                                    : off);
        for (const auto& [to, held] : notes_.held())
            for (const auto& e : held.events)
                if (ais_.at(to).off & sync::bit(e.kind)) unfiltered_ = true;
        for (const auto& [to, held] : notes_.held())
            if (held.events.size() == sync::kMaxHeld) capped_ = true;
    }

    std::string pick(bool presentOnly) {
        std::vector<std::string> from;
        for (const auto& name : kAIs)
            if (!presentOnly || present_.contains(name)) from.push_back(name);
        return from[rnd(from.size())];
    }

    // Hub::giveNotes: the notes for `name`, given only when its turn does not run (unless the fault forgets to ask).
    bool give(const std::string& name) {
        const Ai& ai = ais_.at(name);
        const bool working = fault_ == Fault::MidTurn ? false : ai.working;
        const auto before = notes_.held();
        const auto joinedBefore = notes_.joined();
        const std::uint64_t at = fault_ == Fault::Early ? now() + sync::kCoalesceMs : now();
        const auto notes = notes_.take(name, at, working);
        if (notes.empty()) return false;
        if (ai.working) midTurn_ = true;
        const auto it = before.find(name);
        if (it != before.end() && !notes_.held().contains(name)) {
            ++heldGiven_;
            if (now() < it->second.first + sync::kCoalesceMs) early_ = true;
        }
        if (joinedBefore.contains(name)) ++joinedGiven_;
        record("give", name);
        return true;
    }

    void step() {
        switch (rnd(fault_ == Fault::None ? 9 : 8)) {
        case 0: {   // a turn opens: what waits for the AI first, as before a prompt
            const auto name = pick(true);
            Ai& ai = ais_.at(name);
            if (ai.working) {
                if (fault_ == Fault::MidTurn) give(name);
                return;
            }
            give(name);
            ai.working = true;
            observe();
            record("open", name);
            return;
        }
        case 1: {
            const auto name = pick(true);
            Ai& ai = ais_.at(name);
            if (!ai.working) return;
            ai.working = false;
            observe();
            record("close", name);
            return;
        }
        case 2: {
            const auto name = pick(true);
            Ai& ai = ais_.at(name);
            ai.kids = ai.kids ? 0 : 1;
            const auto held = notes_.held();
            observe();
            ++pipsSteps_;
            if (notes_.held() != held) pipsTold_ = true;
            record("kids", name, ai.kids);
            return;
        }
        case 3:
            return;
        case 4: {
            if (rnd(4) != 0) return;   // added rarely, so the walk runs with two AIs a while first
            const auto name = pick(false);
            if (present_.contains(name)) return;
            present_.insert(name);
            observe();
            record("add", name);
            return;
        }
        case 5: {
            if (rnd(3) != 0) return;
            const auto name = pick(true);
            Ai& ai = ais_.at(name);
            sync::KindsOff off = 0;
            for (const auto kind : kMask)
                if (rnd(4) == 0) off |= sync::bit(kind);
            if (off == ai.off) return;
            ai.off = off;
            notes_.turnedOff(name, off);
            ++masked_;
            record("mask", name);
            return;
        }
        case 6:
            ++clock_;
            record("tick", "a");
            return;
        case 7: {   // the AIs a new AI's note wakes (Hub::serveFriendNotes)
            const auto wake = notes_.toWake([this](const std::string& name) {
                return fault_ == Fault::MidTurn ? false : ais_.at(name).working;
            });
            if (!wake.empty()) give(wake[rnd(wake.size())]);
            return;
        }
        default: {  // a run of turns by one AI, nobody else given anything: the cap on what is held
            const auto name = pick(true);
            for (int n = 0; n < 8; ++n) {
                Ai& ai = ais_.at(name);
                if (!ai.working) give(name);
                ai.working = !ai.working;
                observe();
                record(ai.working ? "open" : "close", name);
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
        std::string presentSet = "{";
        for (const auto& p : present_) presentSet += (presentSet.size() > 1 ? ", " : "") + q(p);
        presentSet += "}";
        const auto& held = notes_.held();
        const auto& joined = notes_.joined();
        const Ai& ai = ais_.at(name);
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
                 return std::to_string(it == held.end() ? 0 : it->second.first / kTick);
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
    sync::FriendNotes notes_;
    std::map<std::string, Ai> ais_;
    std::set<std::string> present_;
    std::uint64_t clock_ = 0;
    std::size_t heldGiven_ = 0, joinedGiven_ = 0, masked_ = 0, pipsSteps_ = 0;
    bool capped_ = false, midTurn_ = false, pipsTold_ = false, early_ = false, unfiltered_ = false;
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
    for (std::uint64_t attempt = 0; attempt < 1000; ++attempt) {
        rngState = (seed * 1000 + attempt) * 0x9E3779B97F4A7C15ull + 1;
        Walk walk(fault);
        walk.run(steps);
        if (walk.fired()) {
            walk.write(argv[3], seed);
            return 0;
        }
    }
    fail("no walk from seed " + std::to_string(seed) + " did what its check is about in 1000 attempts");
}
