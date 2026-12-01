// Draws the working scanner (src/scanner_glow.h nexus::ScannerPips, ScannerExtent and ScannerSweep::head) frame by
// frame at 60 Hz as src/view.cpp does, agents coming and going at frames drawn from a seeded random walk (some for good,
// some blipping on for a few frames), and writes the trace as a TLA+ module (ScannerExtentTraceData.tla) for
// models/ScannerExtentTrace.tla, under which TLC checks that the trace is a behaviour of models/ScannerExtent.tla.
//
//   scanner_walk <seed> <steps> <out.tla> [--faulty-span | --faulty-blip]
//
// Each frame the agents seen go through the pips, the pips shown are entered in the extent, and the head and the extent
// are read (a tick, and a show when a pip has lasted long enough); agents that start or end are seen at the frame they
// change (a see). The extent and the head are written in hundredths of a lamp, rounded. Odd seeds sweep with a rest at
// each end of the cycle, even seeds with none: the model holds either way. No clock: a frame's time is its number over
// 60.
//
// --faulty-span walks the range held for the whole cycle, the pips at the cycle's start (the window before 2026-11-30,
// which turned one lamp short of a lamp added mid-sweep); --faulty-blip shows the agents seen at once (which flickered
// a pip for each blip). TLC must reject their traces.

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
        std::fprintf(stderr, "usage: scanner_walk <seed> <steps> <out.tla> [--faulty-span | --faulty-blip]\n");
        return 2;
    }
    char* end = nullptr;
    const auto seed = std::strtoull(argv[1], &end, 10);
    if (*end != 0) return 2;
    const auto steps = std::strtoull(argv[2], &end, 10);
    if (*end != 0 || steps == 0) return 2;
    bool faultySpan = false, faultyBlip = false;
    for (int i = 4; i < argc; ++i) {
        if (std::strcmp(argv[i], "--faulty-span") == 0) faultySpan = true;
        else if (std::strcmp(argv[i], "--faulty-blip") == 0) faultyBlip = true;
        else {
            std::fprintf(stderr, "scanner_walk: unknown argument %s\n", argv[i]);
            return 2;
        }
    }
    Rng rng{seed};
    const nexus::MotionCurve curve = seed % 2 ? nexus::MotionCurve{{0, 0}, {0.08, 0}, {0.5, 1}, {0.58, 1}, {1, 0}}
                                              : nexus::MotionCurve{{0, 0}, {0.5, 1}, {1, 0}};
    unsigned seen = 1 + unsigned(rng.below(kMaxLamps));
    nexus::ScannerPips pips;
    pips.reset(0, seen);
    unsigned count = seen;   // the pips shown
    unsigned held = count;   // --faulty-span: the pips shown at the cycle's start
    nexus::ScannerExtent extent;
    std::vector<std::string> records;
    std::size_t changes = 0, blips = 0, turnsAfterGlide = 0;
    int sinceChange = 1000, blipEnds = -1;
    unsigned beforeBlip = 0;
    auto record = [&](const char* op, int frame, unsigned shown) {
        const double running = frame / 60.0;
        nexus::ScannerSweep sweep{&curve, 1.5, 0.55, 0.7, count, faultySpan ? nullptr : &extent};
        if (faultySpan) sweep.lamps = held;
        records.push_back(std::string("[op |-> \"") + op + "\", raw |-> " + std::to_string(seen) + ", count |-> " +
            std::to_string(shown) + ", ext |-> " + std::to_string(units(sweep.reach(running))) + ", head |-> " +
            std::to_string(units(sweep.head(running))) + "]");
    };
    // The pips shown at `frame`, from the agents seen; entered in the extent as view.cpp enters them.
    auto shownAt = [&](int frame) {
        const unsigned shown = faultyBlip ? seen : pips.shown(frame / 60.0, seen);
        extent.set(frame / 60.0, shown, kKeep);
        return shown;
    };
    extent.set(0, count, kKeep);
    record("init", 0, count);
    for (int f = 1; records.size() <= steps; ++f) {
        if (f % kCycle == 0) held = count;
        const unsigned shown = shownAt(f);
        record("tick", f, count);
        ++sinceChange;
        turnsAfterGlide += f % kCycle == kCycle / 2 && sinceChange >= 15;
        if (shown > count) {
            count = shown;
            record("show", f, count);
            ++changes;
            sinceChange = 0;
        }
        // The agents seen: now and then one starts or ends for good, and now and then some blip on for a few frames,
        // under a pip's time and sometimes over it.
        unsigned next = seen;
        if (f == blipEnds) next = beforeBlip;
        else if (blipEnds < f && rng.below(40) == 0) {
            next = 1 + unsigned(rng.below(kMaxLamps - 1));
            if (next >= seen) ++next;
            if (next > seen && rng.below(2) == 0) {
                beforeBlip = seen;
                blipEnds = f + 3 + int(rng.below(40));
                ++blips;
            }
        }
        if (next != seen) {
            seen = next;
            const unsigned now = shownAt(f);
            if (now != count) {
                ++changes;
                sinceChange = 0;
            }
            count = now;
            record("see", f, count);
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
    // A walk with no change, no blip, or no turn after a glide ended, checks too little.
    if (changes == 0 || blips == 0 || turnsAfterGlide == 0) {
        std::fprintf(stderr, "scanner_walk: seed %llu reached too little (changes %zu, blips %zu, turns after a glide "
            "%zu): use more steps\n", static_cast<unsigned long long>(seed), changes, blips, turnsAfterGlide);
        return 1;
    }
    std::printf("scanner_walk: %zu steps; %zu changes, %zu blips, %zu turns after a glide\n", records.size() - 1,
        changes, blips, turnsAfterGlide);
    return 0;
}
