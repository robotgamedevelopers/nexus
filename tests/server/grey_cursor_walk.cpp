// The state cursor's walk, for GreyCursorTrace.tla: the real driver supervisor (src/server/supervisor.h), what the
// window holds of what it shows (sync::cursorFrom, src/sync/client.h) and how the window draws it (cursorLook,
// src/cursor.h), driven by a seeded random walk: the person's prompts, choices and stops, a driver's hello, its turns
// ending well, in an error or at a model limit, its exit, the server restarting, and the link heard, quiet or lost.
// No real time, no process, no socket: the driver's lines are given to the supervisor as messages, the clock is made up.
//
//   grey_cursor_walk <seed> <steps> <out.tla> [--faulty-limit-idle | --faulty-lost-solid]
//
// Writes GreyCursorTraceData.tla: one record per step, the state after it. --faulty-limit-idle records the activity of
// the server before #237 (work held behind a model limit shown idle once the turn's error is forgotten);
// --faulty-lost-solid the look of the window before #238 (Lost drawn as the idle grey). TLC rejects both.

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
    c.account = "first";        // a payer, so a model limit saves the interrupted work (Supervisor::message)
    c.autoAccount = false;
    // No recovery of a broken session: GreyCursor.tla leaves it to Supervisor.tla (Recover, RedOnlyAfterRepeats), where
    // a turn's error that owes one shows busy until it runs.
    c.maxRecoveries = 0;
    return c;
}

const char* activityName(sync::Activity a) {
    switch (a) {
        case sync::Activity::Idle: return "idle";
        case sync::Activity::Busy: return "busy";
        case sync::Activity::Working: return "working";
        case sync::Activity::Down: return "down";
    }
    return "?";
}

const char* cursorName(CursorState c) {
    switch (c) {
        case CursorState::Idle: return "idle";
        case CursorState::Busy: return "busy";
        case CursorState::Working: return "working";
        case CursorState::Down: return "down";
        case CursorState::CreditsCheck: return "creditscheck";  // never here: this walk runs no usage limit
        case CursorState::Lost: return "lost";
        case CursorState::None: return "none";
    }
    return "?";
}

const char* lookName(CursorLook l) {
    switch (l) {
        case CursorLook::Grey: return "grey";
        case CursorLook::Pulse: return "pulse";
        case CursorLook::Red: return "red";
        case CursorLook::RedPulse: return "redpulse";  // never here: this walk runs no usage limit
        case CursorLook::Outline: return "outline";
        case CursorLook::None: return "none";
    }
    return "?";
}

std::string flag(bool b) { return b ? "TRUE" : "FALSE"; }

enum class Link { Live, Quiet, Lost };

} // namespace

int main(int argc, char** argv) {
    bool faultyLimit = false, faultyLost = false;
    std::vector<const char*> args;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--faulty-limit-idle") == 0) faultyLimit = true;
        else if (std::strcmp(argv[i], "--faulty-lost-solid") == 0) faultyLost = true;
        else args.push_back(argv[i]);
    }
    if (args.size() != 3) {
        std::fprintf(stderr, "usage: grey_cursor_walk <seed> <steps> <out.tla> [--faulty-limit-idle | --faulty-lost-solid]\n");
        return 2;
    }
    const std::uint64_t seed = std::strtoull(args[0], nullptr, 10);
    const long steps = std::strtol(args[1], nullptr, 10);
    if (steps < 1) {
        std::fprintf(stderr, "grey_cursor_walk: steps must be at least 1\n");
        return 2;
    }
    Rng rng{seed};
    Millis now = 1000;
    Output o;
    std::optional<Supervisor> sup;
    sup.emplace(config(), sync::DriverState{}, now, &o);

    // The window's half.
    std::optional<sync::Activity> heard;
    bool heardStopped = false;
    Link link = Link::Lost;
    sync::LinkPhase lostPhase = sync::LinkPhase::Connecting;
    std::uint64_t lostMs = 0;

    const auto stopped = [&] {
        const auto& s = sup->state();
        return s.openTurn == 0 && s.waiting.empty() && s.continuationPrompt.empty() && !s.modelLimitPending &&
            sup->phase() != Phase::Starting;
    };
    const auto shown = [&] {
        sync::Activity a = sup->shownActivity();
        // The server before #237: held work fell through to idle once turnErrored was forgotten.
        if (faultyLimit && a == sync::Activity::Down && sup->state().modelLimitPending && !sup->turnErrored())
            a = sync::Activity::Idle;
        return a;
    };
    const auto cursor = [&] {
        const sync::Activity* held = heard ? &*heard : nullptr;
        switch (link) {
            case Link::Live: return sync::cursorFrom(sync::LinkPhase::Connected, 0, held);
            case Link::Quiet: return sync::cursorFrom(sync::LinkPhase::Connected, sync::kQuietMs / 2, held);
            case Link::Lost: return sync::cursorFrom(lostPhase, lostMs, held);
        }
        return CursorState::None;
    };
    const auto look = [&] {
        const CursorState c = cursor();
        // The window before #238 drew Lost as the idle grey; planted once a state was heard (the link lost after it, as
        // Aurora's was), so the trace starts and its first such step is no step of the spec.
        if (faultyLost && heard && c == CursorState::Lost) return CursorLook::Grey;
        return cursorLook(c);
    };
    const auto record = [&] {
        const auto& s = sup->state();
        std::ostringstream r;
        r << "[open |-> " << flag(s.openTurn != 0) << ", waiting |-> " << flag(!s.waiting.empty())
          << ", cont |-> " << flag(!s.continuationPrompt.empty()) << ", limit |-> " << flag(s.modelLimitPending)
          << ", errored |-> " << flag(sup->turnErrored()) << ", starting |-> " << flag(sup->phase() == Phase::Starting)
          << ", heard |-> \"" << (heard ? activityName(*heard) : "none") << "\", link |-> \""
          << (link == Link::Live ? "live" : link == Link::Quiet ? "quiet" : "lost") << "\", heardStopped |-> "
          << flag(heardStopped) << ", activity |-> \"" << activityName(shown()) << "\", cursor |-> \""
          << cursorName(cursor()) << "\", look |-> \"" << lookName(look()) << "\"]";
        return r.str();
    };

    std::vector<std::string> trace{record()};
    int limits = 0, restarts = 0, heardLimit = 0, losses = 0, quiets = 0;
    for (long k = 0; k < steps; ++k) {
        ++now;
        const auto& s = sup->state();
        const std::uint64_t open = s.openTurn;
        switch (rng.below(14)) {
            case 0: case 1:
                sup->prompt("p" + std::to_string(k % 10), now);
                break;
            case 2: case 3:
                if (sup->phase() == Phase::Starting) sup->message(Hello{1, "h"}, now);
                break;
            case 4:
                if (open != 0) sup->message(Done{open, Outcome::Ok, std::nullopt, std::nullopt}, now);
                break;
            case 5:
                if (open != 0) sup->message(Error{"it broke", "try again", open, ErrorCode::Harness}, now);
                break;
            case 6:
                if (open != 0 && !s.modelLimitPending) {
                    sup->message(Error{"model limit", "choose", open, ErrorCode::ModelLimit}, now);
                    limits += sup->state().modelLimitPending;
                }
                break;
            case 7:
                if (sup->phase() == Phase::Ending) sup->exited("exited", now);
                break;
            case 8:
                if (s.modelLimitPending) {
                    // The person chooses the fallback model (Hub::chooseModelLimit): the hold ends, and the work goes on.
                    sync::DriverState chosen = s;
                    chosen.modelLimitPending = false;
                    chosen.exhaustedAccounts.clear();
                    sup->acceptModelChoice(chosen);
                    sup->setOptions("fallback", "", now);
                }
                break;
            case 9:
                sup->stop(now);
                break;
            case 10:
                if (rng.below(3) == 0) {
                    const sync::DriverState durable = sup->state();
                    sup.reset();
                    sup.emplace(config(), durable, now, &o);
                    ++restarts;
                }
                break;
            case 11:
                heard = shown();
                heardStopped = stopped();
                heardLimit += heard == sync::Activity::Down && sup->state().modelLimitPending;
                link = Link::Live;
                break;
            case 12:
                if (link == Link::Live) { link = Link::Quiet; ++quiets; }
                break;
            default:
                if (link != Link::Lost) {
                    link = Link::Lost;
                    ++losses;
                    const std::size_t how = rng.below(3);
                    lostPhase = how == 0 ? sync::LinkPhase::Connected : how == 1 ? sync::LinkPhase::Connecting
                        : sync::LinkPhase::Failed;
                    lostMs = how == 0 ? sync::kQuietMs + rng.below(60000) : 0;
                }
                break;
        }
        trace.push_back(record());
    }
    std::ofstream out(args[2]);
    if (!out) {
        std::fprintf(stderr, "grey_cursor_walk: cannot write %s\n", args[2]);
        return 2;
    }
    out << "---- MODULE GreyCursorTraceData ----\n";
    out << "\\* Written by tests/server/grey_cursor_walk: seed " << seed << ", " << steps << " steps"
        << (faultyLimit ? ", faulty-limit-idle" : "") << (faultyLost ? ", faulty-lost-solid" : "") << ".\n";
    out << "EXTENDS TLC\nTrace == <<\n";
    for (std::size_t i = 0; i < trace.size(); ++i) out << "  " << trace[i] << (i + 1 < trace.size() ? ",\n" : "\n");
    out << ">>\n====\n";
    std::printf("grey_cursor_walk: %zu records, %d model limits, %d restarts, %d heard red at a limit, %d quiet, %d lost\n",
        trace.size(), limits, restarts, heardLimit, quiets, losses);
    // A walk that never reaches a limit, a restart or a lost link checks too little: say so loudly.
    if (steps >= 500 && (limits == 0 || restarts == 0 || losses == 0 || quiets == 0)) {
        std::fprintf(stderr, "grey_cursor_walk: the walk reached too little (limits %d, restarts %d, lost %d, quiet %d)\n",
            limits, restarts, losses, quiets);
        return 1;
    }
    return 0;
}
