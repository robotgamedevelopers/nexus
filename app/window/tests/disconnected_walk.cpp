// Drives the real "Disconnected" card's notice (app/window/disconnected.h: DisconnectNotice and disconnect_covers, as
// app/engine/engine.cpp follow_link and WindowShell::disconnected_holds drive them) with a seeded random
// walk and writes the trace as a TLA+ module (DisconnectedTraceData.tla) for models/DisconnectedTrace.tla, under which
// TLC checks that the trace is a behaviour of models/Disconnected.tla.
//
//   disconnected_walk <seed> <steps> <out.tla> [--faulty-no-grace | --faulty-terminal]
//
// The walk is a pure function of its arguments: its random numbers come from the seed (splitmix64) and its clock is
// made up (from 1000 s), never the system's. It plays everything around the code: the link lost and heard again (the
// link thread's snapshot), the tab the person selects, the clock moving (a frame, or past the grace), and the window's
// frames, each of which reads the link into the notice. Each record is the state after one step: the link as published
// and as the last frame read it (the world's), the notice's state and whether its grace is over (the code's), the tab's
// kind, and whether that tab shows the card (the code's: shown() and disconnect_covers).
//
// --faulty-no-grace shows the card the frame the link is found lost; --faulty-terminal covers every tab, terminals too.
// TLC must reject both; that is the negative check that shows the binding can fail.

#include "disconnected.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

namespace {

using namespace nexus::app::window;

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

constexpr TabGroup kKinds[] = {TabGroup::Dashboard, TabGroup::Ai, TabGroup::Terminal};

const char* kindName(TabGroup k) {
    switch (k) {
        case TabGroup::Dashboard: return "dashboard";
        case TabGroup::Ai: return "ai";
        case TabGroup::Terminal: return "terminal";
    }
    return "?";
}

const char* noticeName(NoticeState s) {
    switch (s) {
        case NoticeState::Live: return "live";
        case NoticeState::Grace: return "grace";
        case NoticeState::Shown: return "shown";
    }
    return "?";
}

std::string flag(bool b) {
    return b ? "TRUE" : "FALSE";
}

struct World {
    bool netDown = false;     // the link as its thread published it
    bool seenDown = false;    // as the latest frame read it
    TabGroup tab = TabGroup::Ai;
    std::uint64_t now = 1000 * 1000;
};

} // namespace

int main(int argc, char** argv) {
    bool faultyNoGrace = false;
    bool faultyTerminal = false;
    std::vector<const char*> args;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--faulty-no-grace") == 0) {
            faultyNoGrace = true;
        } else if (std::strcmp(argv[i], "--faulty-terminal") == 0) {
            faultyTerminal = true;
        } else {
            args.push_back(argv[i]);
        }
    }
    if (args.size() != 3) {
        std::fprintf(stderr,
            "usage: disconnected_walk <seed> <steps> <out.tla> [--faulty-no-grace | --faulty-terminal]\n");
        return 2;
    }
    const std::uint64_t seed = std::strtoull(args[0], nullptr, 10);
    const long steps = std::strtol(args[1], nullptr, 10);
    if (steps < 1) {
        std::fprintf(stderr, "disconnected_walk: steps must be at least 1\n");
        return 2;
    }
    Rng rng{seed};
    World w;
    w.tab = kKinds[rng.below(3)];
    DisconnectNotice notice;
    const auto popup = [&] {
        return notice.shown() && (faultyTerminal || disconnect_covers(w.tab));
    };
    const auto record = [&] {
        std::ostringstream o;
        o << "[net |-> \"" << (w.netDown ? "down" : "up") << "\", seen |-> \"" << (w.seenDown ? "down" : "up")
          << "\", notice |-> \"" << noticeName(notice.state()) << "\", waited |-> " << flag(notice.grace_over(w.now))
          << ", tab |-> \"" << kindName(w.tab) << "\", popup |-> " << flag(popup()) << "]";
        return o.str();
    };
    std::vector<std::string> trace{record()};
    // The clock's moves: a frame, a part of the grace, and past it.
    const std::vector<std::uint64_t> moves = {8, 300, 700, kDisconnectedGraceMs + 200};
    int downs = 0, shows = 0, clears = 0, terminalShown = 0;
    bool wasShown = false;
    for (long k = 0; k < steps; ++k) {
        switch (rng.below(10)) {
            case 0:     // the link thread publishes a loss, or the server heard again
                if (rng.below(3) == 0) {
                    w.netDown = !w.netDown;
                    downs += w.netDown;
                }
                break;
            case 1:     // the person selects a tab
                w.tab = kKinds[rng.below(3)];
                break;
            case 2:
            case 3:     // the clock
                w.now += moves[rng.below(moves.size())];
                break;
            default: {  // a frame: follow_link
                w.seenDown = w.netDown;
                notice.observe(w.netDown, w.now);
                if (faultyNoGrace && w.netDown) notice.observe(true, w.now + kDisconnectedGraceMs);
                break;
            }
        }
        shows += notice.shown() && !wasShown;
        clears += !notice.shown() && wasShown;
        terminalShown += notice.shown() && w.tab == TabGroup::Terminal;
        wasShown = notice.shown();
        trace.push_back(record());
    }
    std::ofstream out(args[2]);
    if (!out) {
        std::fprintf(stderr, "disconnected_walk: cannot write %s\n", args[2]);
        return 2;
    }
    out << "---- MODULE DisconnectedTraceData ----\n";
    out << "\\* Written by app/window/tests/disconnected_walk: seed " << seed << ", " << steps << " steps"
        << (faultyNoGrace ? ", faulty-no-grace" : "") << (faultyTerminal ? ", faulty-terminal" : "") << ".\n";
    out << "EXTENDS TLC\nTrace == <<\n";
    for (std::size_t i = 0; i < trace.size(); ++i) {
        out << "  " << trace[i] << (i + 1 < trace.size() ? ",\n" : "\n");
    }
    out << ">>\n====\n";
    std::printf("disconnected_walk: records %zu, %d losses, shown %d times, cleared %d times, %d steps shown on a "
        "terminal tab\n", trace.size(), downs, shows, clears, terminalShown);
    // A walk that never shows the card, or never clears it, checks too little: say so loudly.
    if (shows == 0 || clears == 0 || terminalShown == 0) {
        std::fprintf(stderr, "disconnected_walk: too few steps to show and clear the card over a terminal tab\n");
        return 1;
    }
    return 0;
}
