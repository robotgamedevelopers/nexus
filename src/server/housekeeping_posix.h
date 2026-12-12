// nexus keeps house: the real part (docs/housekeeping.md). The disk, the processes' working directories, open files and
// programs, and git, behind housekeeping::Fs; the run's process (`nexus-server housekeep-run`, which the server starts
// on its timer or when a disk runs low); and the two verbs a person or an AI uses: `housekeep` (a run now, or a dry
// run) and `housekeeping` (what the last run did).

#pragma once

#include <memory>
#include <string>
#include <vector>

#include "server/housekeeping.h"

namespace nexus::housekeeping {

// The real Fs. `busy` are more paths in use (what a live session or job owns, from the server); every process this
// user may look at counts too: its working directory, its open files and its program. When `roots` is non-empty,
// every filesystem lookup and deletion is anchored from the matching root without following symlinks below it.
std::unique_ptr<Fs> makePosixFs(std::vector<std::string> busy, std::vector<std::string> roots = {});

// The server policy's decide("housekeeping") (policy/rules/server/housekeeping.star): its context, and its answer read
// into settings, then floored. An answer that is not an object, or a field of the wrong kind, is refused with why: the
// caller then runs nothing (never more than the policy says).
struct PolicyContext {
    std::string home;
    std::vector<std::string> aiDirs;   // each AI's own directory on this machine
    std::vector<std::string> temp;     // the temporary directories (the process wall's)
};
std::string policyContext(const PolicyContext& context);
bool fromPolicy(const std::string& answer, const std::string& home, Settings* settings, std::string* why);

// The path as the file system resolves it (links followed), or empty when it cannot (hostRootsApart's `real`).
std::string resolvedPath(const std::string& path);

// The settings' host roots, apart from the AIs' directories (aiRoots, and `aiDirs`) and the temporary directories
// (temps, and `temps`), each resolved and case-folded (hostRootsApart); what is dropped goes to `dropped`. Both the
// server (on the policy's answer) and the run (on its arguments) apply it.
void keepHostRootsApart(Settings* settings, const std::vector<std::string>& aiDirs, const std::vector<std::string>& temps,
    std::vector<std::string>* dropped);

// Free space on the volume of each path (one entry per volume).
std::vector<Space> spaces(const std::vector<std::string>& paths);

// The files a run writes in the server's directory: one line per directory judged, appended (`housekeeping.log`),
// and the last run's summary with its lines, replaced whole (`housekeeping.status`).
inline constexpr const char* kLogName = "housekeeping.log";
inline constexpr const char* kStatusName = "housekeeping.status";

// `nexus-server housekeep-run <runArgs...> --dir DIR`: one run in this process, niced, writing DIR's two files. Exit 0
// when nothing failed, 1 when a removal failed, 2 for wrong arguments, 3 when its parent (the server that started it)
// went away first: the run never outlives what started it. `holdMs` (a test's seam alone, server/test_seams.h
// houseHoldMs; 0 in the shipped program) holds the run that long before it looks at anything.
int runMain(const std::vector<std::string>& args, const std::string& dir, std::uint64_t holdMs = 0);
// The flag by which the server names itself to its run (`--parent <pid>`), which the run watches.
inline constexpr const char* kParentFlag = "--parent";
// `nexus-server housekeeping`: prints DIR's status (what the last run did, and whether one runs now).
int statusMain(const std::string& dir);

} // namespace nexus::housekeeping
