// Drives the real problem lines (src/sync/problem_lines.h: followProblem, problemFor and dropProblems, as src/view.cpp
// follows the tab showing each round and src/frame_host.cpp writes an upload's failure for its tab) with a seeded
// random walk and writes the trace as a TLA+ module (ProblemLinesTraceData.tla) for models/ProblemLinesTrace.tla, under
// which TLC checks that the trace is a behaviour of models/ProblemLines.tla.
//
//   problem_lines_walk <seed> <steps> <out.tla> [--faulty-global]
//
// The walk is a pure function of its arguments: its random numbers come from the seed (splitmix64); no clock. It plays
// everything around the code: the person selecting a tab (then the round's follow), the showing tab's round writing
// or clearing its line, something outside the round writing a problem for any tab, and a tab that does not show
// closing (then the round's drop). Each record is the state after one step: the tabs that stand, the tab showing and
// the last problem written for each tab (the world's), and the line drawn, the tab it is for and the others' problems
// (the code's).
//
// --faulty-global plays main before session isolation: one line for the window, kept across a select and written by an
// upload's failure whichever tab shows. TLC must reject it; that is the negative check that shows the binding can fail.

#include "sync/problem_lines.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <set>
#include <sstream>
#include <string>
#include <vector>

namespace {

using namespace nexus::sync;

struct Rng {
    std::uint64_t state;
    std::uint64_t next() {
        std::uint64_t z = (state += 0x9E3779B97F4A7C15ull);
        z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
        z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
        return z ^ (z >> 31);
    }
    std::size_t below(std::size_t n) { return std::size_t(next() % n); }
};

constexpr std::size_t kTabs = 3;
const char* const kTexts[] = {"", "refused", "upload failed"};

std::string quoted(const std::string& s) { return "\"" + s + "\""; }

} // namespace

int main(int argc, char** argv) {
    bool faulty = false;
    std::vector<const char*> args;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--faulty-global") == 0) faulty = true;
        else args.push_back(argv[i]);
    }
    if (args.size() != 3) {
        std::fprintf(stderr, "usage: problem_lines_walk <seed> <steps> <out.tla> [--faulty-global]\n");
        return 2;
    }
    const std::uint64_t seed = std::strtoull(args[0], nullptr, 10);
    const long steps = std::strtol(args[1], nullptr, 10);
    if (steps < 1) {
        std::fprintf(stderr, "problem_lines_walk: steps must be at least 1\n");
        return 2;
    }
    Rng rng{seed};
    std::set<std::size_t> open = {0, 1, 2};
    std::size_t showing = rng.below(kTabs);
    std::string written[kTabs];
    std::string line;
    ProblemLines lines;
    followProblem(line, lines, showing);    // the first round adopts the tab showing
    const auto follow = [&](std::size_t t) {
        if (faulty) lines.tab = t;           // main: the line stays whatever tab shows
        else followProblem(line, lines, t);
    };
    const auto writeFor = [&](std::size_t t, const std::string& x) {
        if (faulty) line = x;                // main: view->problem, whatever tab shows
        else problemFor(line, lines, t, x);
    };
    const auto fn = [&](const auto& value) {
        std::ostringstream o;
        o << "(";
        for (std::size_t t = 0; t < kTabs; ++t) o << (t ? " @@ " : "") << t << " :> " << quoted(value(t));
        o << ")";
        return o.str();
    };
    const auto record = [&] {
        std::ostringstream o;
        o << "[open |-> {";
        bool first = true;
        for (std::size_t t : open) {
            o << (first ? "" : ", ") << t;
            first = false;
        }
        o << "}, showing |-> " << showing << ", line |-> " << quoted(line) << ", ptab |-> " << lines.tab
          << ", away |-> " << fn([&](std::size_t t) {
                 const auto it = lines.away.find(t);
                 return it == lines.away.end() ? std::string() : it->second;
             })
          << ", written |-> " << fn([&](std::size_t t) { return written[t]; }) << "]";
        return o.str();
    };
    std::vector<std::string> trace{record()};
    int selects = 0, outside = 0, closes = 0, fetched = 0;
    for (long k = 0; k < steps; ++k) {
        switch (rng.below(8)) {
            case 0:
            case 1:
            case 2: {   // the person selects a tab; the round follows it
                std::vector<std::size_t> stand(open.begin(), open.end());
                const std::size_t t = stand[rng.below(stand.size())];
                fetched += t != showing && lines.away.count(t) != 0;
                showing = t;
                follow(t);
                ++selects;
                break;
            }
            case 3:
            case 4: {   // the showing tab's round writes or clears its line
                const std::string x = kTexts[rng.below(3)];
                line = x;
                written[showing] = x;
                break;
            }
            case 5:
            case 6: {   // an upload that ended writes a problem for its tab
                std::vector<std::size_t> stand(open.begin(), open.end());
                const std::size_t t = stand[rng.below(stand.size())];
                const std::string x = kTexts[rng.below(3)];
                writeFor(t, x);
                written[t] = x;
                outside += t != showing && !x.empty();
                break;
            }
            default: {  // a tab that does not show closes; the round drops its problem
                if (rng.below(6) != 0 || open.size() < 3) break;
                std::vector<std::size_t> others;
                for (std::size_t t : open)
                    if (t != showing) others.push_back(t);
                const std::size_t t = others[rng.below(others.size())];
                open.erase(t);
                written[t].clear();
                dropProblems(lines, [&](std::size_t id) { return open.count(id) != 0; });
                ++closes;
                break;
            }
        }
        trace.push_back(record());
    }
    std::ofstream out(args[2]);
    if (!out) {
        std::fprintf(stderr, "problem_lines_walk: cannot write %s\n", args[2]);
        return 2;
    }
    out << "---- MODULE ProblemLinesTraceData ----\n";
    out << "\\* Written by tests/sync/problem_lines_walk: seed " << seed << ", " << steps << " steps"
        << (faulty ? ", faulty-global" : "") << ".\n";
    out << "EXTENDS TLC\nTrace == <<\n";
    for (std::size_t i = 0; i < trace.size(); ++i) out << "  " << trace[i] << (i + 1 < trace.size() ? ",\n" : "\n");
    out << ">>\n====\n";
    std::printf("problem_lines_walk: %zu records, %d selects, %d written for a tab not showing, %d taken back on "
        "select, %d closes\n", trace.size(), selects, outside, fetched, closes);
    // A walk that never writes for a tab that does not show, or never takes one back, checks too little.
    if (outside == 0 || (!faulty && fetched == 0)) {
        std::fprintf(stderr, "problem_lines_walk: too few steps to write away and take back a problem\n");
        return 1;
    }
    return 0;
}
