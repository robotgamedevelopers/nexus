// Trace walk: drives the real driver supervisor (src/server/supervisor.h) with a seeded random walk and writes the trace
// as CompactionTraceData.tla, for TLC to check against models/Compaction.tla (models/CompactionTrace.tla): the
// compaction bubble (Glenn, 2026-12-01: "Can we have compacting as a green bubble?"; docs/compaction.md). No processes,
// no clock, no sockets: the walk plays the person, the driver and the server, keeps the time itself, and counts the
// session's transcript from the supervisor's effects, as Drivers::changes stores them.
//
//   compaction_walk <seed> <steps> <out.tla> [--faulty-noclear]
//
// The steps it records, each with the session after it (its driver runs, a turn is open, the AI's text grows, it
// compacts; the compaction entries stored, the ok ends sent, the run of compaction entries at the transcript's tail):
//   send     the person sends a prompt with no turn open: the driver starts and says hello when it is not running
//   text     the driver streams a piece of the AI's text
//   start    the driver writes a compaction's start, in a turn or between turns
//   ok       the driver writes a compaction's end, ok
//   failed   the driver writes a compaction's end, failed
//   done     the driver settles and writes the turn's done
//   exit     the driver exits
//   restart  the server stops (Supervisor::shutdown) and starts again: a new supervisor, nothing held in memory
//
// The fault, for the test that shows the check can fail:
//   --faulty-noclear  "compacting" as code that never clears it would show it: set by a start, cleared only by an end,
//                     so it stands after its turn, its driver or the server ended

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

#include "driver/protocol.h"
#include "fake_mosh.h"
#include "server/supervisor.h"

namespace {

using namespace nexus;
using namespace nexus::server;
using namespace nexus::driver;

constexpr std::size_t kStarts = 60;
constexpr std::size_t kEnds = 60;
constexpr std::size_t kTurns = 40;
constexpr std::size_t kExits = 8;
constexpr std::size_t kRestarts = 8;

[[noreturn]] void fail(const std::string& why) {
    std::fprintf(stderr, "compaction_walk: %s\n", why.c_str());
    std::exit(1);
}

Config config() {
    Config c;
    c.name = "ada";
    c.command = {"drv"};
    c.cwd = "/w";
    c.configured = "the walk";
    c.limited = false;
    c.maxEntryBytes = 32 * 1024;
    c.maxFailedStarts = 1000;      // the walk's exits never hold the driver's starts
    return c;
}

class Walk {
public:
    Walk(std::uint64_t seed, bool noclear) : rng_{seed}, noclear_(noclear) { boot(); }

    void run(std::size_t steps) {
        for (std::size_t i = 0; i < steps; ++i) {
            const auto ops = enabled();
            if (ops.empty()) break;
            step(ops[rng_.below(ops.size())]);
        }
    }

    // The walk did what its check is about: a compaction cleared by the end of its turn, and one by the end of its
    // driver or its server, and two ok ends in a row.
    bool fired() const { return clearedByDone_ && clearedByEnd_ && twoInARow_; }

    void write(const std::string& path, std::uint64_t seed) const {
        std::ofstream out(path);
        out << "---- MODULE CompactionTraceData ----\n"
            << "\\* Written by tests/server/compaction_walk.cpp, seed " << seed << (noclear_ ? ", --faulty-noclear" : "")
            << ".\nEXTENDS Naturals, Sequences\nTraceStarts == " << kStarts << "\nTraceEnds == " << kEnds
            << "\nTraceTurns == " << kTurns << "\nTraceExits == " << kExits << "\nTraceRestarts == " << kRestarts
            << "\nTrace == <<\n";
        for (std::size_t i = 0; i < trace_.size(); ++i) out << trace_[i] << (i + 1 < trace_.size() ? ",\n" : "\n");
        out << ">>\n====\n";
        if (!out) fail("cannot write " + path);
    }

private:
    void boot() {
        Output first;
        sup_.emplace(config(), sync::DriverState{}, now_, &first);
        take(first);
    }

    bool alive() const { return sup_->phase() != Phase::None; }

    std::vector<const char*> enabled() const {
        std::vector<const char*> ops;
        const Phase p = sup_->phase();
        const bool working = p == Phase::Working;
        const bool talking = p == Phase::Idle || working;
        if (!working && sup_->state().openTurn == 0 && turns_ < kTurns) ops.push_back("send");
        if (working) ops.insert(ops.end(), {"text", "text", "done"});
        if (talking && starts_ < kStarts) ops.insert(ops.end(), {"start", "start"});
        if (talking && ends_ < kEnds) ops.insert(ops.end(), {"ok", "ok", "failed"});
        if (talking && exits_ < kExits) ops.push_back("exit");
        if (!working && restarts_ < kRestarts) ops.push_back("restart");
        return ops;
    }

    // An output's effects into the transcript, counted as Drivers::changes stores them: a compaction's entry adds to
    // the run at the tail, and any other entry ends it.
    void take(const Output& o) {
        for (const Effect& e : o.effects) {
            if (e.what == Effect::What::Compacted) {
                ++entries_;
                ++run_;
            } else {
                run_ = 0;
            }
        }
    }

    void step(const std::string& op) {
        ++now_;
        Supervisor& s = *sup_;
        const std::uint64_t turn = s.state().openTurn;
        const bool wasCompacting = s.compacting();
        if (op == "send") {
            ++turns_;
            take(s.prompt("p" + std::to_string(turns_), now_));
            if (s.phase() == Phase::Starting) take(s.message(Hello{1, "h", {"steer", "settled"}}, now_));
            if (s.phase() != Phase::Working) fail("a prompt with no turn open did not open one");
        } else if (op == "text") {
            take(s.message(Text{turn, "a"}, now_));
        } else if (op == "start") {
            ++starts_;
            take(s.message(Compaction{true, true}, now_));
            shadow_ = true;
        } else if (op == "ok" || op == "failed") {
            ++ends_;
            const bool ok = op == "ok";
            const std::size_t before = run_;
            take(s.message(Compaction{false, ok}, now_));
            if (ok) {
                ++oks_;
                twoInARow_ = twoInARow_ || before > 0;
            }
            shadow_ = false;
        } else if (op == "done") {
            take(s.message(Settled{turn, false}, now_));
            take(s.message(Done{turn, Outcome::Ok, std::nullopt, std::nullopt}, now_));
            if (s.state().openTurn != 0 || s.phase() != Phase::Idle) fail("the turn's done left a turn open");
            clearedByDone_ = clearedByDone_ || wasCompacting;
        } else if (op == "exit") {
            ++exits_;
            take(s.exited("exited with status 1", now_));
            if (alive()) fail("the driver's exit left it running");
            clearedByEnd_ = clearedByEnd_ || wasCompacting;
        } else if (op == "restart") {
            ++restarts_;
            take(s.shutdown(now_));
            boot();
            clearedByEnd_ = clearedByEnd_ || wasCompacting;
        }
        record(op);
    }

    void record(const std::string& op) {
        const Supervisor& s = *sup_;
        const bool compacting = noclear_ ? shadow_ : s.compacting();
        std::ostringstream r;
        r << "[op |-> \"" << op << "\", alive |-> " << (alive() ? "TRUE" : "FALSE") << ", turn |-> "
          << (s.state().openTurn != 0 ? "TRUE" : "FALSE") << ", gathering |-> " << (s.gathering() ? "TRUE" : "FALSE")
          << ", open |-> " << (compacting ? 1 : 0) << ", entries |-> " << entries_ << ", oks |-> " << oks_
          << ", run |-> " << run_ << "]";
        trace_.push_back(r.str());
    }

    test::Rng rng_;
    bool noclear_;
    Millis now_ = 1000;
    std::optional<Supervisor> sup_;
    std::size_t starts_ = 0, ends_ = 0, turns_ = 0, exits_ = 0, restarts_ = 0;
    std::size_t entries_ = 0, oks_ = 0, run_ = 0;
    bool shadow_ = false;
    bool clearedByDone_ = false, clearedByEnd_ = false, twoInARow_ = false;
    std::vector<std::string> trace_;
};

} // namespace

int main(int argc, char** argv) {
    const bool noclear = argc == 5 && std::strcmp(argv[4], "--faulty-noclear") == 0;
    if (argc < 4 || argc > 5 || (argc == 5 && !noclear)) {
        std::fprintf(stderr, "usage: compaction_walk <seed> <steps> <out.tla> [--faulty-noclear]\n");
        return 2;
    }
    const std::uint64_t seed = std::strtoull(argv[1], nullptr, 10);
    const std::size_t steps = std::strtoull(argv[2], nullptr, 10);
    // A walk that never cleared a compaction by its turn's end and by its driver's or server's, or never stored two in a
    // row, would pass for the wrong reason: try the seed's next attempts until one does.
    for (std::uint64_t attempt = 0; attempt < 1000; ++attempt) {
        Walk walk(seed * 1000 + attempt, noclear);
        walk.run(steps);
        if (walk.fired()) {
            walk.write(argv[3], seed);
            return 0;
        }
    }
    std::fprintf(stderr, "compaction_walk: no walk from seed %llu cleared a compaction both ways and stored two in a "
                 "row in 1000 attempts\n", static_cast<unsigned long long>(seed));
    return 1;
}
