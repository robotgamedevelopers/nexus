// One supervised nova-bus hook per configured inbox. Only the hook's own process group
// can deliver on its private Unix socket. A hook acknowledges after flushed() replies.
#pragma once

#include <chrono>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <poll.h>
#include <string>
#include <sys/types.h>
#include <unistd.h>
#include <utility>
#include <vector>

#include "policy/timers.h"

namespace nexus::server {

// A body staged to disk as it arrived (server/bus_frame.h): a private file already unlinked, so reached only through
// this descriptor, closed by its last holder (the frame's message, a writer copying it into place).
struct BusBodyFile {
    BusBodyFile(int descriptor, std::uint64_t bytes) : fd(descriptor), size(bytes) {}
    ~BusBodyFile() { if (fd >= 0) ::close(fd); }
    BusBodyFile(const BusBodyFile&) = delete;
    BusBodyFile& operator=(const BusBodyFile&) = delete;
    int fd;
    std::uint64_t size;
};

struct BusMessage {
    std::string id, from, replyTo, subject, body;
    // A body longer than kBusInlineBytes is in this file, never in memory, and body is then empty.
    std::shared_ptr<const BusBodyFile> bodyFile = {};
    std::uint64_t bodySize() const { return bodyFile ? bodyFile->size : body.size(); }
};

enum class BusAccept { Retry, Wait, Admit };

// When one inbox's claim of its name (nova-bus's HOOK OK) runs the AI's rehook (models/SprintHook.tla Claim, Admit,
// RehookOnlyOnLiveHook). An inbox whose last delivery was refused (an account out of credits or signed out) ends its
// hook by design at each delivery and is started again on the refusal's backoff, up to 30 s: each new hook claims the
// name and exits before the rehook reads the bus, so a rehook at each claim was refused every time, and logged, twice a
// minute for each such AI for as long as its account stayed refused (Studio, 2026-12-03: emma signed out, aurora out of
// credits). The claim is held instead: said once, and run when the inbox next takes a delivery, on a hook that stays.
class BusClaimGate {
public:
    enum class Claim { Run, Hold, HoldSaid };
    // A hook claimed the name; refused: the inbox's last delivery was refused. Run: run the rehook now. HoldSaid: held,
    // the first time in this run of refusals (say so). Hold: held, already said.
    Claim claimed(bool refused) {
        if (!refused) {
            held_ = false;
            return Claim::Run;
        }
        if (held_) return Claim::Hold;
        held_ = true;
        return Claim::HoldSaid;
    }
    // The inbox took a delivery: true when a held claim's rehook runs now.
    bool admitted() { return std::exchange(held_, false); }
    bool held() const { return held_; }

private:
    bool held_ = false;
};

class BusListeners {
public:
    using Accept = std::function<BusAccept(const std::string&, const BusMessage&)>;
    BusListeners(std::string home, std::string self, std::function<void(const std::string&)> report);
    ~BusListeners();
    BusListeners(const BusListeners&) = delete;
    BusListeners& operator=(const BusListeners&) = delete;

    // Set at server startup, before the first hook. Empty uses the installed nova-secrets and nova-bus.
    void setLauncher(const std::string& path) { launcher_ = path; }
    // Set at server startup, before the first hook: the directory, borrowed, where a body past kBusInlineBytes is
    // staged as it arrives (server/bus_frame.h): the server's own, so on its disk. Unset, each hook's private one.
    void setStagingDir(int dirFd) { stagingDir_ = dirFd; }
    // Set at server startup, before the first hook: the server's bus-names (server/home.h). Prefixed, each inbox is
    // hooked as nexus/<name> with --nexus-server (sync/bus_peer.h outsideBusAs), and only while the server's mark is in
    // place (busNamesMarkProblem); a hook whose nova-bus does not take --nexus-server, or refuses it, is reported once
    // and not started again until that nova-bus, or the mark, changes: never a silent retry.
    void setPrefixedNames(bool prefixed) { prefixed_ = prefixed; }
    // One plain line for the server's status: the names the inboxes are hooked by, and what stops them, if anything.
    std::string namesStatus() const;
    // The registry grants each enabled inbox access to one loopback Redis address.
    void configure(const std::map<std::string, std::string>& inboxAddresses);
    std::vector<pollfd> fds() const;
    int waitMs() const;
    // Called in Apply. Wait keeps the parsed message for the next pass. Admit requires
    // a durable receipt keyed by (inbox, message id), written before flushed().
    bool serve(const Accept& accept);
    // Called after the batch's durable flush. A refused or disconnected helper retries through nova-bus.
    void flushed();
    // Every hook asked to release its inbox (SIGTERM: nova-bus deletes its presence key in Redis and exits 0), then
    // waited for until each has exited, or killed past the release wait (reported). The listeners hold no hook after.
    // The server's stop calls it before the services end, the bus's Redis among them (endBusThenServices), and a swap
    // before its exec, so the next server's hook claims each inbox at once (models/BusRelease.tla).
    void release();
    // A test seam: the release wait (5 s unless set).
    void setReleaseWait(std::chrono::steady_clock::duration wait) { releaseWait_ = wait; }
    // How long the restart waits after the `refusals`th refusal in a row: 1 s, doubling to 32 s, never past `cap`.
    // serve's one decision of it, public so a test reads the schedule itself and not the jitter of a hook's start.
    static std::chrono::steady_clock::duration refusedRetryAfter(int refusals, std::chrono::steady_clock::duration cap);
    // The policy's timers (policy/limits.h bus_*): the restart wait after a hook exits, its cap while an inbox keeps
    // refusing, the listener's deadline for one delivery, and the release wait. From the next decision on.
    void setTiming(std::chrono::milliseconds retry, std::chrono::milliseconds refusedRetryCap,
                   std::chrono::milliseconds deliveryTimeout, std::chrono::milliseconds releaseWait) {
        retry_ = retry;
        refusedRetryCap_ = refusedRetryCap;
        deliveryTimeout_ = deliveryTimeout;
        releaseWait_ = releaseWait;
    }
    // A test seam: serve's look at whether a hook's process still runs, given waitid's answer, which the check may
    // replace (a test's: an exit seen a moment late, as when the hook exits just after a look).
    void setRunningCheck(std::function<bool(pid_t, bool)> check) { runningCheck_ = std::move(check); }
    // Called with an inbox's name each time a hook started for it claims the name (nova-bus's HOOK OK: once per hook
    // process, not on a reconnect). Its bus session id is new then, so the sprint hook the AI made on the one before is
    // no longer current; BusInbox runs the AI's rehook (server/bus_sprint.h SprintDesk::rehook).
    // A hook started again after its inbox refused a delivery holds its claim (BusClaimGate): claimed is called when
    // that inbox next takes a delivery, not at each restart.
    void setClaimed(std::function<void(const std::string&)> claimed) { claimed_ = std::move(claimed); }

private:
    struct Hook;
    std::string home_, self_, launcher_;
    bool prefixed_ = false;
    int stagingDir_ = -1;
    std::string markReported_;   // the mark's problem last reported, so that it is said once
    std::function<void(const std::string&)> report_;
    std::map<std::string, std::unique_ptr<Hook>> hooks_;
    std::vector<std::unique_ptr<Hook>> stopping_;
    std::chrono::steady_clock::duration releaseWait_ = std::chrono::milliseconds(policy::kDefaultTimers.busReleaseWaitMs);
    std::chrono::steady_clock::duration retry_ = std::chrono::milliseconds(policy::kDefaultTimers.busRetryMs);
    std::chrono::steady_clock::duration refusedRetryCap_ = std::chrono::milliseconds(policy::kDefaultTimers.busRefusedRetryCapMs);
    std::chrono::steady_clock::duration deliveryTimeout_ = std::chrono::milliseconds(policy::kDefaultTimers.busDeliveryTimeoutMs);
    std::function<bool(pid_t, bool)> runningCheck_;
    std::function<void(const std::string&)> claimed_;
    void reapStopped();
    void park(Hook& hook, const std::string& name);
    void claim(Hook& hook, const std::string& name);
};

// Where the Nexus server's mark is: ~/.config/nova-bus/nexus-server under home. nova-bus takes --nexus-server, and so
// acts as nexus/<name>, only for a process that reads it: a regular file of this login's, mode 0600, in a folder only
// this login writes. The deploy creates it; the server never does (it touches only its own folders and temporary ones).
std::string busNamesMarkPath(const std::string& home);
// Empty when the mark is in place; else what is wrong with it, in plain words that name it and say who creates it.
std::string busNamesMarkProblem(const std::string& home);

// The end of a server's bus, in its order (models/BusRelease.tla): every hook released and waited for (release), and
// only then stopServices, which ends the server's services. The bus's Redis may be one of them (on the studio it is):
// a hook asked to release after its Redis has gone cannot delete its presence key, which then outlives the server by
// its 30 s TTL, and the next server's hook waits that out (studio, 2026-11-30: "another hook holds this inbox").
void endBusThenServices(BusListeners& bus, const std::function<void()>& stopServices);

// Mode of the server executable invoked by nova-bus hook --exec, with the escaped message line on stdin.
int busDeliver(const std::string& socketPath);

// The send and receive buffers of each end of a delivery's socket. macOS gives a local stream socket 8 KiB each way,
// so a 33 MiB body crossed in over 4,000 hand-offs between the helper and the server, each waiting for the scheduler;
// on a loaded Mac that passed nova-bus's 8 s --exec deadline and the message was never delivered (CI, 2026-12-03,
// bus_listener_functional on the Studio). With these a whole stage buffer, and many more, crosses per hand-off.
inline constexpr int kBusSocketBuffer = 1024 * 1024;
// Asks for kBusSocketBuffer each way on fd (Linux caps it at its own maximum, well above what is needed); false, with
// errno, when the system refuses or leaves either buffer below one stage buffer (kBusStageBuffer, server/bus_frame.h).
bool widenBusSocket(int fd);

} // namespace nexus::server
