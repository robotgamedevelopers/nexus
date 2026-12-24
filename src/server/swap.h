// The swap (docs/builds.md, "The swap"; models/handover/Handover.tla SrvSwap, Swappable): a running nexus-server
// replaces its own build in place by exec, at a swap point, so that nothing it runs ends. The server's loop
// (server.cpp) does the steps; these are its decisions and its few OS calls, apart so the unit tests reach them.
//
// `swap <hash>` on the control socket: the target is checked at once from its manifest (placed, tested, and its formats
// file states server-swap at a version that reads what this build writes: takesSwap; swapTargetAsked), and refused
// with ERROR and the reason otherwise, and the server drains instead, exactly as `drain` would have it. Its read-back
// (every byte hashed against the manifest) runs off the loop (SwapCheck), and the swap point waits for it whole; a
// damaged one gives the swap up and the server drains. Accepted, the server is not
// draining (it does not exit at a quiet point, and `status` does not say draining) but swapping: at the end of each
// round of its loop it asks swapVerdict, and at a swap point (swapPoint says none of its blocks holds) it execs the
// target; with no swap point by the deadline (the drain's limit from the request) the swap is given up and the server
// drains instead (Handover.tla DrainStep, SrvSwap).

#pragma once

#include <cstdint>
#include <functional>
#include <future>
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

// The target of a swap taken earlier, checked again at its swap point just before the exec, on the loop and so without
// reading its bytes (its read-back, SwapCheck, was whole before the swap point came): placed, every entry its manifest
// lists there with its kind, size and mode (builds::statBuild), tested, taking a swap, and its binary the one the swap
// was asked with. A build pruned or changed since the request is found here, before anything is closed. False with why.
bool swapTargetStill(const std::string& serverDir, const std::string& runningBuild, const std::string& hash,
                     const std::string& binary, std::string* why, std::uint32_t version = kSwapRecordVersion);

// The build `hash` under `serverDir`/builds, checked for a swap to it from `runningBuild`: a build's hash, placed
// and whole (builds::checkBuild), tested, not the build running, taking a swap (takesSwap), and keeping the formats rule
// (builds::formatsRefusal: it reads what this program writes). True with the path of its nexus-server in `binary`;
// false with why.
bool swapTarget(const std::string& serverDir, const std::string& runningBuild, const std::string& hash,
                std::string* binary, std::string* why, std::uint32_t version = kSwapRecordVersion);

// swapTarget less the read-back of the build's bytes: its manifest read (builds::readBuildManifest), never its files.
// What the server answers `swap <hash>` with, on its loop, at once; the read-back follows off the loop (SwapCheck).
bool swapTargetAsked(const std::string& serverDir, const std::string& runningBuild, const std::string& hash,
                     std::string* binary, std::string* why, std::uint32_t version = kSwapRecordVersion);

// The read-back of build `hash` under `serverDir`/builds (builds::checkBuild): empty when whole, else why not. Seconds
// for a build of a gigabyte: run by SwapCheck, never on the loop.
std::string swapReadBack(const std::string& serverDir, const std::string& hash);

// A swap target's read-back, run off the server's loop. On the studio, 2026-12-04, the read-back of a 1 GB build
// (11826 files hashed) ran inside the `swap` request, on the loop: the request's answer came after its asker had
// stopped reading, and every `status` probe and window waited behind it. Now the request is answered from the
// manifest at once (swapTargetAsked) and start hands the read-back to a thread; the loop looks (look, never waiting),
// its swap point waits while it runs (SwapPoint::targetChecking), and a damaged one gives the swap up
// (models/SwapPoint.tla ControlAnswered, ExecOnlyWhole).
class SwapCheck {
public:
    using ReadBack = std::function<std::string()>;                      // empty: whole; else why not
    using Spawn = std::function<std::future<std::string>(ReadBack)>;   // runs it off the loop
    enum class State { None, Running, Whole, Damaged };
    // Inline puts back the code before 2026-12-04: start runs the read-back itself, on the loop (the reversed witness,
    // swap_test `check` and swap_point_walk --faulty-inline). The server never sets it.
    enum class Fault { None, Inline };

    // With no custom spawn the detached worker owns the entire read-back. Capture all inputs by value.
    explicit SwapCheck(Spawn spawn = {}, Fault fault = Fault::None);
    // The latest ask wins. At most one worker reads a build and one request waits to replace it.
    void start(const std::string& target, ReadBack readBack);
    // Whether the read-back has ended, looked at without waiting: Running becomes Whole or Damaged.
    void look();
    // Set aside: the swap given up, refused or carried out. A read-back still running finishes alone, unread.
    void clear();
    State state() const { return state_; }
    const std::string& target() const { return target_; }
    const std::string& why() const { return why_; }

private:
    Spawn spawn_;
    Fault fault_;
    State state_ = State::None;
    std::string target_;
    std::string why_;
    std::future<std::string> running_;
    ReadBack queued_;  // if set, running_ belongs to a superseded ask and its result cannot be used
    void launch(ReadBack readBack);
};

// The swap pending once `swap <hash>` has been answered (audit SWAP-16): the latest ask decides. Accepted (`binary` not
// empty), its target replaces any pending one; refused (`binary` empty), any pending one is given up too, so the server
// drains as its answer says and never execs a target asked before. True when a pending swap was given up.
bool askSwap(std::string* pendingTarget, std::string* pendingBinary, const std::string& hash, const std::string& binary);

// The answer to `drain` while a swap may be pending: empty when the drain is taken; with a swap to `pendingTarget`
// pending, the `ERROR ...` line refusing it. A drain while swapping would leave the swap asked and the server draining at
// once (models/handover/Handover.tla SwapNotDraining), and the drain would win the race to its quiet point; the swap
// ends first (carried out, refused, or given up at its deadline, when the server drains by itself).
std::string drainRefusal(const std::string& pendingTarget);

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
    bool targetChecking = false;   // the target's read-back (SwapCheck) has not ended whole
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
