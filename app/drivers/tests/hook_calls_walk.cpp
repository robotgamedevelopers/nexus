// Drives the real HookCallLedger (app/drivers/hook_calls.h) with a seeded random walk and writes its trace as a TLA+
// module (HookCallsTraceData.tla) for models/HookCallsTrace.tla, under which TLC checks the trace is a behaviour of
// models/HookCalls.tla.
//
//   app_drivers_hook_calls_walk <seed> <steps> <out.tla> [--faulty-<fault>]
//
// The walk plays the driver (launches that begin and end, calls asked by a few request ids, some asked again), the
// session's runtime replaced whole (clear_session_context: a fresh ledger, numbered on by the manager's
// HookLaunchNumbers), and the judge (judgements in flight, the coordinator's jobs, handed back in an order the seed
// picks, some after their launch ended, a new one began or the runtime was replaced). After each step it records the
// ledger's own state; a judgement carries the launch number it was asked under and the walk's count of launches (its
// true identity, the model's ghost inc).
//
// Faults, each of which TLC must reject (the ledger's own Faults, set for the walk only): anylaunch (an answer goes to
// whichever launch runs now), keepold (a new launch keeps the old one's unanswered calls), twice (an answered call
// stays pending), resetcount (the counter starts again when the runtime is replaced, as a counter kept in the
// runtime did).

#include "hook_calls.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <random>
#include <set>
#include <sstream>
#include <string>
#include <utility>
#include <cstddef>
#include <vector>

namespace {

using namespace nexus::app::drivers;

const char* const kReqs[] = {"r1", "r2", "r3"};

std::string set_of(const std::set<std::string>& s) {
    std::string out = "{";
    bool first = true;
    for (const auto& x : s) {
        out += (first ? "" : ", ") + std::string("\"") + x + "\"";
        first = false;
    }
    return out + "}";
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 4) {
        std::fprintf(stderr, "usage: %s <seed> <steps> <out.tla> [--faulty-<fault>]\n", argv[0]);
        return 2;
    }
    const unsigned seed = static_cast<unsigned>(std::strtoul(argv[1], nullptr, 10));
    const int steps = std::atoi(argv[2]);
    HookCallLedger::Faults faults;
    bool reset_count = false;
    for (int a = 4; a < argc; ++a) {
        const std::string f = argv[a];
        if (f == "--faulty-anylaunch") faults.answer_any_launch = true;
        else if (f == "--faulty-keepold") faults.keep_old_calls = true;
        else if (f == "--faulty-twice") faults.answer_twice = true;
        else if (f == "--faulty-resetcount") reset_count = true;
        else {
            std::fprintf(stderr, "unknown argument %s\n", f.c_str());
            return 2;
        }
    }

    std::mt19937 rng(seed);
    const auto pick = [&](int n) { return static_cast<int>(rng() % static_cast<unsigned>(n)); };
    HookCallLedger ledger;
    ledger.set_faults_for_walk(faults);
    struct Job {
        std::uint64_t l;  // the launch number it was asked under
        std::uint64_t k;  // the launch it belongs to (the walk's count)
        std::string req;
    };
    std::vector<Job> jobs;  // judgements in flight
    HookLaunchNumbers numbers;
    std::uint64_t launches = 0;  // launches begun: the identity of the running one
    std::vector<std::string> records;

    const auto record = [&](const std::string& op, const std::string& req, std::uint64_t l, const std::string& last,
                            std::uint64_t k = 0) {
        std::ostringstream r;
        r << "[op |-> \"" << op << "\", req |-> \"" << req << "\", l |-> " << l << ", k |-> " << k
          << ", launch |-> " << ledger.launch()
          << ", running |-> " << (ledger.running() ? "TRUE" : "FALSE") << ", pending |-> " << set_of(ledger.pending())
          << ", answered |-> " << set_of(ledger.answered()) << ", last |-> \"" << last << "\"]";
        records.push_back(r.str());
    };

    const auto start = [&]() {
        ledger.begin_launch(numbers.next());
        ++launches;
        record("start", "", 0, "none");
    };
    const auto clear = [&]() {
        // clear_session_context: the runtime, and its ledger with it, replaced by a fresh one.
        ledger = HookCallLedger{};
        ledger.set_faults_for_walk(faults);
        if (reset_count) numbers = HookLaunchNumbers{};
        record("clear", "", 0, "none");
    };
    const auto ask = [&](const std::string& req) {
        if (ledger.receive(req)) {
            jobs.push_back(Job{ledger.launch(), launches, req});
            record("receive", req, 0, "none");
        } else {
            record("duplicate", req, 0, "none");
        }
    };
    const auto judge = [&](std::size_t at) {
        const Job j = jobs[at];
        jobs.erase(jobs.begin() + static_cast<std::ptrdiff_t>(at));
        const bool wrote = ledger.answer(j.l, j.req);
        record("judge", j.req, j.l, !wrote ? "dropped" : (j.k == launches ? "wrote" : "crossed"), j.k);
    };

    // A fixed opening plays the cases the ledger exists for, so every walk has them: a call asked, its driver gone and
    // a new one asking the same id, then the old judgement coming back (dropped: never written to the new driver), then
    // the new one's (written); and the same across a runtime replaced whole.
    start();
    ask("r1");
    ledger.end_launch();
    record("end", "", 0, "none");
    start();
    ask("r1");
    judge(0);
    judge(0);
    ask("r2");
    clear();
    start();
    ask("r2");
    judge(0);
    judge(0);

    for (int s = static_cast<int>(records.size()); s < steps; ++s) {
        const int roll = pick(21);
        if (roll < 2 || launches == 0) {
            start();
        } else if (roll < 4) {
            if (!ledger.running()) {
                start();
            } else {
                ledger.end_launch();
                record("end", "", 0, "none");
            }
        } else if (roll < 5) {
            clear();
        } else if (roll < 13 || jobs.empty()) {
            ask(kReqs[pick(3)]);
        } else {
            judge(static_cast<std::size_t>(pick(static_cast<int>(jobs.size()))));
        }
    }

    std::ofstream out(argv[3]);
    out << "------------------------- MODULE HookCallsTraceData -------------------------\n";
    out << "EXTENDS Sequences\n";
    out << "TraceReqs == {\"r1\", \"r2\", \"r3\"}\n";
    out << "TraceMaxLaunch == " << (launches == 0 ? 1 : launches) << "\n";
    out << "Trace == <<\n";
    for (std::size_t k = 0; k < records.size(); ++k) out << "    " << records[k] << (k + 1 < records.size() ? ",\n" : "\n");
    out << ">>\n";
    out << "=============================================================================\n";
    out.close();
    if (!out) {
        std::fprintf(stderr, "could not write %s\n", argv[3]);
        return 1;
    }
    std::printf("hook calls walk: seed %u, launches %llu, records %zu\n", seed,
                static_cast<unsigned long long>(launches), records.size());
    return 0;
}
