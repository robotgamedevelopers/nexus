// The out-of-credits walk, for OutOfCreditsTrace.tla: the real driver supervisor (src/server/supervisor.h, with
// server/credits.h), what reaches the transcript of its effects (shownInTranscript) and the window's cursor over it
// (sync::withCredits, cursorFrom, cursorLook), driven by a seeded random walk: the person's prompts and stops, turns
// answered, ended in an error or at the account's usage limit with no account to take the work (Drivers then calls
// rotationExhausted), turns the person did not type (a wake, a prompt of the server's: a bus message or a goal
// reminder), turns ended in a rate limit or an overload with or without a wait the provider stated, the reset time
// the harness gave or the stated wait coming, a switch of the session's account (the person's /select or the
// server's rotation, pinned or automatic: an automatic one stops the work at the limit and holds starting), and the
// server restarting. No real time, no process, no socket: the driver's lines are given to the supervisor as messages,
// both clocks are made up.
//
//   credits_walk <seed> <steps> <out.tla> [--faulty-stack | --faulty-said | --faulty-stays | --faulty-sent |
//                                          --faulty-lost | --faulty-switch | --faulty-waitsent]
//
// Writes OutOfCreditsTraceData.tla: one record per step, the state after it. Each --faulty mode plants one of the bugs
// OutOfCredits.tla's witnesses reproduce (a bubble per limit; the limit told in the transcript while out; the bubble
// kept once a turn is answered; a prompt of the server's taken as the person's while held, as the server before the
// hold took a bus message; a limit with no time writing 0 over the known reset time, as Credits::limitReported did,
// planted by adopting the supervisor's snapshot with the time cleared; a switch keeping the old account's credits and
// hold, as Supervisor::setAccount did, planted the same way; a prompt of the server's taken as the person's while only
// a provider's stated wait was ahead). TLC rejects each.

#include "cursor.h"
#include "driver/protocol.h"
#include "server/supervisor.h"
#include "sync/client.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <functional>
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

// The system clock the walk makes up, in milliseconds since 1970 (Config::wallMs): it moves only when a reset time
// comes.
std::uint64_t gWall = 1796090000ull * 1000;

Config config(const std::string& account, bool automatic) {
    Config c;
    c.name = "ada";
    c.command = {"drv"};
    c.cwd = "/w";
    c.configured = "the walk";
    c.timing = Timing{100, 200, 50, 60};
    c.maxFailedStarts = 3;
    c.maxEntryBytes = 64;
    c.limited = false;
    c.account = account;        // no other account takes the work, so a usage limit is out of credits
    c.autoAccount = automatic;  // automatic: the limit stops the work for the rotation, which finds none
    c.maxRecoveries = 0;        // no recovery of a broken session (Supervisor.tla has them)
    c.wallMs = [] { return gWall; };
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
    bool stack = false, said = false, stays = false, sentFault = false, lost = false, switchFault = false,
         waitSentFault = false;
    std::vector<const char*> args;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--faulty-stack") == 0) stack = true;
        else if (std::strcmp(argv[i], "--faulty-said") == 0) said = true;
        else if (std::strcmp(argv[i], "--faulty-stays") == 0) stays = true;
        else if (std::strcmp(argv[i], "--faulty-sent") == 0) sentFault = true;
        else if (std::strcmp(argv[i], "--faulty-lost") == 0) lost = true;
        else if (std::strcmp(argv[i], "--faulty-switch") == 0) switchFault = true;
        else if (std::strcmp(argv[i], "--faulty-waitsent") == 0) waitSentFault = true;
        else args.push_back(argv[i]);
    }
    if (args.size() != 3) {
        std::fprintf(stderr, "usage: credits_walk <seed> <steps> <out.tla> [--faulty-stack | --faulty-said | "
            "--faulty-stays | --faulty-sent | --faulty-lost | --faulty-switch | --faulty-waitsent]\n");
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
    std::string account = "first";
    bool automatic = false;
    std::optional<Supervisor> sup;
    sup.emplace(config(account, automatic), sync::DriverState{}, now, &o);
    // A fault planted in the real supervisor: its snapshot, changed by plant, adopted in its place.
    const auto adoptChanged = [&](const std::function<void(Supervisor::Snapshot&)>& plant) {
        Supervisor::Snapshot snap = sup->snapshot();
        plant(snap);
        sup.reset();
        sup.emplace(Supervisor::adopt(config(account, automatic), std::move(snap)));
    };
    // The newest reset time the harness gave since the account ran out (Unix seconds, 0: none): OutOfCredits' given.
    std::uint64_t givenAt = 0;

    // What the window shows: the bubbles drawn (one while the server says out, view.cpp), and the transcript entries
    // about credits added while out (each effect shownInTranscript lets through).
    // And the turns the person did not type that opened while held.
    unsigned bubbles = 0, told = 0, sent = 0;
    const auto take = [&](const Output& out, bool wasOut) {
        for (const Effect& e : out.effects) {
            const bool aboutCredits = e.problemCode == "usage-limit";
            // --faulty-said: the server before the rotation's notice went to the log, which told every limit.
            if (wasOut && aboutCredits && (said || shownInTranscript(e))) ++told;
            // A rate limit or an overload never shows in the transcript, out or not: the log and the red cursor.
            if (e.problemCode == "rate-limit" && shownInTranscript(e)) ++told;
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
    const auto resetName = [&](std::uint64_t at) { return at == 0 ? "none" : at * 1000 > gWall ? "ahead" : "past"; };
    // The account the bubble names, and the one whose limit holds starting: "none", or a name the spec does not know
    // (TLC refuses it) when the code holds one with no credits out.
    const auto outOn = [&] {
        const sync::Credits& c = sup->credits();
        return c.out ? c.account : c.account.empty() ? std::string("none") : "stray " + c.account;
    };
    const auto blockedOn = [&] {
        if (!sup->held()) return std::string("none");
        return sup->credits().out ? sup->credits().account : std::string("stray");
    };
    const auto record = [&] {
        std::ostringstream r;
        r << "[credits |-> \"" << (sup->credits().out ? "out" : "have") << "\", held |-> " << flag(sup->outHeld())
          << ", open |-> " << flag(running()) << ", errored |-> " << flag(sup->turnErrored()) << ", bubbles |-> "
          << bubbles << ", said |-> " << told << ", sent |-> " << sent << ", reset |-> \""
          << resetName(sup->credits().resetAt) << "\", given |-> \"" << resetName(givenAt) << "\", account |-> \""
          << account << "\", outOn |-> \"" << outOn() << "\", blockedOn |-> \"" << blockedOn() << "\", waits |-> "
          << flag(sup->throttleHeld()) << ", look |-> \"" << lookName(look()) << "\"]";
        return r.str();
    };
    // A driver ended quietly (an account changed, a limit stopped the work for the rotation) exits, and one starting
    // says hello: what the server's loop does between the walk's steps.
    const auto settle = [&] {
        for (int i = 0; i < 4; ++i) {
            if (sup->phase() == Phase::Ending) take(sup->exited("exited with status 0", now), sup->credits().out);
            else if (sup->phase() == Phase::Starting) take(sup->message(Hello{1, "h"}, now), sup->credits().out);
            else break;
        }
    };
    const auto idle = [&] {
        const auto& s = sup->state();
        return s.openTurn == 0 && s.waiting.empty() && sup->phase() != Phase::Starting;
    };

    std::vector<std::string> trace{record()};
    int limits = 0, outLimits = 0, answers = 0, restarts = 0, heldTries = 0, resets = 0, kept = 0, switches = 0,
        switchesOut = 0, blocked = 0, throttles = 0, waitTries = 0;
    for (long k = 0; k < steps; ++k) {
        ++now;
        const std::uint64_t open = sup->state().openTurn;
        const bool wasOut = sup->credits().out;
        switch (rng.below(11)) {
            case 0: case 1:
                // A prompt to an AI at rest opens a turn: its driver starts and says hello at once.
                if (idle()) {
                    take(sup->prompt("p" + std::to_string(k % 10), now), wasOut);
                    settle();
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
                    // The reset time, when given, is ahead of the clock or (rarely) already passed.
                    std::optional<std::uint64_t> resetAt;
                    const std::size_t kind = rng.below(4);
                    if (kind < 2) resetAt = gWall / 1000 + 60 + rng.below(1000);
                    else if (kind == 2) resetAt = gWall / 1000 - 1;
                    const bool knew = wasOut && sup->credits().resetAt != 0;
                    take(sup->message(Error{"usage limit reached", "wait", open, ErrorCode::UsageLimit, resetAt}, now),
                         wasOut);
                    // Automatic: the limit stopped the work for the rotation and ended the driver; pinned: the turn
                    // ends.
                    if (sup->phase() == Phase::Ending) take(sup->exited("exited with status 0", now), wasOut);
                    else take(sup->message(Done{open, Outcome::Error, std::nullopt, std::nullopt}, now), wasOut);
                    take(sup->rotationExhausted(), wasOut);
                    if (resetAt) givenAt = *resetAt;
                    else if (!wasOut) givenAt = 0;
                    // --faulty-lost: Credits::limitReported before the fix, which wrote the report's 0 over the time.
                    if (lost && !resetAt)
                        adoptChanged([](Supervisor::Snapshot& s) { s.creditsShown.resetAt = 0; s.creditsReported = 0; });
                    ++limits;
                    outLimits += wasOut;
                    kept += knew && !resetAt;
                    blocked += sup->held();
                    // --faulty-stack: a bubble per limit, as a transcript entry would stack.
                    bubbles = stack ? bubbles + 1 : (sup->credits().out ? 1 : 0);
                }
                break;
            case 7:
                // A turn the person did not type: the harness's wake to an idle driver, or a prompt of the server's
                // (a bus message, a goal reminder: Drivers passes person false). --faulty-sent: the server before the
                // hold, which took the server's prompt as the person's.
                if (idle()) {
                    const bool heldBefore = sup->creditsHeld();
                    heldTries += heldBefore;
                    waitTries += sup->throttleHeld();
                    // --faulty-waitsent: the server before the stated wait was held, which took the server's prompt
                    // as the person's while only that wait was ahead.
                    const bool asPerson = sentFault || (waitSentFault && sup->throttleHeld() && !sup->outHeld());
                    if (sup->phase() == Phase::Idle && rng.below(2) == 0) {
                        take(sup->message(Wake{"agents finished"}, now), wasOut);
                    } else {
                        take(sup->prompt("bus " + std::to_string(k % 10), now, asPerson), wasOut);
                    }
                    settle();
                    if (heldBefore && sup->state().openTurn != 0) ++sent;
                }
                break;
            case 8:
                // The reset time the harness gave, or the provider's stated wait, comes: the sooner of the two ahead.
                if (sup->creditsHeld()) {
                    std::uint64_t at = 0;
                    if (sup->outHeld()) at = sup->credits().resetAt;
                    if (sup->throttleHeld() && (at == 0 || sup->throttledUntil() < at)) at = sup->throttledUntil();
                    gWall = at * 1000;
                    ++resets;
                }
                break;
            case 9:
                // The session's account changes while nothing runs: the person's /select (pinned) or the server's
                // rotation (automatic). --faulty-switch: Supervisor::setAccount before the fix, which kept the old
                // account's credits, the limit's hold on starting and its red.
                if (idle()) {
                    const Supervisor::Snapshot before = sup->snapshot();
                    account = account == "first" ? "second" : "first";
                    automatic = rng.below(2) == 0;
                    ++switches;
                    switchesOut += wasOut;
                    take(sup->setAccount(account, now, automatic), wasOut);
                    if (switchFault)
                        adoptChanged([&](Supervisor::Snapshot& s) {
                            s.creditsShown = before.creditsShown;
                            s.creditsReported = before.creditsReported;
                            s.creditsAccount = before.creditsAccount;
                            s.held = before.held;
                            s.turnErrored = before.turnErrored;
                        });
                    settle();
                    bubbles = sup->credits().out ? 1 : 0;
                }
                break;
            case 10:
                if (open != 0) {
                    // A rate limit or an overload, after the harness's own retries: sometimes with a wait the
                    // provider stated, ahead of the clock or (rarely) already passed. Nothing is retried for it.
                    std::optional<std::uint64_t> wait;
                    const std::size_t kind = rng.below(4);
                    if (kind < 2) wait = gWall / 1000 + 30 + rng.below(300);
                    else if (kind == 2) wait = gWall / 1000 - 1;
                    take(sup->message(Error{"too many requests", "wait", open, ErrorCode::RateLimit, wait}, now),
                         wasOut);
                    take(sup->message(Done{open, Outcome::Error, std::nullopt, std::nullopt}, now), wasOut);
                    ++throttles;
                }
                break;
            default:
                if (open != 0) {
                    take(sup->stop(now), wasOut);
                    take(sup->message(Done{open, Outcome::Stopped, std::nullopt, std::nullopt}, now), wasOut);
                } else if (idle() && rng.below(3) == 0) {
                    const sync::DriverState durable = sup->state();
                    sup.reset();
                    sup.emplace(config(account, automatic), durable, now, &o);
                    settle();
                    bubbles = sup->credits().out ? 1 : 0;
                    ++restarts;
                }
                break;
        }
        if (!sup->credits().out) givenAt = 0;     // the credits back, a restart or a switch: no time given since
        trace.push_back(record());
        // A faulty walk stops once its bug shows: the counters stay within the spec's small bounds.
        const bool faulty = stack || said || stays || sentFault || lost || switchFault || waitSentFault;
        if (faulty && (bubbles > 1 || told > 0 || sent > 0 || (bubbles > 0) != sup->credits().out ||
                       (sup->credits().out && (resetName(sup->credits().resetAt) != std::string(resetName(givenAt)) ||
                                               sup->credits().account != account)))) break;
    }
    std::ofstream out(args[2]);
    if (!out) {
        std::fprintf(stderr, "credits_walk: cannot write %s\n", args[2]);
        return 2;
    }
    out << "---- MODULE OutOfCreditsTraceData ----\n";
    out << "\\* Written by tests/server/credits_walk: seed " << seed << ", " << steps << " steps"
        << (stack ? ", faulty-stack" : "") << (said ? ", faulty-said" : "") << (stays ? ", faulty-stays" : "")
        << (sentFault ? ", faulty-sent" : "") << (lost ? ", faulty-lost" : "")
        << (switchFault ? ", faulty-switch" : "") << (waitSentFault ? ", faulty-waitsent" : "") << ".\n";
    out << "EXTENDS TLC\nTrace == <<\n";
    for (std::size_t i = 0; i < trace.size(); ++i) out << "  " << trace[i] << (i + 1 < trace.size() ? ",\n" : "\n");
    out << ">>\n====\n";
    std::printf("credits_walk: %zu records, %d limits (%d while out, %d keeping a known time with none given), %d "
        "answered, %d restarts, %d server turns held, %d resets, %d switches (%d while out), %d limits holding "
        "starting, %d throttles, %d server turns tried while a stated wait was ahead\n", trace.size(), limits,
        outLimits, kept, answers, restarts, heldTries, resets, switches, switchesOut, blocked, throttles, waitTries);
    // A walk that never runs out, checks while out, comes back, restarts, holds a turn of the server's, sees a reset
    // time come or a stated wait hold checks too little: say so loudly.
    if (!(stack || said || stays || sentFault || lost || switchFault || waitSentFault) && steps >= 500 &&
        (limits == 0 || outLimits == 0 || answers == 0 || restarts == 0 || heldTries == 0 || resets == 0 ||
         kept == 0 || switchesOut == 0 || blocked == 0 || throttles == 0 || waitTries == 0)) {
        std::fprintf(stderr, "credits_walk: the walk reached too little (limits %d, while out %d, kept %d, answered "
            "%d, restarts %d, held %d, resets %d, switches while out %d, holding starting %d, throttles %d, waits "
            "%d)\n", limits, outLimits, kept, answers, restarts, heldTries, resets, switchesOut, blocked, throttles,
            waitTries);
        return 1;
    }
    return 0;
}
