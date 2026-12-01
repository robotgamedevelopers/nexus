// The swap point's trace walk (models/SwapPointTrace.tla): a seeded random walk of what a server asked to swap holds
// from round to round, each round ended by the server's own decision (src/server/swap.h swapPointRefusal over a
// SwapPoint as Server::swapPoint fills it, then swapVerdict), written as SwapPointTraceData.tla for TLC to check
// against models/SwapPoint.tla.
//
//   swap_point_walk <seed> <steps> <out.tla> [--faulty-held | --faulty-stop]
//
// --faulty-held fills the SwapPoint as the server did before 2026-11-30 (a held pasted value, a sign-in being
// cancelled and a config push not seen); --faulty-stop leaves out the stop taken. Each must be rejected.
//
// No time, no OS: the walk calls the two decisions alone.

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "server/swap.h"

namespace {

using namespace nexus::server;

struct Rng {
    std::uint64_t s;
    std::uint64_t next() {
        s ^= s << 13;
        s ^= s >> 7;
        s ^= s << 17;
        return s;
    }
    unsigned below(unsigned n) { return static_cast<unsigned>(next() % n); }
};

const char* flag(bool b) { return b ? "TRUE" : "FALSE"; }

}  // namespace

int main(int argc, char** argv) {
    bool faultyHeld = false, faultyStop = false;
    std::vector<const char*> args;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--faulty-held") == 0) faultyHeld = true;
        else if (std::strcmp(argv[i], "--faulty-stop") == 0) faultyStop = true;
        else args.push_back(argv[i]);
    }
    if (args.size() != 3) {
        std::fprintf(stderr, "usage: swap_point_walk <seed> <steps> <out.tla> [--faulty-held | --faulty-stop]\n");
        return 2;
    }
    Rng rng{std::strtoull(args[0], nullptr, 10) * 2654435761u + 1};
    const long steps = std::strtol(args[1], nullptr, 10);
    if (steps < 1) {
        std::fprintf(stderr, "swap_point_walk: steps must be at least 1\n");
        return 2;
    }

    // What the server holds: what the record carries but cannot carry now, and what it does not carry at all.
    bool driverStarting = false, secretOpen = false, usage = false, stopTurn = false, lockLost = false;
    bool secretHeld = false, push = false;
    int signIn = 0;  // 0 none, 1 running, 2 being cancelled (its process still runs)
    bool asked = false, late = false, stopping = false;
    std::string srv = "serving";
    bool dropped = false, overridden = false;

    const auto carried = [&] { return driverStarting || secretOpen || usage || stopTurn || lockLost || signIn == 1; };
    const auto held = [&] { return secretHeld || push || signIn == 2; };
    const auto record = [&] {
        std::ostringstream r;
        r << "[asked |-> " << flag(asked) << ", late |-> " << flag(late) << ", blocks |-> {";
        bool first = true;
        if (carried()) {
            r << "\"carried\"";
            first = false;
        }
        if (held()) r << (first ? "" : ", ") << "\"held\"";
        r << "}, stopping |-> " << flag(stopping) << ", srv |-> \"" << srv << "\", dropped |-> " << flag(dropped)
          << ", overridden |-> " << flag(overridden) << "]";
        return r.str();
    };

    std::vector<std::string> trace{record()};
    int swaps = 0, stops = 0, abandons = 0, waits = 0;
    for (long k = 0; k < steps; ++k) {
        if (srv != "serving") {
            // The image swapped to serves, or the stopped server is started again: nothing asked, held or stopping.
            driverStarting = secretOpen = usage = stopTurn = lockLost = secretHeld = push = false;
            signIn = 0;
            asked = late = stopping = false;
            srv = "serving";
            trace.push_back(record());
            continue;
        }
        const unsigned r = rng.below(20);
        if (r < 2) {
            if (!asked) {
                asked = true;
                late = false;
            }
        } else if (r < 3) {
            if (asked) late = true;
        } else if (r < 12) {
            switch (rng.below(8)) {
                case 0: driverStarting = !driverStarting; break;
                case 1: secretOpen = !secretOpen; break;
                case 2: usage = !usage; break;
                case 3: stopTurn = !stopTurn; break;
                case 4: lockLost = !lockLost; break;
                case 5: secretHeld = !secretHeld; break;
                case 6: push = !push; break;
                default: signIn = (signIn + 1) % 3; break;
            }
        } else if (r < 13) {
            stopping = true;
        } else {
            // The end of the round, as Server::run ends it: the swap's verdict, then a stop taken ends the loop.
            SwapPoint p;
            p.drivers = driverStarting ? "session 1 is starting its driver" : "";
            p.secretOpen = secretOpen;
            p.secretHeld = faultyHeld ? false : secretHeld;
            p.signInRunning = faultyHeld ? signIn == 1 : signIn != 0;
            p.usageRunning = usage;
            p.stopsQueued = stopTurn;
            p.lockHeld = !lockLost;
            p.pushRunning = faultyHeld ? false : push;
            p.stopping = faultyStop ? false : stopping;
            switch (swapVerdict(asked, late, swapPointRefusal(p).empty())) {
                case SwapVerdict::Swap:
                    dropped = dropped || held();
                    overridden = overridden || stopping;
                    srv = "swapped";
                    asked = late = false;
                    ++swaps;
                    break;
                case SwapVerdict::Abandon:
                    asked = late = false;
                    ++abandons;
                    if (stopping) srv = "stopped";
                    break;
                case SwapVerdict::Wait:
                    ++waits;
                    if (stopping) srv = "stopped";
                    break;
                case SwapVerdict::None:
                    late = false;
                    if (stopping) srv = "stopped";
                    break;
            }
            if (srv == "stopped") ++stops;
        }
        trace.push_back(record());
    }

    std::ofstream out(args[2]);
    out << "---- MODULE SwapPointTraceData ----\n\\* " << swaps << " swaps, " << abandons << " given up, " << waits
        << " rounds waited, " << stops << " stops\nTrace == <<\n";
    for (std::size_t i = 0; i < trace.size(); ++i) out << "  " << trace[i] << (i + 1 < trace.size() ? ",\n" : "\n");
    out << ">>\n====\n";
    if (!out) {
        std::fprintf(stderr, "swap_point_walk: cannot write %s\n", args[2]);
        return 1;
    }
    std::printf("swap_point_walk: %zu records, %d swaps, %d given up, %d rounds waited, %d stops\n", trace.size(),
                swaps, abandons, waits, stops);
    return 0;
}
