// Trace walk: drives the real overlay fade (src/overlay_fade.h) with a seeded random walk, and writes the trace as
// OverlayFadeTraceData.tla, for TLC to check against models/OverlayFade.tla (models/OverlayFadeTrace.tla).
// No window, no clock: the walk plays main.cpp (a show's first frame, a hide, the hotkey during a fade out, a hide before
// the first frame) and the frames, each some steps of time after the last.
//
//   overlay_fade_walk <seed> <steps> <out.tla> [--faulty-restart]
//
// The steps it records, each with the fade's phase and its progress in steps of 1/N of the duration after it:
//   in    fadeIn (the show's first frame, or the hotkey during a fade out)
//   out   fadeOut (a hide)
//   step  a frame k steps of time after the last (0 to N + 1: a long frame overshoots the whole fade)
//   hide  hidden at once (a hide before the show's first frame)
//
// The duration is 1 second and a step 1/N of it, with N a power of two, so every time and every progress is exact in a
// double and the progress the walk reads is a whole number of steps.
//
// The fault, for the test that shows the check can fail:
//   --faulty-restart  the hotkey during a fade out fades in again from clear (hide, then fadeIn): the overlay blinks

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <random>
#include <sstream>
#include <string>
#include <vector>

#include "overlay_fade.h"

namespace {

using nexus::FadePhase;
using nexus::OverlayFade;

constexpr int kN = 8;

[[noreturn]] void fail(const std::string& why) {
    std::fprintf(stderr, "overlay_fade_walk: %s\n", why.c_str());
    std::exit(1);
}

const char* name(FadePhase p) {
    switch (p) {
    case FadePhase::Hidden: return "Hidden";
    case FadePhase::In: return "In";
    case FadePhase::Shown: return "Shown";
    case FadePhase::Out: return "Out";
    }
    return "?";
}

class Walk {
public:
    Walk(std::uint64_t seed, bool restart) : rng_(seed), restart_(restart) {}

    void run(std::size_t steps) {
        for (std::size_t i = 0; i < steps; ++i) {
            const int pick = below(10);
            if (pick < 5) {
                const int k = below(kN + 2);
                now_ += double(k) / kN;
                const float opacity = fade_.step(now_);
                if (opacity != nexus::easeInEaseOut(fade_.progress()))
                    fail("the opacity is not the curve at the progress");
                record("step", k);
            } else if (pick < 7) {
                if (fade_.phase() == FadePhase::Out && fade_.progress() > 0) turned_ = true;
                if (restart_ && fade_.phase() == FadePhase::Out) fade_.hide();
                fade_.fadeIn(now_);
                record("in", 0);
            } else if (pick < 9) {
                fade_.fadeOut(now_);
                record("out", 0);
            } else {
                fade_.hide();
                record("hide", 0);
            }
        }
    }

    // The walk turned a fade out round with some progress left, which is what the fault breaks.
    bool fired() const { return turned_; }

    void write(const std::string& path, std::uint64_t seed) const {
        std::ofstream out(path);
        out << "---- MODULE OverlayFadeTraceData ----\n"
            << "\\* Written by tests/model/overlay_fade_walk.cpp, seed " << seed << (restart_ ? ", --faulty-restart" : "")
            << ".\nEXTENDS Naturals, Sequences\nTraceN == " << kN << "\nTrace == <<\n";
        for (std::size_t i = 0; i < trace_.size(); ++i) out << trace_[i] << (i + 1 < trace_.size() ? ",\n" : "\n");
        out << ">>\n====\n";
        if (!out) fail("cannot write " + path);
    }

private:
    int below(int n) { return int(rng_() % std::uint64_t(n)); }

    void record(const char* op, int k) {
        const double steps = fade_.progress() * kN;
        const double whole = std::round(steps);
        if (std::fabs(steps - whole) > 1e-9) fail("the progress is not a whole number of steps");
        std::ostringstream st;
        st << "[op |-> \"" << op << "\", k |-> " << k << ", phase |-> \"" << name(fade_.phase()) << "\", p |-> "
           << int(whole) << "]";
        trace_.push_back(st.str());
    }

    std::mt19937_64 rng_;
    bool restart_;
    OverlayFade fade_{1.0};
    double now_ = 100;
    bool turned_ = false;
    std::vector<std::string> trace_;
};

} // namespace

int main(int argc, char** argv) {
    const bool faultArg = argc == 5 && std::strcmp(argv[4], "--faulty-restart") == 0;
    if (argc < 4 || argc > 5 || (argc == 5 && !faultArg)) {
        std::fprintf(stderr, "usage: overlay_fade_walk <seed> <steps> <out.tla> [--faulty-restart]\n");
        return 2;
    }
    const std::uint64_t seed = std::strtoull(argv[1], nullptr, 10);
    const std::size_t steps = std::strtoull(argv[2], nullptr, 10);
    // A walk that never turned a fade out round would pass the fault's check for the wrong reason: try the seed's next
    // attempts until one does.
    for (std::uint64_t attempt = 0; attempt < 1000; ++attempt) {
        Walk walk(seed * 1000 + attempt, faultArg);
        walk.run(steps);
        if (walk.fired()) {
            walk.write(argv[3], seed);
            return 0;
        }
    }
    fail("no walk from seed " + std::to_string(seed) + " turned a fade out round in 1000 attempts");
}
