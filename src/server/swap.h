// The swap (docs/builds.md, "The swap"; models/handover/Handover.tla SrvSwap, Swappable): a running nexus-server
// replaces its own build in place by exec, at a swap point, so that nothing it runs ends. The server's loop
// (server.cpp) does the steps; these are its decisions and its few OS calls, apart so the unit tests reach them.
//
// `swap <hash>` on the control socket: the target is checked at once (placed, whole, tested, and its formats file
// states server-swap at a version that reads what this build writes: takesSwap), and refused with ERROR and the
// reason otherwise, and the server drains instead, exactly as `drain` would have it. Accepted, the server is not
// draining (it does not exit at a quiet point, and `status` does not say draining) but swapping: at the end of each
// round of its loop it asks swapVerdict, and at a swap point (swapPoint says none of its blocks holds) it execs the
// target; with no swap point by the deadline (the drain's limit from the request) the swap is given up and the server
// drains instead (Handover.tla DrainStep, SrvSwap).

#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "server/build_manifest.h"
#include "server/swap_format.h"

namespace nexus::server {

struct SwapRecord;

// Whether a build stating `formats` adopts the swap record of the requested version: it states
// server-swap at that version or later (a build reads every version of a format up to the one it writes:
// build_manifest.h Format). A build that states none was
// made before the swap: its image would leave the drivers it was handed running unowned beside new ones
// (NoOrphanDriver, witness HSwapToOlder), so it is never swapped to.
bool takesSwap(const builds::Formats& formats, std::uint32_t version = kSwapRecordVersion);

// The binary a refused swap goes back to (`binary`, as the record names it), checked: it is the nexus-server of the placed
// build `from` the record says it came from, and that build checks whole (builds::checkBuild). Anything else is
// never exec'd: a record names only the build it came from, never a program of its own choosing. False with why.
bool swapBackBinary(const std::string& serverDir, const std::string& from, const std::string& binary, std::string* why);

// The target of a swap taken earlier, checked again at its swap point just before the exec: swapTarget still holds
// for it (placed, whole by its hashes, tested, taking a swap) and its binary is the one the swap was asked with. A
// build pruned or changed since the request is found here, before anything is closed. False with why.
bool swapTargetStill(const std::string& serverDir, const std::string& runningBuild, const std::string& hash,
                     const std::string& binary, std::string* why, std::uint32_t version = kSwapRecordVersion);

// The build `hash` under `serverDir`/builds, checked for a swap to it from `runningBuild`: a build's hash, placed
// and whole (builds::checkBuild), tested, not the build running, taking a swap (takesSwap), and keeping the formats rule
// (builds::formatsRefusal: it reads what this program writes). True with the path of its nexus-server in `binary`;
// false with why.
bool swapTarget(const std::string& serverDir, const std::string& runningBuild, const std::string& hash,
                std::string* binary, std::string* why, std::uint32_t version = kSwapRecordVersion);

// The swap pending once `swap <hash>` has been answered (audit SWAP-16): the latest ask decides. Accepted (`binary` not
// empty), its target replaces any pending one; refused (`binary` empty), any pending one is given up too, so the server
// drains as its answer says and never execs a target asked before. True when a pending swap was given up.
bool askSwap(std::string* pendingTarget, std::string* pendingBinary, const std::string& hash, const std::string& binary);

// What the server is at the end of a round of its loop, for its swap point.
struct SwapPoint {
    std::string drivers;        // Drivers::swappable's why: empty at a swap point for the drivers
    bool secretOpen = false;    // a secret request is open (its asker waits on the dialog)
    bool secretHeld = false;    // a pasted value is held, its file not written yet (one chance: never dropped)
    bool signInRunning = false; // a sign-in's process runs, one being cancelled included
    bool usageRunning = false;  // a usage refresh's command runs on a thread of this process
    bool stopsQueued = false;   // a `stop-turn` taken and not yet applied
    bool lockHeld = true;       // the store's lock is held on a descriptor that can be handed on
    bool pushRunning = false;   // a config push's child runs (the record does not carry it)
    bool harnessStepRunning = false;   // a harness's check or update runs (its pin is in memory; harness_update.h)
    bool stopping = false;      // a stop was taken (`stop`, a handover's stop, a signal): the server ends
};
// Why this is not a swap point (empty when it is). Nothing the server holds that the exec would drop is ever
// dropped by it, and a stop is never overridden by it (models/SwapPoint.tla ExecDropsNothing, StopWins).
std::string swapPointRefusal(const SwapPoint& point);

enum class SwapVerdict {
    None,       // no swap asked
    Wait,       // asked, and no swap point yet
    Swap,       // asked, at a swap point: exec the target
    Abandon,    // asked, and its deadline passed with no swap point: given up, and the server drains instead
};
// `late`: the swap's deadline (the drain's limit from the request) has passed. A swap point wins over a deadline passed.
SwapVerdict swapVerdict(bool asked, bool late, bool atPoint);

// The descriptors a record names, each checked open and of its kind: the store's lock and the server's directory
// directories, each driver's pipes FIFOs, each service's lifetime socket a socket. False, with which and why.
bool checkSwapDescriptors(const SwapRecord& record, std::string* why);

// Close-on-exec set (`on`) or cleared on each of `fds`. False, with which and why, at the first that fails.
bool closeOnExec(const std::vector<int>& fds, bool on, std::string* why);

// The record's text in a file of its own, made in `dir` and removed from it at once (only the descriptor names it),
// read from its start: its descriptor, not close-on-exec, or -1 with why.
int writeSwapFile(const std::string& dir, const std::string& text, std::string* why);

// The whole of the file at `fd`, from its start. False, with why.
bool readSwapFile(int fd, std::string* text, std::string* why);

// The command line a swap execs: `<binary> serve --dir <dir> --swap <fd>`, and `--swap-back` for the image exec'd back.
// A binary not named nexus-server (the one program's own executable, as a record's `binary` is: Server::paths_.self)
// gets the server word first, `<binary> server serve ...`, so it runs as the server and never as the window
// (launch_mode.h, docs/builds.md "One program").
std::vector<std::string> swapArgv(const std::string& binary, const std::string& dir, int fd, bool back);

// Execs `argv` with this process's environment. Returns only when the exec failed, with why.
void execSwap(const std::vector<std::string>& argv, std::string* why);

} // namespace nexus::server
