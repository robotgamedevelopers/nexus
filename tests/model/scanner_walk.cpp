// Draws the working scanner's sweep (src/scanner_glow.h nexus::ScannerExtent and ScannerSweep::head) frame by frame at
// 60 Hz as src/view.cpp does, agents coming and going at frames drawn from a seeded random walk, and writes the trace as
// a TLA+ module (ScannerExtentTraceData.tla) for models/ScannerExtentTrace.tla, under which TLC checks that the trace is
// a behaviour of models/ScannerExtent.tla.
//
//   scanner_walk <seed> <steps> <out.tla> [--faulty-span]
//
// Each frame the count of lamps is entered in the extent and the head and the extent are read (a tick); an agent that
// starts or ends is entered at the frame it is seen, and the head and extent read again (a change). The extent and the
// head are written in hundredths of a lamp, rounded. Odd seeds sweep with a rest at each end of the cycle, even seeds
// with none: the model holds either way. No clock: a frame's time is its number over 60.
//
// --faulty-span walks the range held for the whole cycle, the count at the cycle's start (the window before
// 2026-11-30, which turned one lamp short of a lamp added mid-sweep). TLC must reject its traces.

#include "scanner_glow.h"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

namespace {

struct Rng {
    std::uint64_t state;
    std::uint64_t next() {
        std::uint64_t z = (state += 0x9E3779B97F4A7C15ull);
        z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
        z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
        return z ^ (z >> 31);
    }
    std::uint64_t below(std::uint64_t n) { return next() % n; }
};

constexpr unsigned kMaxLamps = 5;   // ScannerExtentTrace.cfg MaxLamps
constexpr int kCycle = 90;          // frames: scanner_seconds 1.5 at 60 Hz
constexpr double kKeep = 0.7 * 6.2344 + 1.0 / 60;   // the afterglow's reach, as view.cpp keeps it

long units(double lamps) { return std::lround(lamps * 100); }

}  // namespace

int main(int argc, char** argv) {
    if (argc < 4) {
        std::fprintf(stderr, "usage: scanner_walk <seed> <steps> <out.tla> [--faulty-span]\n");
        return 2;
    }
    char* end = nullptr;
    const auto seed = std::strtoull(argv[1], &end, 10);
    if (*end != 0) return 2;
    const auto steps = std::strtoull(argv[2], &end, 10);
    if (*end != 0 || steps == 0) return 2;
    bool faulty = false;
    for (int i = 4; i < argc; ++i) {
        if (std::strcmp(argv[i], "--faulty-span") == 0) faulty = true;
        else {
            std::fprintf(stderr, "scanner_walk: unknown argument %s\n", argv[i]);
            return 2;
        }
    }
    Rng rng{seed};
    const nexus::MotionCurve curve = seed % 2 ? nexus::MotionCurve{{0, 0}, {0.08, 0}, {0.5, 1}, {0.58, 1}, {1, 0}}
                                              : nexus::MotionCurve{{0, 0}, {0.5, 1}, {1, 0}};
    unsigned count = 1 + unsigned(rng.below(kMaxLamps));
    unsigned held = count;   // --faulty-span: the count at the cycle's start
    nexus::ScannerExtent extent;
    std::vector<std::string> records;
    std::size_t changes = 0, turnsAfterGlide = 0;
    int sinceChange = 1000;
    auto record = [&](const char* op, int frame) {
        const double running = frame / 60.0;
        nexus::ScannerSweep sweep{&curve, 1.5, 0.55, 0.7, count, faulty ? nullptr : &extent};
        if (faulty) sweep.lamps = held;
        records.push_back(std::string("[op |-> \"") + op + "\", count |-> " + std::to_string(count) + ", ext |-> " +
            std::to_string(units(sweep.reach(running))) + ", head |-> " + std::to_string(units(sweep.head(running))) + "]");
    };
    extent.set(0, count, kKeep);
    record("init", 0);
    for (int f = 1; records.size() <= steps; ++f) {
        const double running = f / 60.0;
        if (f % kCycle == 0) held = count;
        extent.set(running, count, kKeep);
        record("tick", f);
        ++sinceChange;
        turnsAfterGlide += f % kCycle == kCycle / 2 && sinceChange >= 15;
        // An agent starts or ends now and then, some while a glide is under way, some two at once.
        for (int again = 0; again < 2 && rng.below(again ? 3 : 14) == 0; ++again) {
            unsigned next = 1 + unsigned(rng.below(kMaxLamps - 1));
            if (next >= count) ++next;
            count = next;
            extent.set(running, count, kKeep);
            record("change", f);
            ++changes;
            sinceChange = 0;
        }
    }
    std::ofstream out(argv[3]);
    out << "---- MODULE ScannerExtentTraceData ----\nEXTENDS Sequences\nTrace == <<\n";
    for (std::size_t i = 0; i < records.size(); ++i) out << "    " << records[i] << (i + 1 < records.size() ? ",\n" : "\n");
    out << ">>\n====\n";
    out.close();
    if (!out) {
        std::fprintf(stderr, "scanner_walk: writing %s failed\n", argv[3]);
        return 1;
    }
    // A walk with no change, or no turn after a glide ended, checks too little.
    if (changes == 0 || turnsAfterGlide == 0) {
        std::fprintf(stderr, "scanner_walk: seed %llu reached too little (changes %zu, turns after a glide %zu): use more "
            "steps\n", static_cast<unsigned long long>(seed), changes, turnsAfterGlide);
        return 1;
    }
    std::printf("scanner_walk: %zu steps; %zu changes, %zu turns after a glide\n", records.size() - 1, changes,
        turnsAfterGlide);
    return 0;
}
