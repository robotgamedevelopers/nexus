// The out-of-credits walk, for OutOfCreditsTrace.tla: the real driver supervisor (src/server/supervisor.h, with
// server/credits.h), what reaches the transcript of its effects (shownInTranscript) and the window's cursor over it
// (sync::withCredits, cursorFrom, cursorLook), driven by a seeded random walk: the person's prompts and stops, turns
// answered, ended in an error or at the account's usage limit with no account to take the work (Drivers then calls
// rotationExhausted), and the server restarting. No real time, no process, no socket: the driver's lines are given to
// the supervisor as messages, the clock is made up.
//
//   credits_walk <seed> <steps> <out.tla> [--faulty-stack | --faulty-said | --faulty-stays]
//
// Writes OutOfCreditsTraceData.tla: one record per step, the state after it. Each --faulty mode plants one of the bugs
// OutOfCredits.tla's witnesses reproduce (a bubble per limit; the limit told in the transcript while out; the bubble
// kept once a turn is answered). TLC rejects each.

#include "cursor.h"
#include "driver/protocol.h"
#include "server/supervisor.h"
#include "sync/client.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

namespace {

using namespace nexus;
using namespace nexus::server;
using namespace nexus::driver;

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

Config config() {
    Config c;
    c.name = "ada";
    c.command = {"drv"};
    c.cwd = "/w";
    c.configured = "the walk";
    c.timing = Timing{100, 200, 50, 60};
    c.maxFailedStarts = 3;
    c.maxEntryBytes = 64;
    c.limited = false;
    c.account = "first";        // pinned: no other account takes the work, so a usage limit is out of credits
    c.autoAccount = false;
    c.maxRecoveries = 0;        // no recovery of a broken session (Supervisor.tla has them)
    return c;
}

const char* lookName(CursorLook l) {
    switch (l) {
        case CursorLook::Grey: return "grey";
        case CursorLook::Pulse: return "pulse";
        case CursorLook::Red: return "red";
        case CursorLook::RedPulse: return "redpulse";
        case CursorLook::Outline: return "outline";
        case CursorLook::None: return "none";
    }
    return "?";
}

std::string flag(bool b) { return b ? "TRUE" : "FALSE"; }

} // namespace

int main(int argc, char** argv) {
    bool stack = false, said = false, stays = false;
    std::vector<const char*> args;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--faulty-stack") == 0) stack = true;
        else if (std::strcmp(argv[i], "--faulty-said") == 0) said = true;
        else if (std::strcmp(argv[i], "--faulty-stays") == 0) stays = true;
        else args.push_back(argv[i]);
    }
    if (args.size() != 3) {
        std::fprintf(stderr, "usage: credits_walk <seed> <steps> <out.tla> [--faulty-stack | --faulty-said | "
            "--faulty-stays]\n");
        return 2;
    }
    const std::uint64_t seed = std::strtoull(args[0], nullptr, 10);
    const long steps = std::strtol(args[1], nullptr, 10);
    if (steps < 1) {
        std::fprintf(stderr, "credits_walk: steps must be at least 1\n");
        return 2;
    }
    Rng rng{seed};
    Millis now = 1000;
    Output o;
    std::optional<Supervisor> sup;
    sup.emplace(config(), sync::DriverState{}, now, &o);

    // What the window shows: the bubbles drawn (one while the server says out, view.cpp), and the transcript entries
    // about credits added while out (each effect shownInTranscript lets through).
    unsigned bubbles = 0, told = 0;
    const auto take = [&](const Output& out, bool wasOut) {
        for (const Effect& e : out.effects) {
            const bool aboutCredits = e.problemCode == "usage-limit";
            // --faulty-said: the server before the rotation's notice went to the log, which told every limit.
            if (wasOut && aboutCredits && (said || shownInTranscript(e))) ++told;
        }
    };
    const auto running = [&] {
        const sync::Activity a = sup->shownActivity();
        return a == sync::Activity::Busy || a == sync::Activity::Working;
    };
    const auto look = [&] {
        const sync::Activity a = sup->shownActivity();
        return cursorLook(sync::withCredits(sync::cursorFrom(sync::LinkPhase::Connected, 0, &a), sup->credits()));
    };
    const auto record = [&] {
        std::ostringstream r;
        r << "[credits |-> \"" << (sup->credits().out ? "out" : "have") << "\", open |-> " << flag(running())
          << ", errored |-> " << flag(sup->turnErrored()) << ", bubbles |-> " << bubbles << ", said |-> " << told
          << ", look |-> \"" << lookName(look()) << "\"]";
        return r.str();
    };
    const auto idle = [&] {
        const auto& s = sup->state();
        return s.openTurn == 0 && s.waiting.empty() && sup->phase() != Phase::Starting;
    };

    std::vector<std::string> trace{record()};
    int limits = 0, outLimits = 0, answers = 0, restarts = 0;
    for (long k = 0; k < steps; ++k) {
        ++now;
        const std::uint64_t open = sup->state().openTurn;
        const bool wasOut = sup->credits().out;
        switch (rng.below(7)) {
            case 0: case 1:
                // A prompt to an AI at rest opens a turn: its driver starts and says hello at once.
                if (idle()) {
                    take(sup->prompt("p" + std::to_string(k % 10), now), wasOut);
                    if (sup->phase() == Phase::Starting) take(sup->message(Hello{1, "h"}, now), wasOut);
                }
                break;
            case 2:
                if (open != 0) {
                    take(sup->message(Done{open, Outcome::Ok, std::nullopt, std::nullopt}, now), wasOut);
                    ++answers;
                    // --faulty-stays: the window before it kept the bubble once the credits were back.
                    if (!stays) bubbles = sup->credits().out ? 1 : 0;
                }
                break;
            case 3:
                if (open != 0) {
                    take(sup->message(Error{"it broke", "try again", open, ErrorCode::Harness}, now), wasOut);
                    take(sup->message(Done{open, Outcome::Error, std::nullopt, std::nullopt}, now), wasOut);
                }
                break;
            case 4: case 5:
                if (open != 0) {
                    // The account's usage limit, sometimes with when it resets; no account can take the work, so the
                    // drivers' rotation finds none and says so (Drivers: rotationExhausted).
                    std::optional<std::uint64_t> resets;
                    if (rng.below(2) == 0) resets = 1796090400 + rng.below(1000);
                    take(sup->message(Error{"usage limit reached", "wait", open, ErrorCode::UsageLimit, resets}, now),
                         wasOut);
                    take(sup->message(Done{open, Outcome::Error, std::nullopt, std::nullopt}, now), wasOut);
                    take(sup->rotationExhausted(), wasOut);
                    ++limits;
                    outLimits += wasOut;
                    // --faulty-stack: a bubble per limit, as a transcript entry would stack.
                    bubbles = stack ? bubbles + 1 : (sup->credits().out ? 1 : 0);
                }
                break;
            default:
                if (open != 0) {
                    take(sup->stop(now), wasOut);
                    take(sup->message(Done{open, Outcome::Stopped, std::nullopt, std::nullopt}, now), wasOut);
                } else if (idle() && rng.below(3) == 0) {
                    const sync::DriverState durable = sup->state();
                    sup.reset();
                    sup.emplace(config(), durable, now, &o);
                    bubbles = sup->credits().out ? 1 : 0;
                    ++restarts;
                }
                break;
        }
        trace.push_back(record());
        // A faulty walk stops once its bug shows: the counters stay within the spec's small bounds.
        if ((stack || said || stays) && (bubbles > 1 || told > 0 || (bubbles > 0) != sup->credits().out)) break;
    }
    std::ofstream out(args[2]);
    if (!out) {
        std::fprintf(stderr, "credits_walk: cannot write %s\n", args[2]);
        return 2;
    }
    out << "---- MODULE OutOfCreditsTraceData ----\n";
    out << "\\* Written by tests/server/credits_walk: seed " << seed << ", " << steps << " steps"
        << (stack ? ", faulty-stack" : "") << (said ? ", faulty-said" : "") << (stays ? ", faulty-stays" : "") << ".\n";
    out << "EXTENDS TLC\nTrace == <<\n";
    for (std::size_t i = 0; i < trace.size(); ++i) out << "  " << trace[i] << (i + 1 < trace.size() ? ",\n" : "\n");
    out << ">>\n====\n";
    std::printf("credits_walk: %zu records, %d limits (%d while out), %d answered, %d restarts\n", trace.size(), limits,
        outLimits, answers, restarts);
    // A walk that never runs out, checks while out, comes back or restarts checks too little: say so loudly.
    if (!(stack || said || stays) && steps >= 500 && (limits == 0 || outLimits == 0 || answers == 0 || restarts == 0)) {
        std::fprintf(stderr, "credits_walk: the walk reached too little (limits %d, while out %d, answered %d, "
            "restarts %d)\n", limits, outLimits, answers, restarts);
        return 1;
    }
    return 0;
}
