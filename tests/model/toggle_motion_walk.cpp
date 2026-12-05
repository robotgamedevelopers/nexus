// Drives the real nexus::ToggleMotion (src/toggle_motion.h) with a seeded random walk over a stand-in window that
// carries out its answers as main.cpp does (carryOut's show and hide, trace's reveal, beginFrame's frames), and writes
// the trace as a TLA+ module (ToggleMotionTraceData.tla) for models/ToggleMotionTrace.tla, under which TLC checks that
// the trace is a behaviour of models/ToggleMotion.tla.
//
//   toggle_motion_walk <seed> <steps> <out.tla> [--faulty-linger]
//
// The clock moves by steps drawn from the seed; each show and hide is the hotkey's or not, and takes the profile's
// timing at that moment, which may switch the show or the hide off (0 seconds). No time, no window, no files but the
// trace.
//
// --faulty-linger walks a window that is not taken off the screen when a hide's fade ends (AppKit's afterimage of
// 2026-11-30, the window left on screen after nexus had hidden it). TLC must reject its traces.

#include "toggle_motion.h"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

namespace {

using namespace nexus;

constexpr int kLevels = 1000;   // the trace's N: alpha in 1000ths, 0 and N only at the exact ends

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

const char* phaseName(TogglePhase p) {
    switch (p) {
    case TogglePhase::Still: return "still";
    case TogglePhase::Veiled: return "veiled";
    case TogglePhase::In: return "in";
    case TogglePhase::Out: return "out";
    }
    return "?";
}

// What is seen of the window, as the model's level: 0 exactly at alpha 0, N exactly at 1, and in between kept in
// between, never falling where alpha does not.
int levelOf(double alpha) {
    if (alpha <= 0) return 0;
    if (alpha >= 1) return kLevels;
    const int l = 1 + static_cast<int>(alpha * (kLevels - 1));
    return l > kLevels - 1 ? kLevels - 1 : l;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 4) {
        std::fprintf(stderr, "usage: toggle_motion_walk <seed> <steps> <out.tla> [--faulty-linger]\n");
        return 2;
    }
    char* end = nullptr;
    const auto seed = std::strtoull(argv[1], &end, 10);
    if (*end != 0) return 2;
    const auto steps = std::strtoull(argv[2], &end, 10);
    if (*end != 0 || steps == 0) return 2;
    bool faulty = false;
    for (int i = 4; i < argc; ++i) {
        if (std::strcmp(argv[i], "--faulty-linger") == 0) faulty = true;
        else {
            std::fprintf(stderr, "toggle_motion_walk: unknown argument %s\n", argv[i]);
            return 2;
        }
    }
    Rng rng{seed};
    ToggleMotion motion;
    bool onScreen = false;
    double look = 0;    // the alpha the window was last given; 0 off the screen
    double now = 100;
    std::vector<std::string> records;
    auto record = [&](const char* op, bool hotkey, bool timed) {
        records.push_back(std::string("[op |-> \"") + op + "\", hotkey |-> " + (hotkey ? "TRUE" : "FALSE") +
            ", timed |-> " + (timed ? "TRUE" : "FALSE") + ", phase |-> \"" + phaseName(motion.phase()) +
            "\", onScreen |-> " + (onScreen ? "TRUE" : "FALSE") + ", level |-> " +
            std::to_string(onScreen ? levelOf(look) : 0) + "]");
    };
    // The profile's timing at a moment: mostly the shipped one, sometimes with the show or the hide switched off, or
    // longer and smaller.
    auto timing = [&] {
        switch (rng.below(8)) {
        case 0: return ToggleTiming{0, 0.12, 0.98};
        case 1: return ToggleTiming{0.12, 0, 0.98};
        case 2: return ToggleTiming{0.3, 0.2, 0.9};
        default: return ToggleTiming{};
        }
    };
    record("init", false, false);
    std::size_t ins = 0, outs = 0, reversed = 0, ended = 0, cut = 0;
    while (records.size() <= steps) {
        now += static_cast<double>(rng.below(20000)) / 1e6;     // up to 20 ms
        const auto pick = rng.below(20);
        if (motion.phase() == TogglePhase::Veiled && pick < 12) {
            look = motion.revealed(now).alpha;
            ins += motion.phase() == TogglePhase::In;
            record("reveal", false, false);
            continue;
        }
        if (motion.moving() && pick < 14) {
            const auto f = motion.frame(now);
            look = f.look.alpha;
            if (f.orderOut) {
                ++ended;
                if (!faulty) {
                    onScreen = false;
                    look = 0;
                }
            }
            record("frame", false, false);
            continue;
        }
        const bool hotkey = rng.below(4) != 0;
        const ToggleTiming t = timing();
        if (rng.below(2) == 0) {
            const bool wasOut = motion.hiding();
            switch (motion.show(hotkey, onScreen, now, t)) {
            case ToggleShow::Veil:
                onScreen = true;
                look = 0;
                break;
            case ToggleShow::Reverse:
                reversed += wasOut && motion.moving();
                look = motion.look().alpha;
                break;
            case ToggleShow::Shown:
                break;
            }
            record("show", hotkey, t.showSeconds > 0);
        } else {
            const bool moving = motion.moving();
            if (motion.hide(hotkey, onScreen, now, t)) {
                ++outs;
            } else {
                cut += moving;
                onScreen = false;
                look = 0;
            }
            record("hide", hotkey, t.hideSeconds > 0);
        }
    }
    std::ofstream out(argv[3]);
    out << "---- MODULE ToggleMotionTraceData ----\nEXTENDS Sequences\nTrace == <<\n";
    for (std::size_t i = 0; i < records.size(); ++i) out << "    " << records[i] << (i + 1 < records.size() ? ",\n" : "\n");
    out << ">>\n====\n";
    out.close();
    if (!out) {
        std::fprintf(stderr, "toggle_motion_walk: writing %s failed\n", argv[3]);
        return 1;
    }
    // A walk that never zoomed in, faded out, turned a fade back, ended a fade or cut a motion checks too little.
    if (ins == 0 || outs == 0 || reversed == 0 || ended == 0 || cut == 0) {
        std::fprintf(stderr, "toggle_motion_walk: seed %llu reached too little (in %zu, out %zu, reversed %zu, ended %zu, "
            "cut %zu): use more steps\n", static_cast<unsigned long long>(seed), ins, outs, reversed, ended, cut);
        return 1;
    }
    std::printf("toggle_motion_walk: %zu steps; in %zu, out %zu, reversed %zu, ended %zu, cut %zu\n",
        records.size() - 1, ins, outs, reversed, ended, cut);
    return 0;
}
