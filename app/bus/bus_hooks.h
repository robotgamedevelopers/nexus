// The bridge's inbound side (roadmap row 6.1, t-sp-bridge, part 3): one supervised `nova-bus hook` per v2 inbox, its
// deliveries applied through the bridge (OutsideBridge::receive) and acknowledged only as v1 does
// (src/server/bus_listener.{h,cpp} at v1.0.80; models/BusHooks.tla here).
//
// This is the half that runs nothing. The engine runs each hook as a long-running program through the walled runner,
// off its loop, and hands this supervisor what happens to it: the hook's status lines, its deliveries, its end. The
// supervisor answers with what to do (start a hook, ask one to release its inbox, kill one), what to say, and the
// answer for each delivery. Time is an argument; nothing here waits, sleeps, reads a file or runs a program.
//
// Per inbox, as v1's BusListeners:
//   Waiting    no hook runs; one is started at retry_at (tick), unless the server's mark for the prefixed names is
//              missing (set_mark_problem): then it is said once and tried again after retry_ms (v1 serve).
//   Running    the hook runs. Its "HOOK OK" claims the name: the AI's sprint rehook runs now, unless the inbox's last
//              delivery was refused, when the claim is held and runs at the next delivery taken (v1 BusClaimGate,
//              models/SprintHook.tla). A delivery is applied (OutsideBridge::receive) and answered: acknowledged when
//              it is committed, a duplicate, or refused for good; withheld when the store could not take it, so the
//              helper exits nonzero, the message stays on the outside bus, and the hook ends by design.
//   (its end)  a hook that ended after a withheld delivery is started again after 1 s, doubling to 30 s while the
//              inbox keeps refusing (v1 refusedRetryAfter); a taken delivery resets it. A hook whose nova-bus does not
//              take --nexus-server, or refused it, is parked until the caller says what it waits for changed
//              (unpark). Any other end is said once and retried after 2 s.
//   Releasing  asked to release its inbox (SIGTERM: nova-bus deletes its presence key and exits 0), on release() or
//              when configure drops it or changes its address; waited for until it ends, and killed only past the
//              release wait, 5 s (v1 kReleaseWait, models/BusRelease.tla). A new hook for the same inbox starts only
//              once the old one has ended: one hook per inbox at a time (v1 let the new one start and wait on the
//              outside bus's presence key; here it never starts while the old runs).
//   Parked     not started again until unpark.
//
// Every hook start has a generation; an event of an older generation (a hook already replaced) is ignored, and a
// delivery from it is withheld without being applied.
#pragma once

#include "bridge.h"
#include "hook_frame.h"

#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace nexus::app::bus {

// What the --exec helper answers on its socket once a delivery is taken (v1 BusListeners::flushed writes "K"); the
// helper exits 0 on it, which is nova-bus's acknowledgement.
inline constexpr char kHookAck = 'K';
// The secret the hook's run is given: nova-bus reads its Redis password from it (v1 ran it under
// `nova-secrets exec --only NOVA_BUS_PASSWORD`; v2 injects it through the walled runner).
inline constexpr std::string_view kHookPasswordSecret = "NOVA_BUS_PASSWORD";

// A Redis address a grant may give an inbox: 127.0.0.1:<port>, port 1 to 65535 (v1 bus_listener.cpp loopback).
bool hook_loopback_address(std::string_view address);
// The --exec line: "exec" and each word single-quoted for sh (v1 bus_listener.cpp quote).
std::string hook_exec_line(const std::vector<std::string>& words);

// One hook's run: the pinned helper's name, its arguments, and its environment. As v1 (Hook::start):
//   nova-bus hook --as <outside name> [--nexus-server] --exec <exec line>
// with NOVA_BUS_REDIS=<address> and NOVA_BUS_USER=bus, the password injected as kHookPasswordSecret.
struct HookCommand {
    std::string helper;
    std::vector<std::string> args;
    std::vector<std::string> env;
};
// Refused bad_inbox for an inbox that is not an outside bus name (or begins with '-'), bad_address for an address
// that is not loopback, bad_exec for an empty helper line.
Status hook_command(std::string_view inbox, std::string_view redis_address, bool prefixed,
                    const std::vector<std::string>& deliver_words, HookCommand& out);

// A delivery as the bridge takes it: the inbox's stream is "nexus/<inbox>", lowercase.
InboundMail hook_inbound_mail(std::string_view inbox, const HookDelivery& delivery);

enum class HookAnswer : std::uint8_t {
    Acknowledge = 0,  // the helper writes kHookAck and exits 0: the outside bus will not deliver it again
    Withhold = 1      // the helper exits nonzero: the message stays on the outside bus and comes again
};
// v1's rule: acknowledge only what is durable (applied, a duplicate, or refused for good).
HookAnswer hook_answer(const InboundResult& result);

struct HookTiming {
    std::uint64_t retry_ms = 2000;           // after a hook's end that is not a refusal (v1 bus_retry_ms)
    std::uint64_t refused_first_ms = 1000;   // after a refused delivery, doubling (v1 refusedRetryAfter)
    std::uint64_t refused_cap_ms = 30000;    // its cap (v1 bus_refused_retry_cap_ms)
    std::uint64_t release_wait_ms = 5000;    // asked to release, then killed (v1 kReleaseWait)
};
// The wait before the hook starts again after the refusals'th refused delivery in a row.
std::uint64_t hook_refused_wait(std::uint64_t refusals, const HookTiming& timing);

enum class HookPhase : std::uint8_t { Waiting = 0, Running = 1, Releasing = 2, Killing = 3, Parked = 4 };

struct HookAction {
    enum class Kind : std::uint8_t {
        Start = 0,    // run the hook (hook_command with this address), as this generation
        Release = 1,  // ask the hook of this generation to release its inbox (SIGTERM)
        Kill = 2      // kill the hook of this generation (and its process group)
    };
    Kind kind = Kind::Start;
    std::string inbox;
    std::uint64_t generation = 0;
    std::string address;
    bool operator==(const HookAction& o) const {
        return kind == o.kind && inbox == o.inbox && generation == o.generation && address == o.address;
    }
};

// What the supervisor has to say; each is said once until what it says changes (v1 reportOnce). The words are the
// window's (scripts/), never made here.
enum class HookNoticeKind : std::uint8_t {
    InvalidGrant = 0,       // an inbox name or address configure refused
    StartFailed = 1,        // the hook could not be started (detail: why)
    Exited = 2,             // the hook ended, not by a refusal: retried after retry_ms
    InboxHeld = 3,          // "HOOK WAIT": another hook holds the inbox
    BusUnavailable = 4,     // the hook cannot reach the bus's Redis
    ParkedTooOld = 5,       // nova-bus here does not take --nexus-server
    ParkedMarkRefused = 6,  // nova-bus refused --nexus-server for want of the server's mark
    Unparked = 7,           // what a parked hook waited for changed: hooked again
    MarkMissing = 8,        // the prefixed names need the server's mark (detail: what is wrong); no hook starts
    MarkInPlace = 9,        // the mark is in place again
    ClaimHeld = 10,         // the claim is held while the inbox refuses its deliveries
    KilledPastRelease = 11, // a hook did not end within the release wait and was killed
    InvalidEnvelope = 12    // a delivery that is not one (HookFrame Invalid): it stays on the bus
};
struct HookNotice {
    HookNoticeKind kind = HookNoticeKind::Exited;
    std::string inbox;
    std::string detail;
    bool operator==(const HookNotice& o) const { return kind == o.kind && inbox == o.inbox && detail == o.detail; }
};

struct HookEvents {
    std::vector<HookAction> actions;
    std::vector<HookNotice> notices;
    std::vector<std::string> rehooks;  // inboxes whose AI's sprint rehook runs now
};

struct HookDeliverResult {
    HookAnswer answer = HookAnswer::Withhold;
    bool applied = false;  // apply was called
    InboundResult result;  // its answer, when applied
    HookEvents events;
};

// One inbox's state, read back (tests and the trace walk).
struct HookView {
    HookPhase phase = HookPhase::Waiting;
    std::string address;
    bool wanted = true;               // configured: false once dropped or released, while the hook ends
    std::uint64_t generation = 0;     // of the hook started last
    bool refused = false;             // this hook was told to withhold a delivery: its end is expected
    std::uint64_t refusals = 0;       // in a row, for the backoff
    bool held = false;                // a claim held while the inbox refuses
    std::uint64_t retry_at_ms = 0;    // Waiting: not started before
    std::uint64_t deadline_ms = 0;    // Releasing: killed at
    std::uint64_t exited_at_ms = 0;   // when the last hook of this inbox ended while running
    bool last_exit_refused = false;   // that end followed a withheld delivery
    bool too_old = false;             // the hook said its nova-bus does not take --nexus-server
    bool mark_refused = false;        // the hook said nova-bus refused --nexus-server
};

// Test-only faults: each is a reversed witness of models/BusHooks.tla, refused by the trace walk.
enum class HookFault : std::uint8_t {
    None = 0,
    AckWithoutCommit = 1,    // a delivery the store could not take is acknowledged: lost
    RestartAtOnce = 2,       // a hook that ended after a refusal starts again at once, no backoff
    RehookWhileRefused = 3,  // the rehook runs at every claim, on a hook about to end (v1 before 2026-12-03)
    StartWhileRunning = 4,   // a withheld delivery makes the hook waiting before it has ended: two hooks run
    ReleaseNoKill = 5        // a hook past its release wait is forgotten, never killed: it outlives the release
};

class BusHooks {
public:
    using Apply = std::function<InboundResult(const InboundMail&)>;

    explicit BusHooks(HookTiming timing = {});

    // Which inboxes are hooked: inbox name -> the loopback Redis address its grant gives. A new inbox waits to start
    // at once; a dropped one, or one whose address changed, is asked to release (its new hook starts once it ended).
    HookEvents configure(const std::map<std::string, std::string>& inboxes, std::uint64_t now_ms);
    // With the prefixed names: what is wrong with the server's mark (v1 busNamesMarkProblem), empty when it is in
    // place. While it is not, no hook starts.
    void set_mark_problem(std::string problem);
    // The hooks due to start, and those past their release wait to kill.
    HookEvents tick(std::uint64_t now_ms);
    // The earliest time tick has something to do; false when nothing waits on time.
    bool next_due(std::uint64_t& at_ms) const;

    // One line the hook of this generation printed (its first 64 bytes are read, as v1).
    HookEvents status_line(const std::string& inbox, std::uint64_t generation, std::string_view line,
                           std::uint64_t now_ms);
    // One delivery from the hook of this generation: applied through apply (OutsideBridge::receive) and answered.
    HookDeliverResult deliver(const std::string& inbox, std::uint64_t generation, const HookDelivery& delivery,
                              const Apply& apply, std::uint64_t now_ms);
    // A delivery from it that is not one (HookFrame Invalid): withheld, and said once until a delivery is taken.
    HookEvents delivery_invalid(const std::string& inbox, std::uint64_t generation);
    // The hook of this generation ended; launched is false when it could not be started at all (detail: why).
    HookEvents exited(const std::string& inbox, std::uint64_t generation, bool launched, std::uint64_t now_ms,
                      std::string detail = {});
    // What a parked hook waits for changed (its nova-bus replaced, the mark made): it starts again.
    HookEvents unpark(const std::string& inbox, std::uint64_t now_ms);

    // Every hook asked to release its inbox; released() once each has ended (or been killed and ended).
    HookEvents release(std::uint64_t now_ms);
    bool released() const;

    std::optional<HookView> view(const std::string& inbox) const;
    std::vector<std::string> inboxes() const;

    void set_fault_for_test(HookFault fault) { fault_ = fault; }

private:
    struct Hook {
        HookView v;
        std::optional<HookNoticeKind> last_said;  // the failure last said, so it is said once
        std::string last_detail;
        bool bad_frame_said = false;
    };

    Hook* live(const std::string& inbox, std::uint64_t generation);
    void say(Hook& hook, const std::string& inbox, HookNoticeKind kind, std::string detail, HookEvents& ev);
    void ask_release(Hook& hook, const std::string& inbox, std::uint64_t now_ms, HookEvents& ev);
    // The hook's process has ended while releasing: a fresh hook waits if it is still wanted, else it is dropped.
    void finished(std::map<std::string, Hook>::iterator it, std::uint64_t now_ms);
    void took(Hook& hook, const std::string& inbox, HookEvents& ev);
    static HookView fresh(const std::string& address, std::uint64_t now_ms);

    HookTiming timing_;
    std::map<std::string, Hook> hooks_;
    std::uint64_t next_generation_ = 1;
    std::string mark_problem_;
    std::string mark_said_;
    bool releasing_ = false;
    HookFault fault_ = HookFault::None;
};

}  // namespace nexus::app::bus
