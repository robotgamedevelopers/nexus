// Whether each AI can run, as the server shows it: the book of the health check's verdicts (server/ai_health.h runs
// the checks). Its states and steps are models/AIReadiness.tla, bound to this code by the trace of
// tests/model/readiness_walk.cpp (AIReadinessTrace.tla).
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
// Pure: no clock (time is an argument), no processes, no files.

#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

#include "server/supervisor.h"
#include "sync/sessions.h"

namespace nexus::server {

// How often an AI not ready is checked again, for what the server cannot see change: a privacy grant given in System
// Settings, a volume mounted, a binary installed. A judgement, not measured: a person who has just given the grant
// looks back within half a minute, and a check costs one short process.
constexpr Millis kNotReadyRecheckMs = 30 * 1000;
// How often a ready AI is checked again, for a grant taken back or a binary removed. A judgement: a driver start that
// fails says so in its session as well, so this only spares a person the failed first prompt.
constexpr Millis kReadyRecheckMs = 15 * 60 * 1000;

// What a check found: Ready, or NotReady with the plain reason and the one action that fixes it. `check` names what
// failed ("driver", "home", "cwd", "account", "limit", "harness", ...), for `check-ais` and the tests.
struct Verdict {
    sync::Readiness state = sync::Readiness::Unknown;
    std::string reason;
    std::string fix;
    std::string check;
    bool operator==(const Verdict&) const = default;
};

// A check started: for `ai`, at its generation then. Its verdict is taken only while that is still the AI's.
struct Ticket {
    std::string ai;
    std::uint64_t generation = 0;
    bool operator==(const Ticket&) const = default;
};

class ReadinessBook {
public:
    struct Entry {
        sync::Readiness shown = sync::Readiness::Unknown;
        Verdict verdict;                    // the last verdict taken (its state is `shown` once one is)
        std::uint64_t generation = 0;       // the book's serial when it was added or last changed: never reused, so
                                            // a check of an AI taken out and put back is never taken as the new one's
        bool running = false;               // a check runs
        std::uint64_t runGeneration = 0;    // with running: the generation it started at
        bool wanted = true;                 // a check should start (a change, a recheck's time, or asked)
        Millis recheckAt = 0;               // with a verdict: when the next recheck is due
        bool judged = false;                // a verdict was taken since it was added
    };

    // Test-only broken book for the reversed witness (models/witnesses/WReadyStale): it takes a verdict whatever
    // generation its check started at.
    enum class Fault { None, TakesStale };
    Fault fault = Fault::None;

    // The AIs the server holds now: one not held before is added, Unknown, and wanted; one no longer held is dropped
    // (a check of it still running is dropped when its verdict comes).
    void track(const std::vector<std::string>& ais);
    // Something a check of `ai` looks at changed: it shows Checking, and a check is wanted (models AIReadiness Change).
    void changed(const std::string& ai);
    // Every AI checked again now, as a change (`nexus-server check-ais`).
    void changedAll();
    // The checks to start now, at most `room`: each AI wanted with none running, in name order. Each is marked running
    // at its generation, and shows Checking if it has had no verdict yet (models AIReadiness Start).
    std::vector<Ticket> due(std::size_t room);
    // A check's verdict. Taken only when its ticket's generation is still the AI's: it then shows the verdict, and its
    // next recheck is set from `now`. Otherwise it is dropped and a check is wanted again (models AIReadiness Finish).
    // True when what shows changed.
    bool finish(const Ticket& ticket, const Verdict& verdict, Millis now);
    // The rechecks whose time has come are wanted (models AIReadiness Recheck), and named. What shows stays until the
    // verdict.
    std::vector<std::string> tick(Millis now);

    const std::map<std::string, Entry>& entries() const { return entries_; }
    const Entry* find(const std::string& ai) const;
    // Whether any AI shows Checking, or has had no verdict yet: a verdict it must wait for has not come.
    bool settling() const;

private:
    std::map<std::string, Entry> entries_;
    std::uint64_t serial_ = 0;
};

} // namespace nexus::server
