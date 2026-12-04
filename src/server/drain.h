// Drain (server/drain.h): how a running nexus-server reaches a quiet point before handing over to a placed build
// (docs/builds.md; models/handover/Handover.tla). Pure: no OS, no sockets, no clock.
//
// When `drain` is asked on the control socket, the server keeps serving its windows and letting its work run to its
// normal end: every open AI turn, any driver starting for one, and every background agent a session's driver reports
// (Drivers::busy). As soon as none runs, the server closes its control socket, ends its drivers cleanly, and exits with
// kDrainExit (EX_TEMPFAIL, 75), which a service restarts on the current build and which `handover` waits for. An
// upgrade never interrupts a working AI (docs/roadmap.sexp, t-takeover-no-interrupt): work still running once
// `limit_ms` (kDrainMs by default) has passed is not cut, the server withdraws the drain and serves on, and the
// handover that asked is deferred (Handover.tla `Withdraw`, `NeverCutsWork`).
//
// While draining, `status` still answers `SERVING` on its first line (so no starting server mistakes a draining one
// with open turns for dead: models/store/StoreLock.tla) and adds ` draining` to its second line (`build <hash>
// draining`). A withdrawn drain answers as a server never asked: a handover that asked tells withdrawn from not yet
// draining by having asked, and an older reader of `status` is never given a line it does not know.

#pragma once

#include <sys/types.h>

#include <cstdint>
#include <optional>
#include <string>

namespace nexus::server {

// Exit status of a server that finished draining: EX_TEMPFAIL, distinct from `stop` (0), failure (1), usage (2), and a
// stuck store lock (3). A supervisor restarts EX_TEMPFAIL on `current/bin/nexus-server`, while leaving `stop` (0)
// stopped.
constexpr int kDrainExit = 75;

// Default bound on how long a draining server waits for its work to end before it withdraws the drain (10 minutes).
constexpr std::uint64_t kDrainMs = 10 * 60 * 1000;

// A test seam: shortens a draining server's deadline (milliseconds), read only by the test build (server/test_seams.h)
// and the handover tests' own fake build; the shipped program never reads it.
constexpr const char* kDrainLimitVariable = "NEXUS_DRAIN_MS";

// What a server does at a pass of its loop: serve on, exit for the handover, or withdraw the drain.
enum class DrainVerdict { Serve, Exit, Withdraw };

// Handover.tla's SrvDrainExit and Withdraw: a draining server exits only at a quiet point (`busy` false: no open turn,
// no driver starting, no background agent), and one still holding work once its deadline has passed (`late`)
// withdraws the drain. It never exits while work runs.
DrainVerdict drainVerdict(bool draining, bool busy, bool late);

class Drain {
public:
    explicit Drain(std::uint64_t limit_ms = kDrainMs) : limit_ms_(limit_ms) {}

    // Marks the server draining from `now_ms`. A second request while draining keeps the first request's deadline; a
    // request after a withdrawal starts a new one.
    void request(std::uint64_t now_ms);
    bool draining() const { return draining_; }
    // Draining, and the deadline has passed.
    bool late(std::uint64_t now_ms) const { return draining_ && now_ms >= deadline_ms_; }
    // Draining from `now_ms` with a new deadline, whether or not it was: a swap given up drains as a drain asked then
    // would (docs/builds.md "The swap"; Handover.tla SrvSwap, its refused branch: draining, not late).
    void renew(std::uint64_t now_ms) {
        draining_ = true;
        deadline_ms_ = now_ms + limit_ms_;
    }
    // Not draining any more, whatever asked it: a swap accepted sets a drain aside, as Handover.tla's DrainStep does
    // (its Swappable branch: draining FALSE). A server swapping is not draining: it goes on serving everything a
    // draining server stops (the usage refresh, the bus listeners, the health check), so nothing it holds open keeps
    // its swap point away (the studio, 2026-11-30: a supervisor's drain, then a rollback's swap that never came).
    void setAside() { draining_ = false; }
    std::uint64_t limit() const { return limit_ms_; }
    // This pass's verdict (drainVerdict) for `busy` at `now_ms`; a withdrawal ends the draining.
    DrainVerdict step(bool busy, std::uint64_t now_ms);
    // Milliseconds remaining until the deadline, or nothing when not draining.
    std::optional<std::uint64_t> untilDeadline(std::uint64_t now_ms) const;

private:
    std::uint64_t limit_ms_ = kDrainMs;
    bool draining_ = false;
    std::uint64_t deadline_ms_ = 0;
};

// What `status` on the control socket tells a caller about the running server.
struct ServerSeen {
    bool serving = false;   // `status` answered `SERVING`
    bool legacy = false;    // `status` answered one line only (a server from before builds were placed)
    std::string build;      // the placed build hash, or "" for `build none` or `legacy`
    bool draining = false;  // the server has accepted `drain` and is finishing its open turns
    pid_t pid = 0;          // its process (`status`' third line), the same across a swap; 0 from a server before
                            // the swap, which takes none
    std::string swapping;   // the build it has been asked to swap to and has not yet (empty: none)
    bool held = false;      // not serving as far as this probe knows: it connected, and nothing answered `status`
                            // within the socket's timeout. A server whose loop is held (busy) holds its socket; one
                            // exec'ing or gone has none. Only a handover's probe sets it (handover.cpp).
};

// The second line of `status` on the control socket: `build <hash|none>`, with ` draining` appended while draining.
std::string statusBuildLine(const std::string& build, bool draining);

// Parses the reply to `status`: `first` is the first line, and `second` (present when `hasSecond`) is the second.
// Returns true and fills `out` when `first` is `SERVING` and `second` is absent (`legacy`) or well-formed.
bool parseStatusLines(const std::string& first, const std::string& second, bool hasSecond, ServerSeen* out);

// The third line of `status`, from a server that takes a swap: `pid <n>`, with ` swapping <hash>` appended while a swap
// it accepted is not yet carried out (docs/builds.md "The swap").
std::string statusPidLine(pid_t pid, const std::string& swapping);
// Reads that line into `out`'s pid and swapping. False, leaving them, for anything else.
bool parseStatusPid(const std::string& third, ServerSeen* out);

} // namespace nexus::server
