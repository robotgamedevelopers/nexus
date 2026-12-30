// v2's friend notes bound to v1's model: a seeded walk of the real BusEngine, DriverSessionManager, EngineBusWakeSink and
// FriendFacts, put together as the engine puts them (friends_rig.h), written as FriendPushTraceData.tla for TLC to check
// against models/FriendPush.tla through models/FriendPushTrace.tla: the very model and trace module that bind v1's
// notes (tests/model/friend_push_walk.cpp, whose steps these are).
//
//   app_friend_push_walk <seed> <steps> <out.tla> [--faulty-midturn | --faulty-pips | --faulty-early |
//                                                  --faulty-unfiltered | --faulty-stopunheld]
//
// AIs a and b (ada, bo) are there at the start; c (cy) is added during the walk. Ticks are half of kCoalesceMs. The
// steps recorded, each with what the bus holds after it: give (the notes left an AI, on the turn it opened or in one of
// their own), open, close, kids, stop, prompt (the end of a stop), add, mask (nexus_bus_status notify), tick. A steer
// into a running turn, and a prompt or a note's own turn whose driver refuses it, are no step: a note given then is one the
// model refuses. The person's prompt waits then, and its turn opens as any does; the note stays with the bus.
#include "friends_rig.h"
#include "walk.h"

#include <set>
#include <sstream>

namespace {

using namespace nexus::app;
using bus::NoteKind;

constexpr std::uint64_t kTick = bus::kCoalesceMs / 2;
const std::vector<std::string> kAIs{"ada", "bo", "cy"};
const std::vector<NoteKind> kMask{NoteKind::Working, NoteKind::TurnEnded, NoteKind::Stopped, NoteKind::AiAdded};

std::string label(const std::string& ai) { return ai.substr(0, 1); }
std::string quoted(const std::string& s) { return "\"" + s + "\""; }

struct Ai {
    bool working = false;
    unsigned kids = 0;
    bool stopped = false;
    bus::KindsOff off = 0;
};

using Held = std::map<std::string, bus::FriendNotes::Held>;
using Joined = std::map<std::string, std::vector<bus::FriendEvent>>;

class Walk {
public:
    Walk(std::uint32_t seed, std::string fault) : random_(seed), fault_(std::move(fault)) {
        for (const auto& ai : kAIs) ais_[ai];
        rig_.add("ada");
        rig_.add("bo");
        rig_.observe();  // the first reading: it tells nothing
    }

    // Until `steps` steps the model knows were recorded: what the walk picks may be none.
    void run(int steps) {
        while (trace_.size() <= static_cast<std::size_t>(steps)) step();
    }

    bool fired() const {
        if (fault_.empty()) {
            return held_given_ && joined_given_ && masked_ && pips_in_turn_ && steers_ && refused_ && stops_ && prompts_ &&
                   stopped_ends_;
        }
        if (fault_ == "stopunheld") return stopped_ends_ != 0;
        return broke_;
    }

    bool write(const std::string& path) const {
        const std::string definitions =
            "TraceAIs == {\"a\", \"b\", \"c\"}\nTraceStarting == {\"a\", \"b\"}\n"
            "TraceMaskKinds == {\"working\", \"turn-ended\", \"stopped\", \"ai-added\"}\n"
            "TraceWindow == " + std::to_string(bus::kCoalesceMs / kTick) + "\nTraceMaxClock == " + std::to_string(tick_) +
            "\nTraceMaxHeld == " + std::to_string(bus::kMaxHeldNotes) + "\nLOCAL INSTANCE TLC";
        return walk::write(path, "FriendPushTraceData", trace_, definitions);
    }

private:
    const Held& held() const { return rig_.mail->friend_notes_for_test().held(); }
    const Joined& joined() const { return rig_.mail->friend_notes_for_test().joined(); }

    // --faulty-early: the bus reads a clock a window ahead while it gives.
    template <typename Fn>
    void giving(Fn&& fn) {
        const Held held_before = held();
        const Joined joined_before = joined();
        const auto now = rig_.clock.now_ms();
        if (fault_ == "early") rig_.clock.set(now + bus::kCoalesceMs);
        fn();
        rig_.clock.set(now);
        gives(held_before, joined_before);
    }

    // The notes that left each AI since `h` and `j` were read, each its own step.
    void gives(Held h, Joined j) {
        for (const auto& ai : kAIs) {
            const auto was_held = h.find(ai);
            const auto was_joined = j.find(ai);
            const bool held_left = was_held != h.end() && held().count(ai) == 0;
            const bool joined_left = was_joined != j.end() && joined().count(ai) == 0;
            if (!held_left && !joined_left) continue;
            if (ais_.at(ai).working) broke_ = broke_ || fault_ == "midturn";
            if (held_left) {
                ++held_given_;
                if (rig_.clock.now_ms() < was_held->second.first + bus::kCoalesceMs) broke_ = broke_ || fault_ == "early";
                h.erase(was_held);
            }
            if (joined_left) {
                ++joined_given_;
                j.erase(was_joined);
            }
            record("give", ai, 0, h, j);
        }
    }

    std::string pick() {
        std::vector<std::string> present;
        for (const auto& [ai, id] : rig_.sid) present.push_back(ai);
        return present[random_.below(static_cast<unsigned>(present.size()))];
    }

    // Its turn opened (by a prompt, or a note's own): what friends read of it changes.
    void opened(const std::string& ai) {
        ais_.at(ai).working = true;
        rig_.observe();
        record("open", ai);
    }

    void prompt(const std::string& ai) {
        Ai& a = ais_.at(ai);
        if (a.stopped && (a.working || a.kids != 0)) return;  // the model prompts a stopped AI once its work is done
        if (a.stopped) {
            if (fault_ != "stopunheld" && !rig_.mail->prompted_by_person(ai).ok) friends_rig::rig_fail("prompted " + ai);
            a.stopped = false;
            rig_.observe();
            ++prompts_;
            record("prompt", ai);
        }
        if (a.working) {
            ++steers_;
            giving([&] {
                (void)rig_.sessions->steer_open_turn(rig_.id(ai), "steer", /*person=*/true);
                if (fault_ == "midturn") (void)rig_.mail->take_ready_friend_notes(ai);
            });
            return;
        }
        if (random_.below(4) == 0) {
            // Its driver takes nothing: the turn does not open, and what would have ridden on it stays. The person's words are
            // kept in the queue, and open the turn once the driver takes them; the notes ride on it then.
            giving([&] {
                rig_.log(ai).refuse_writes = true;
                if (const auto st = rig_.person(ai, "go"); !st.is_ok()) friends_rig::rig_fail("a refused prompt was not kept for " + ai + ": " + st.message());
                rig_.log(ai).refuse_writes = false;
            });
            if (held().count(ai) != 0 || joined().count(ai) != 0) ++refused_;
            if (rig_.snap(ai).open_turn != 0) friends_rig::rig_fail("a refused write left a turn of " + ai);
            if (rig_.snap(ai).queue.size() != 1) friends_rig::rig_fail("a refused prompt does not wait once for " + ai);
            // Not observed in between: a prompt of the person's that waits shows as work already, as v1's does, and the model has
            // one step for that and the turn.
            giving([&] { rig_.poll(ai); });
            if (rig_.snap(ai).open_turn == 0 || !rig_.snap(ai).queue.empty()) friends_rig::rig_fail("a kept prompt opened no turn of " + ai);
            opened(ai);
            return;
        }
        giving([&] {
            if (const auto st = rig_.person(ai, "go"); !st.is_ok()) friends_rig::rig_fail("prompt " + ai + ": " + st.message());
        });
        opened(ai);
    }

    void close(const std::string& ai) {
        Ai& a = ais_.at(ai);
        if (!a.working) return;
        if (a.stopped && a.kids == 0) ++stopped_ends_;
        rig_.done(ai);
        if (rig_.snap(ai).open_turn != 0) friends_rig::rig_fail("the turn of " + ai + " did not end");
        a.working = false;
        rig_.observe();
        record("close", ai);
    }

    // No driver takes a line: news nobody asked for opens no turn, waits in no queue and stays with the bus.
    void refuse_news() {
        const auto refuse = [&](bool on) {
            for (const auto& [ai, id] : rig_.sid) rig_.log(ai).refuse_writes = on;
        };
        const std::size_t before = events();
        refuse(true);
        std::string woken;
        giving([&] { woken = rig_.wake_one(); });
        refuse(false);
        if (!woken.empty() || events() != before) friends_rig::rig_fail("refused news was given to " + woken);
        for (const auto& [ai, id] : rig_.sid) {
            const auto& s = rig_.snap(ai);
            if (!s.queue.empty() || (s.open_turn != 0) != ais_.at(ai).working) friends_rig::rig_fail("refused news was kept for " + ai);
        }
    }

    void step() {
        switch (random_.below(9)) {
            case 0:
            case 1: prompt(pick()); return;
            case 2: close(pick()); return;
            case 3: {
                const auto ai = pick();
                Ai& a = ais_.at(ai);
                a.kids = a.kids == 0 ? 1 : 0;
                if (a.working) ++pips_in_turn_;
                if (!a.working && a.kids == 0 && a.stopped) ++stopped_ends_;
                const std::size_t before = events();
                drivers::proto::ChildAgents children;
                children.count = a.kids;
                rig_.says(ai, children);
                if (fault_ == "pips" && a.working && a.kids != 0 && !a.stopped) {
                    // The activity flickers to idle as the child starts.
                    rig_.facts->session_seen(rig_.snap(ai), rig_.sid.at(ai), true, drivers::SessionActivity::Idle,
                                             rig_.clock.now_ms());
                    rig_.mail->update_friends(rig_.facts->read(rig_.clock.now_ms()));
                }
                rig_.observe();
                if (a.working && events() != before) broke_ = broke_ || fault_ == "pips";
                record("kids", ai, a.kids);
                return;
            }
            case 4:
                if (random_.below(4) != 0 || rig_.sid.count("cy") != 0) return;
                rig_.add("cy");
                rig_.observe();
                record("add", "cy");
                return;
            case 5: {
                if (random_.below(3) != 0) return;
                const auto ai = pick();
                bus::KindsOff off = 0;
                std::string on_names, off_names;
                for (const auto kind : kMask) {
                    std::string& names = random_.below(4) == 0 ? off_names : on_names;
                    if (&names == &off_names) off |= bus::bit(kind);
                    names += (names.empty() ? "" : ",") + std::string(bus::kind_name(kind));
                }
                if (off == ais_.at(ai).off) return;
                ais_.at(ai).off = off;
                if (fault_ != "unfiltered") {
                    if (!on_names.empty()) (void)rig_.mail->notify(ai, &on_names, nullptr);
                    if (!off_names.empty()) (void)rig_.mail->notify(ai, nullptr, &off_names);
                    if (rig_.mail->notify_off(ai) != off) friends_rig::rig_fail("notify was not kept");
                }
                for (const auto& [to, h] : held()) {
                    for (const auto& e : h.events) {
                        if ((ais_.at(to).off & bus::bit(e.kind)) != 0) broke_ = broke_ || fault_ == "unfiltered";
                    }
                }
                ++masked_;
                record("mask", ai);
                return;
            }
            case 6:
                rig_.clock.advance(kTick);
                ++tick_;
                record("tick", "ada");
                return;
            case 7: {
                if (random_.below(4) == 0) refuse_news();
                std::string woken;
                giving([&] { woken = rig_.wake_one(); });
                if (!woken.empty()) opened(woken);
                return;
            }
            default: {
                const auto ai = pick();
                Ai& a = ais_.at(ai);
                if (a.stopped) return;
                if (fault_ != "stopunheld" && !rig_.mail->stop_by_person(ai).ok) friends_rig::rig_fail("stop " + ai);
                a.stopped = true;
                rig_.observe();
                ++stops_;
                record("stop", ai);
                return;
            }
        }
    }

    std::size_t events() const {
        std::size_t n = 0;
        for (const auto& [ai, h] : held()) n += h.events.size() + h.dropped;
        return n;
    }

    static std::string kinds(bus::KindsOff off) {
        std::string out = "{";
        for (const auto kind : kMask) {
            if ((off & bus::bit(kind)) != 0) out += (out.size() > 1 ? ", " : "") + quoted(bus::kind_name(kind));
        }
        return out + "}";
    }

    template <typename F>
    static std::string by_ai(F f) {
        std::string out = "(";
        for (std::size_t i = 0; i < kAIs.size(); ++i) out += (i ? " @@ " : "") + quoted(label(kAIs[i])) + " :> " + f(kAIs[i]);
        return out + ")";
    }

    void record(const std::string& op, const std::string& ai, unsigned n = 0) { record(op, ai, n, held(), joined()); }
    void record(const std::string& op, const std::string& ai, unsigned n, const Held& h, const Joined& j) {
        std::string present = "{";
        for (const auto& [name, id] : rig_.sid) present += (present.size() > 1 ? ", " : "") + quoted(label(name));
        std::ostringstream r;
        r << "[op |-> " << quoted(op) << ", a |-> " << quoted(label(ai)) << ", n |-> " << n << ", K |-> "
          << kinds(ais_.at(ai).off) << ", present |-> " << present << "}, st |-> "
          << by_ai([&](const auto& x) { return quoted(ais_.at(x).working ? "working" : "idle"); }) << ", kids |-> "
          << by_ai([&](const auto& x) { return std::to_string(ais_.at(x).kids); }) << ", stopped |-> "
          << by_ai([&](const auto& x) { return walk::boolean(ais_.at(x).stopped); }) << ", down |-> "
          << by_ai([](const auto&) { return std::string("FALSE"); }) << ", off |-> "
          << by_ai([&](const auto& x) { return kinds(ais_.at(x).off); }) << ", held |-> " << by_ai([&](const auto& x) {
                 std::string s = "<<";
                 if (const auto it = h.find(x); it != h.end()) {
                     for (const auto& e : it->second.events) {
                         s += (s.size() > 2 ? ", " : "") + std::string("[k |-> ") + quoted(bus::kind_name(e.kind)) +
                              ", a |-> " + quoted(label(e.about)) + "]";
                     }
                 }
                 return s + ">>";
             })
          << ", first |-> " << by_ai([&](const auto& x) {
                 const auto it = h.find(x);
                 return std::to_string(it == h.end() ? 0 : (it->second.first - friends_rig::Rig::kStart) / kTick);
             })
          << ", joined |-> " << by_ai([&](const auto& x) {
                 std::string s = "<<";
                 if (const auto it = j.find(x); it != j.end()) {
                     for (const auto& e : it->second) s += (s.size() > 2 ? ", " : "") + quoted(label(e.about));
                 }
                 return s + ">>";
             })
          << ", clock |-> " << tick_ << "]";
        trace_.push_back(r.str());
    }

    walk::Random random_;
    std::string fault_;
    friends_rig::Rig rig_;
    std::map<std::string, Ai> ais_;
    std::uint64_t tick_ = 0;
    std::size_t held_given_ = 0, joined_given_ = 0, masked_ = 0, pips_in_turn_ = 0, steers_ = 0, refused_ = 0, stops_ = 0,
                prompts_ = 0, stopped_ends_ = 0;
    bool broke_ = false;
    std::vector<std::string> trace_;
};

}  // namespace

int main(int argc, char** argv) {
    walk::Args args;
    if (!walk::parse(argc, argv, args)) return 2;
    static const std::set<std::string> faults{"", "midturn", "pips", "early", "unfiltered", "stopunheld"};
    if (faults.count(args.faulty) == 0) {
        std::fprintf(stderr, "unknown fault %s\n", args.faulty.c_str());
        return 2;
    }
    // A walk that never did what its check is about would pass for the wrong reason: the seed's next attempts are tried.
    for (std::uint32_t attempt = 0; attempt < 200; ++attempt) {
        Walk walk(args.seed * 1000 + attempt, args.faulty);
        walk.run(args.steps);
        if (walk.fired()) return walk.write(args.out) ? 0 : 2;
    }
    std::fprintf(stderr, "no walk from seed %u did what its check is about in 200 attempts\n", args.seed);
    return 1;
}
