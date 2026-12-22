// Drives the real HookCallLedger (app/drivers/hook_calls.h) with a seeded random walk and writes its trace as a TLA+
// module (HookCallsTraceData.tla) for models/HookCallsTrace.tla, under which TLC checks the trace is a behaviour of
// models/HookCalls.tla.
//
//   app_drivers_hook_calls_walk <seed> <steps> <out.tla> [--faulty-<fault>]
//
// The walk plays the driver (launches that begin and end, calls asked by a few request ids, some asked again) and the
// judge (judgements in flight, the coordinator's jobs, handed back in an order the seed picks, some after their launch
// ended or a new one began). After each step it records the ledger's own state.
//
// Faults, each of which TLC must reject (the ledger's own Faults, set for the walk only): anylaunch (an answer goes to
// whichever launch runs now), keepold (a new launch keeps the old one's unanswered calls), twice (an answered call
// stays pending).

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
    for (int a = 4; a < argc; ++a) {
        const std::string f = argv[a];
        if (f == "--faulty-anylaunch") faults.answer_any_launch = true;
        else if (f == "--faulty-keepold") faults.keep_old_calls = true;
        else if (f == "--faulty-twice") faults.answer_twice = true;
        else {
            std::fprintf(stderr, "unknown argument %s\n", f.c_str());
            return 2;
        }
    }

    std::mt19937 rng(seed);
    const auto pick = [&](int n) { return static_cast<int>(rng() % static_cast<unsigned>(n)); };
    HookCallLedger ledger;
    ledger.set_faults_for_walk(faults);
    std::vector<std::pair<std::uint64_t, std::string>> jobs;  // judgements in flight: (launch, request id)
    std::uint64_t launches = 0;
    std::vector<std::string> records;

    const auto record = [&](const std::string& op, const std::string& req, std::uint64_t l, const std::string& last) {
        std::ostringstream r;
        r << "[op |-> \"" << op << "\", req |-> \"" << req << "\", l |-> " << l << ", launch |-> " << ledger.launch()
          << ", running |-> " << (ledger.running() ? "TRUE" : "FALSE") << ", pending |-> " << set_of(ledger.pending())
          << ", answered |-> " << set_of(ledger.answered()) << ", last |-> \"" << last << "\"]";
        records.push_back(r.str());
    };

    // A fixed opening plays the case the ledger exists for, so every walk has it: a call asked, its driver gone and a
    // new one asking the same id, then the old judgement coming back (dropped: never written to the new driver), then
    // the new one's (written).
    ledger.begin_launch(++launches);
    record("start", "", 0, "none");
    (void)ledger.receive("r1");
    jobs.emplace_back(ledger.launch(), "r1");
    record("receive", "r1", 0, "none");
    ledger.end_launch();
    record("end", "", 0, "none");
    ledger.begin_launch(++launches);
    record("start", "", 0, "none");
    (void)ledger.receive("r1");
    jobs.emplace_back(ledger.launch(), "r1");
    record("receive", "r1", 0, "none");
    for (int k = 0; k < 2; ++k) {
        const auto [l, req] = jobs.front();
        jobs.erase(jobs.begin());
        const bool wrote = ledger.answer(l, req);
        record("judge", req, l, !wrote ? "dropped" : (l == ledger.launch() ? "wrote" : "crossed"));
    }

    for (int s = static_cast<int>(records.size()); s < steps; ++s) {
        const int roll = pick(20);
        if (roll < 2 || launches == 0) {
            ledger.begin_launch(++launches);
            record("start", "", 0, "none");
        } else if (roll < 4) {
            if (!ledger.running()) {
                ledger.begin_launch(++launches);
                record("start", "", 0, "none");
            } else {
                ledger.end_launch();
                record("end", "", 0, "none");
            }
        } else if (roll < 12 || jobs.empty()) {
            const std::string req = kReqs[pick(3)];
            const std::uint64_t at = ledger.launch();
            if (ledger.receive(req)) {
                jobs.emplace_back(at, req);
                record("receive", req, 0, "none");
            } else {
                record("duplicate", req, 0, "none");
            }
        } else {
            const auto it = jobs.begin() + pick(static_cast<int>(jobs.size()));
            const auto [l, req] = *it;
            jobs.erase(it);
            const bool wrote = ledger.answer(l, req);
            record("judge", req, l, !wrote ? "dropped" : (l == ledger.launch() ? "wrote" : "crossed"));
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
