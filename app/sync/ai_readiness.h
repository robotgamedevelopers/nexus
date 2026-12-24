// Carried from v1.0.80 src/server/ai_readiness.h (the book as it was; only the words of a verdict are now facts, which
// scripts/views/ai_readiness.star words).
//
// Whether each AI can run, as the server shows it: the book of the health check's verdicts (app/engine/ai_checks.h runs
// the checks). Its states and steps are models/AppAiReadiness.tla, bound to this code by the trace of
// app/sync/tests/ai_readiness_walk.cpp (AppAiReadinessTrace.tla).
//
// Each AI the server holds is Unknown until its first check, Checking while a check it must wait for runs, then Ready
// or NotReady with the reason and the fix (or Unknown again, with why, for a driver too old to be checked). Any change the server can see to what a check looks at (the AI added, its
// entry in ais.json or the drivers file, its account, a sign-in or sign-out) is a change: its generation moves on, it
// shows Checking at once, and a check starts. A verdict is taken only from a check started at the AI's present
// generation; one started before a change is dropped, and the AI is checked again (ReadyTruthful: an AI never shows
// Ready on a check that looked at what was there before the change). What the server cannot see change (a macOS
// privacy grant given or taken back, a volume mounted) is caught by rechecking: an AI not ready every
// kNotReadyRecheckMs, a ready one every kReadyRecheckMs; a recheck leaves what shows until its verdict comes.
//
// A check that reaches the provider (Muse: a real session; the step kProviderCheck) runs only once per event that
// could change its answer (models/AppAiReadiness.tla ContactsOnEvents; the owner, 2026-11-30: "I'd like to use use the
// account ethically, without attempting to circumvent any limits or try to put any additional load onto
// anthropic's services."): the AI added (a server start too), a change the server sees (a sign-in or sign-out, the
// drivers file, its entry, check-ais), the person's prompt to an AI shown not ready (prompted), and a recheck while
// the last such check stopped at a local problem before the provider's step, which stops there again unless the
// problem is gone. Any other recheck is shallow (AiCheckTicket::deep false): it looks at what is local, and the provider's
// answer the last deep check gave stands. A refusal the provider starts on its own is met by the next turn.
//
// Pure: no clock (time is an argument), no processes, no files.

#pragma once

#include "ai_info.h"

#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace nexus::app::sync {

// How often an AI not ready is checked again, for what the server cannot see change: a privacy grant given in System
// Settings, a volume mounted, a binary installed. A judgement, not measured: a person who has just given the grant
// looks back within half a minute, and a check costs one short process.
constexpr std::uint64_t kNotReadyRecheckMs = 30 * 1000;
// How often a ready AI is checked again, for a grant taken back or a binary removed. A judgement: a driver start that
// fails says so in its session as well, so this only spares a person the failed first prompt.
constexpr std::uint64_t kReadyRecheckMs = 15 * 60 * 1000;

// The check step a driver names when the provider refused what the check asked of it there (Muse: session/start).
inline constexpr char kProviderCheck[] = "session";

// What a check found: whether the AI can run, and what stopped it as facts (AiReadyCause: its `check` names what
// failed). A Ready verdict has no cause.
struct AiVerdict {
    AiReadiness state = AiReadiness::Unknown;
    AiReadyCause cause;
    bool operator==(const AiVerdict& o) const { return state == o.state && cause == o.cause; }
    bool operator!=(const AiVerdict& o) const { return !(*this == o); }
};

// A check started: for `ai`, at its generation then. Its verdict is taken only while that is still the AI's.
struct AiCheckTicket {
    std::string ai;
    std::uint64_t generation = 0;
    bool deep = false;      // it may reach the provider: the driver is started with --check-provider
    bool operator==(const AiCheckTicket& o) const {
        return ai == o.ai && generation == o.generation && deep == o.deep;
    }
};

class ReadinessBook {
public:
    struct Entry {
        AiReadiness shown = AiReadiness::Unknown;
        AiVerdict verdict;                    // the last verdict taken (its state is `shown` once one is)
        std::uint64_t generation = 0;       // the book's serial when it was added or last changed: never reused, so
                                            // a check of an AI taken out and put back is never taken as the new one's
        bool running = false;               // a check runs
        std::uint64_t runGeneration = 0;    // with running: the generation it started at
        bool wanted = true;                 // a check should start (a change, a recheck's time, or asked)
        std::uint64_t recheckAt = 0;               // with a verdict: when the next recheck is due
        bool judged = false;                // a verdict was taken since it was added
        bool deepWanted = true;             // the check wanted may reach the provider (an event asked for it)
        bool runDeep = false;               // with running: the check may reach the provider
        bool reached = false;               // the last deep check taken got as far as the provider's step
        std::optional<AiVerdict> provider;    // with reached: the provider's refusal it found, which stands
    };

    // Test-only broken book for the reversed witness (models/witnesses/WReadyStale): it takes a verdict whatever
    // generation its check started at.
    // TimedSession: every recheck may reach the provider (models/witnesses/WReadyTimedSession).
    enum class Fault { None, TakesStale, TimedSession };
    Fault fault = Fault::None;
    // How often an AI not ready, and one ready, is checked again from its next verdict on (policy server_limits).
    std::uint64_t notReadyRecheckMs = kNotReadyRecheckMs;
    std::uint64_t readyRecheckMs = kReadyRecheckMs;

    // The AIs the server holds now: one not held before is added, Unknown, and wanted; one no longer held is dropped
    // (a check of it still running is dropped when its verdict comes).
    void track(const std::vector<std::string>& ais);
    // Something a check of `ai` looks at changed: it shows Checking, and a check is wanted (models AppAiReadiness Change).
    void changed(const std::string& ai);
    // Every AI checked again now, as a change (`nexus-server check-ais`).
    void changedAll();
    // The checks to start now, at most `room`: each AI wanted with none running, in name order. Each is marked running
    // at its generation, and shows Checking if it has had no verdict yet (models AppAiReadiness Start).
    std::vector<AiCheckTicket> due(std::size_t room);
    // A check's verdict. Taken only when its ticket's generation is still the AI's: it then shows the verdict, and its
    // next recheck is set from `now`. Otherwise it is dropped and a check is wanted again (models AppAiReadiness Finish).
    // True when what shows changed.
    bool finish(const AiCheckTicket& ticket, const AiVerdict& verdict, std::uint64_t now);
    // The rechecks whose time has come are wanted (models AppAiReadiness Recheck), and named. What shows stays until the
    // verdict.
    std::vector<std::string> tick(std::uint64_t now);
    // The person prompted `ai`: shown not ready, it is checked again as far as the provider (models AppAiReadiness
    // Prompt). True when a check is wanted.
    bool prompted(const std::string& ai);

    const std::map<std::string, Entry>& entries() const { return entries_; }
    const Entry* find(const std::string& ai) const;
    // Whether any AI shows Checking, or has had no verdict yet: a verdict it must wait for has not come.
    bool settling() const;

private:
    std::map<std::string, Entry> entries_;
    std::uint64_t serial_ = 0;
};

} // namespace nexus::app::sync
