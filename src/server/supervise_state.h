// Durable supervision state in `<server dir>/supervise/` (docs/builds.md; models/supervision/Supervision.tla):
//   supervise/stopped  atomic marker created by `nexus-server stop` / `Reap(0)` and cleared only by `--start` or a
//                      handover's start, so nothing else clobbers an intentional stop
//
// Older builds also kept `supervise/state` (crash counts, a halt, builds shunned after a rollback) and
// `supervise/picked`. Nothing reads them now; the supervisor removes them under its lock, so a build put back by hand
// (`nexus-server install <hash>`) that still reads them starts clean (Glenn, 2026-12-01: "i never asked for rollback").

#pragma once

#include "store/fs.h"

#include <string>

namespace nexus::server::supervision {

inline const char* const kSuperviseDir = "supervise";
inline const char* const kStoppedFile = "stopped";
inline const char* const kStoppedTmpPrefix = ".stopped-";
// The records older builds kept, and the prefixes of their interrupted writes: removed under the supervise lock.
inline const char* const kOlderRecords[] = {"state", "picked"};
inline const char* const kOlderTmpPrefixes[] = {".state-", ".picked-"};

store::Status writeStoppedMarker(store::Fs& fs, const std::string& superviseDir);
store::Status clearStoppedMarker(store::Fs& fs, const std::string& superviseDir);
bool hasStoppedMarker(store::Fs& fs, const std::string& superviseDir);

// Cross-process updates under `<superviseDir>` when `superviseDir` already exists:
//   - noteIntentionalStop: writes `supervise/stopped` atomically.
//   - noteHandoverStart: clears `supervise/stopped` before a handover or resume starts a build: an explicit start
//     overrides an earlier stop, so the supervisor the start is handed to does start it (models/handover/Handover.tla
//     StartStep, HInterruptMarksStopped).
store::Status noteIntentionalStop(store::Fs& fs, const std::string& superviseDir);
store::Status noteHandoverStart(store::Fs& fs, const std::string& superviseDir);

// Whether an intentional stop (`supervise/stopped`) keeps the supervisor from starting a server. Never while a handover
// is unfinished (`handover/state` present): that handover asked for a server, and the supervisor resumes it and clears
// the marker (Handover.tla SupStart, ServingOrRestarting). The one rule supervision.cpp and the trace walks share.
bool stopHolds(bool stopped, bool handoverUnfinished);
void noteIntentionalStopAt(const std::string& superviseDir);
void noteIntentionalStop(const std::string& serverDir);

} // namespace nexus::server::supervision
