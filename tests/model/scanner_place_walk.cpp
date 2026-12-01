// Drives the real scanner place (src/scanner_place.h: scannerSpot, tailOrder and ScannerGlide, as src/view.cpp drives
// them once a round) with a seeded random walk and writes the trace as a TLA+ module (ScannerPlaceTraceData.tla) for
// models/ScannerPlaceTrace.tla, under which TLC checks that the trace is a behaviour of models/ScannerPlace.tla.
//
//   scanner_place_walk <seed> <steps> <out.tla> [--faulty-held | --faulty-jump]
//
// The walk is a pure function of its arguments: its random numbers come from the seed (splitmix64) and its clock is
// made up (from 1000 s, a round every 1/16 s, a glide of 1/4 s: exact in binary, so a glide is four rounds), never the
// system's. It plays everything around the code: a prompt sent and answered by the server (queued, or straight into
// the transcript), a message held and released, the AI taking the queue (the nudge) or its oldest prompt (a turn's
// end), the setting and reduced motion changed, and the window's rounds. Each record is the state after one step: the
// world's bubbles and settings, and the code's spot, the rounds of its glide still to come, and its tail.
//
// --faulty-held counts a held message as unread; --faulty-jump moves the scanner with no glide. TLC must reject both;
// that is the negative check that shows the binding can fail.

#include "scanner_place.h"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <tuple>
#include <vector>

namespace {

using namespace nexus;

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

constexpr std::size_t kMaxQueued = 3;   // ScannerPlaceTrace.cfg MaxQueued
constexpr int kFrames = 4;              // ScannerPlaceTrace.cfg Frames: a glide's rounds
constexpr double kRound = 1.0 / 16;     // a round's time
constexpr double kSeconds = kFrames * kRound;

std::string flag(bool b) { return b ? "TRUE" : "FALSE"; }

const char* itemName(TailItem item) {
    switch (item) {
        case TailItem::Scanner: return "S";
        case TailItem::Queued: return "Q";
        case TailItem::Sending: return "N";
        case TailItem::Held: return "H";
    }
    return "?";
}

} // namespace

int main(int argc, char** argv) {
    bool faultyHeld = false, faultyJump = false;
    std::vector<const char*> args;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--faulty-held") == 0) faultyHeld = true;
        else if (std::strcmp(argv[i], "--faulty-jump") == 0) faultyJump = true;
        else args.push_back(argv[i]);
    }
    if (args.size() != 3) {
        std::fprintf(stderr, "usage: scanner_place_walk <seed> <steps> <out.tla> [--faulty-held | --faulty-jump]\n");
        return 2;
    }
    const std::uint64_t seed = std::strtoull(args[0], nullptr, 10);
    const long steps = std::strtol(args[1], nullptr, 10);
    if (steps < 1) {
        std::fprintf(stderr, "scanner_place_walk: steps must be at least 1\n");
        return 2;
    }
    Rng rng{seed};
    std::size_t queued = 0, sending = 0;
    bool held = false, marks = rng.below(4) != 0, reduced = rng.below(4) == 0, fresh = false;
    double now = 1000;
    ScannerGlide glide;
    glide.settle(ScannerSpot::End);
    int left = 0;
    std::vector<TailItem> tail = tailOrder(ScannerSpot::End, 0, 0, false);
    const auto record = [&] {
        std::ostringstream o;
        o << "[queued |-> " << queued << ", sending |-> " << sending << ", held |-> " << flag(held)
          << ", marks |-> " << flag(marks) << ", reduced |-> " << flag(reduced) << ", spot |-> \""
          << (glide.spot == ScannerSpot::AboveUnread ? "above" : "end") << "\", left |-> " << left << ", tail |-> <<";
        for (std::size_t i = 0; i < tail.size(); ++i) o << (i ? ", " : "") << '"' << itemName(tail[i]) << '"';
        o << ">>, fresh |-> " << flag(fresh) << "]";
        return o.str();
    };
    std::vector<std::string> trace{record()};
    int glides = 0, above = 0, heldBelow = 0, reducedMoves = 0;
    for (long k = 0; k < steps; ++k) {
        bool round = false;
        const auto world = std::make_tuple(queued, sending, held, marks, reduced);
        switch (rng.below(14)) {
            case 0:     // a prompt sent
                if (sending == 0) sending = 1;
                break;
            case 1:     // the server answers: queued for the AI, or into the transcript
                if (sending == 1) {
                    sending = 0;
                    if (queued < kMaxQueued && rng.below(4) != 0) ++queued;
                }
                break;
            case 2:     // a plain Enter holds the draft
                held = true;
                break;
            case 3:     // the empty Enter releases the held message: it is sent
                if (held && sending == 0) {
                    held = false;
                    sending = 1;
                }
                break;
            case 4:     // the nudge: the AI takes the whole queue
                if (queued > 0 && rng.below(2) == 0) queued = 0;
                break;
            case 5:     // a turn ends; the oldest queued prompt starts the next
                if (queued > 0) --queued;
                break;
            case 6:     // the setting changed live
                if (rng.below(4) == 0) marks = !marks;
                break;
            case 7:     // reduced motion changed
                if (rng.below(6) == 0) reduced = !reduced;
                break;
            default:    // the window's round (view.cpp): the glide aimed, the tail drawn
                round = true;
                break;
        }
        if (round) {
            now += kRound;
            const ScannerSpot spot = scannerSpot(marks, queued + (faultyHeld && held ? 1 : 0));
            const bool moved = spot != glide.spot;
            // The lamps were drawn last round, so where they stood is known.
            glides += glide.aim(spot, now, 0.f, reduced || faultyJump);
            reducedMoves += moved && reduced;
            const double progress = glide.progress(now, kSeconds, reduced);
            left = glide.gliding(now, kSeconds, reduced) ? kFrames - int(std::lround(progress * kFrames)) : 0;
            tail = tailOrder(glide.spot, queued, sending, held);
            above += glide.spot == ScannerSpot::AboveUnread;
            heldBelow += held && glide.spot == ScannerSpot::AboveUnread;
            fresh = true;
        } else if (world != std::make_tuple(queued, sending, held, marks, reduced)) {
            fresh = false;     // the world moved: what the last round drew is stale until the next
        }
        trace.push_back(record());
    }
    std::ofstream out(args[2]);
    if (!out) {
        std::fprintf(stderr, "scanner_place_walk: cannot write %s\n", args[2]);
        return 2;
    }
    out << "---- MODULE ScannerPlaceTraceData ----\n";
    out << "\\* Written by tests/model/scanner_place_walk: seed " << seed << ", " << steps << " steps"
        << (faultyHeld ? ", faulty-held" : "") << (faultyJump ? ", faulty-jump" : "") << ".\n";
    out << "EXTENDS TLC\nTrace == <<\n";
    for (std::size_t i = 0; i < trace.size(); ++i) out << "  " << trace[i] << (i + 1 < trace.size() ? ",\n" : "\n");
    out << ">>\n====\n";
    std::printf("scanner_place_walk: %zu records, %d glides, %d rounds above the queue, %d of them with a held message "
        "below, %d moves with reduced motion\n", trace.size(), glides, above, heldBelow, reducedMoves);
    // A walk that never glides, never stands above the queue with a message held, or never moves with reduced motion
    // checks too little: say so loudly.
    if (!faultyJump && (glides == 0 || heldBelow == 0 || reducedMoves == 0)) {
        std::fprintf(stderr, "scanner_place_walk: too few steps to glide, stand above a held message and move with "
            "reduced motion\n");
        return 1;
    }
    return 0;
}
