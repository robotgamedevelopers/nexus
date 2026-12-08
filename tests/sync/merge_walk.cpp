// Trace walk: drives the real merge state machine (src/sync/merge.h Run) with a seeded random walk and writes the trace
// as MergeTraceData.tla, for TLC to check against models/Merge.tla (models/MergeTrace.tla): /merge (docs/merge.md). No
// store, no clock: the walk plays the sessions (whose turns end and begin again), the hub (which ticks the machine and
// asks it which session is busy), the summary pass (which answers or fails) and the server (which restarts).
//
//   merge_walk <seed> <steps> <out.tla> [--faulty-killbusy]
//
// The steps it records, each with the machine after it (its phase, the sessions busy and archived, the passes started,
// whether the merged session was opened):
//   start    the person types /merge, or /close all (Run with fresh): the machine is made
//   end      a busy session's live turn ends
//   begin    a session not archived begins a turn again (a queued prompt taken)
//   tick     the hub's pass: Run::tick, asked which sessions are busy
//   opened   the summary pass answered: Run::summarized(true)
//   fail     the merge failed: Run::fail, or Run::summarized(false)
//   restart  the server stopped and started again: Run::restarted
//
// The fault, for the test that shows the check can fail:
//   --faulty-killbusy  the hub as code that ignores busy sessions would ask: every session reads idle, so a tick
//                      archives one whose turn still runs

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include "sync/merge.h"

namespace {

using namespace nexus::sync;

constexpr std::size_t kSessions = 3;
constexpr std::size_t kBegins = 6;
constexpr std::size_t kRestarts = 2;

[[noreturn]] void fail(const std::string& why) {
    std::fprintf(stderr, "merge_walk: %s\n", why.c_str());
    std::exit(1);
}

struct Rng {
    std::uint64_t s;
    std::uint64_t next() {
        s ^= s << 13;
        s ^= s >> 7;
        s ^= s << 17;
        return s;
    }
    std::size_t below(std::size_t n) { return static_cast<std::size_t>(next() % n); }
};

std::string set(const std::set<SessionId>& ids) {
    std::string out = "{";
    for (auto it = ids.begin(); it != ids.end(); ++it) out += (it == ids.begin() ? "" : ", ") + std::to_string(*it);
    return out + "}";
}

class Walk {
public:
    Walk(std::uint64_t seed, bool killbusy) : rng_{seed * 2654435761u + 1}, killbusy_(killbusy) {
        for (SessionId s = 1; s <= kSessions; ++s)
            if (rng_.below(2)) busy_.insert(s);
        busy0_ = busy_;
        fresh_ = rng_.below(3) == 0;      // a /close all a third of the time
    }

    void run(std::size_t steps) {
        for (std::size_t i = 0; i < steps; ++i) {
            const auto ops = enabled();
            if (ops.empty()) break;
            step(ops[rng_.below(ops.size())]);
        }
    }

    std::string module(const std::string& name) const {
        std::ostringstream out;
        out << "---- MODULE " << name << " ----\n";
        out << "\\* Written by tests/sync/merge_walk.cpp.\n";
        out << "TraceN == " << kSessions << "\nTraceBegins == " << kBegins << "\nTraceRestarts == " << kRestarts << "\n";
        out << "TraceBusy == " << set(busy0_) << "\n";
        out << "TraceFresh == " << (fresh_ ? "TRUE" : "FALSE") << "\n";
        out << "Trace == <<\n";
        for (std::size_t i = 0; i < records_.size(); ++i) out << "  " << records_[i] << (i + 1 < records_.size() ? ",\n" : "\n");
        out << ">>\n====\n";
        return out.str();
    }

    std::size_t length() const { return records_.size(); }

private:
    struct Op {
        std::string name;
        SessionId s = 0;
    };

    std::vector<Op> enabled() const {
        std::vector<Op> ops;
        if (!run_) return {{"start"}};
        const merge::Phase p = run_->phase();
        if (p == merge::Phase::Done || p == merge::Phase::Failed) return ops;
        for (SessionId s = 1; s <= kSessions; ++s) {
            if (busy_.contains(s)) ops.push_back({"end", s});
            else if (!run_->isArchived(s) && begins_ < kBegins) ops.push_back({"begin", s});
        }
        if (p == merge::Phase::Waiting) {
            ops.push_back({"tick"});
            ops.push_back({"tick"});
        }
        if (p == merge::Phase::Compacting) {
            ops.push_back({"opened"});
            ops.push_back({"failpass"});
        }
        if (rng_.s % 7 == 0) ops.push_back({"fail"});
        if (restarts_ < kRestarts) ops.push_back({"restart"});
        return ops;
    }

    void step(const Op& op) {
        std::string name = op.name;
        if (op.name == "start") {
            std::vector<SessionId> sources;
            for (SessionId s = 1; s <= kSessions; ++s) sources.push_back(s);
            run_.emplace(sources, fresh_);
        } else if (op.name == "end") {
            busy_.erase(op.s);
        } else if (op.name == "begin") {
            busy_.insert(op.s);
            ++begins_;
        } else if (op.name == "tick") {
            const auto effects = run_->tick([&](SessionId s) { return !killbusy_ && busy_.contains(s); });
            for (SessionId s : effects.archive)
                if (!run_->isArchived(s)) fail("tick archived a session Run does not hold archived");
        } else if (op.name == "opened") {
            if (!run_->summarized(true).open) fail("an answered pass did not open the merged session");
        } else if (op.name == "failpass") {
            (void)run_->summarized(false);
            name = "fail";
        } else if (op.name == "fail") {
            (void)run_->fail();
        } else if (op.name == "restart") {
            run_->restarted();
            ++restarts_;
        }
        std::ostringstream r;
        r << "[op |-> \"" << name << "\", s |-> " << op.s << ", phase |-> \"" << merge::phaseName(run_->phase())
          << "\", busy |-> " << set(busy_) << ", archived |-> " << set(run_->archived()) << ", passes |-> "
          << run_->passes() << ", opened |-> " << (run_->phase() == merge::Phase::Done ? "TRUE" : "FALSE") << "]";
        records_.push_back(r.str());
    }

    mutable Rng rng_;
    bool killbusy_;
    bool fresh_ = false;
    std::optional<merge::Run> run_;
    std::set<SessionId> busy_, busy0_;
    std::size_t begins_ = 0, restarts_ = 0;
    std::vector<std::string> records_;
};

} // namespace

int main(int argc, char** argv) {
    if (argc < 4) fail("usage: merge_walk <seed> <steps> <out.tla> [--faulty-killbusy]");
    const std::uint64_t seed = std::strtoull(argv[1], nullptr, 10);
    const std::size_t steps = std::strtoull(argv[2], nullptr, 10);
    const std::string out = argv[3];
    const bool killbusy = argc > 4 && std::strcmp(argv[4], "--faulty-killbusy") == 0;
    if (argc > 4 && !killbusy) fail(std::string("unknown option ") + argv[4]);
    Walk walk(seed, killbusy);
    walk.run(steps);
    std::string name = out.substr(out.find_last_of('/') + 1);
    if (name.size() > 4 && name.ends_with(".tla")) name.resize(name.size() - 4);
    std::ofstream file(out);
    file << walk.module(name);
    if (!file) fail("could not write " + out);
    std::printf("merge_walk: %zu steps to %s\n", walk.length(), out.c_str());
    return 0;
}
