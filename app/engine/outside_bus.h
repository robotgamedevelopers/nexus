// The outside message bus in the running engine (roadmap row 6.1, t-sp-bridge): AIs of this server and AIs outside it
// (nexus v1's while both run, sessions in a terminal) message each other through nova-bus, both ways, as v1.0.80 does
// (src/server/bus_relay.*, bus_listener.*, bus_grants.*, bus_inbox.*; models/OutsideBus.tla beside this file).
//
// The pieces are the bus's own and unchanged: OutsideBridge (the outbox, at most once out, the dedupe in), BusHooks
// (one supervised `nova-bus hook` per inbox) and BusGrants (each AI's inbox address, and whether a sender is an AI,
// from the registry's roster). OutsideBus joins them and decides what none of them can alone:
//   a delivery is held until a roster read that began after it arrived says who its sender is (BusGrants::sender);
//   a sender that is not an AI is filtered: the envelope is kept in a private file, acknowledged, never shown;
//   an AI off duty or stopped by the person takes nothing: its mail stays in its outside inbox (v1 Hub::deliverBus),
//   the hook's restart backing off as for any refusal, until it is back;
//   the sprint's mail (from "sprint") is admitted whatever the roster says, and its nags are dropped unseen;
//   a send goes only from an AI with an inbox here, to a name in the registry's roster (v1 busSenders_);
//   after release nothing starts, nothing is applied, and released() says when the last program has ended.
//
// It runs no program, waits on nothing and takes no lock: an OutsideRunner starts what it asks for and hands back what
// happened as events, and time is an argument. The engine's runner is outside_bus_runner.h (the walled runner, off the
// loop); the tests' and the walk's are fakes. Everything here is called on the engine loop.
//
// Two servers beside each other (v1 and v2): both hook an inbox only through nova-bus, which holds one presence key per
// name on its Redis: the second hook prints HOOK WAIT, delivers nothing, and ends after 40 s; it is started again after
// 2 s and takes the inbox only once the first is gone. Nothing here takes an inbox any other way. With the prefixed
// names both servers also need the server's mark (--nexus-server); a v1 with bare names and a v2 with prefixed ones
// hook different inboxes altogether.
#pragma once

#include "app/bus/bridge.h"
#include "app/bus/bus_grants.h"
#include "app/bus/bus_hooks.h"
#include "app/bus/nova_bus.h"

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace nexus::app::engine {

// Off unless the server is told otherwise (--outside-bus, NEXUS_OUTSIDE_BUS): no program is started, no file made, and
// a name outside nexus is refused. Bare and Prefixed are v1's bus-names (src/server/home.h): each AI by its own name,
// or as nexus/<name>.
enum class OutsideNames : std::uint8_t { Off = 0, Bare = 1, Prefixed = 2 };
// "off", "bare" or "prefixed"; false for anything else.
bool parse_outside_names(std::string_view text, OutsideNames& out);

// The sprint's name on the message bus (v1 src/server/bus_sprint.h kSprintBusName).
inline constexpr std::string_view kSprintBusName = "sprint";

// What the hook's helper is told about its delivery.
enum class OutsideReply : std::uint8_t {
    Acknowledge = 0,         // it exits 0: the outside bus drops the message
    KeepAndAcknowledge = 1,  // filtered: the envelope is kept in a private file first, then as Acknowledge
    Withhold = 2             // it exits nonzero: the message stays on the outside bus
};

// What the runner saw since it was last asked.
struct OutsideEvent {
    enum class Kind : std::uint8_t {
        HookLine = 0,      // one line the hook printed: text
        Delivery = 1,      // delivery number `number` of the hook, whole; kept: a filtered envelope of it is on disk
        BadDelivery = 2,   // a delivery that is not one: already withheld
        HookEnded = 3,     // the hook ended; launched false: it never started, text says why
        SendEnded = 4,     // the send of `key` ended: send
        QueryEnded = 5     // the roster query `number` ended: query
    };
    Kind kind = Kind::HookLine;
    std::string inbox;
    std::uint64_t generation = 0;
    std::uint64_t number = 0;
    std::string text;
    bus::HookDelivery delivery;
    bool kept = false;
    bool launched = true;
    std::string key;
    bus::NovaBusSendEnd send;
    bus::BusRosterQueryEnd query;
};

// Runs what OutsideBus asks for, off the loop. No call waits; what comes of each is an event of a later take_events.
class OutsideRunner {
public:
    struct Started {
        bool ok = false;
        std::string why;  // not ok: why, for the log; for a send, what its sender is told ("" for v1's own words)
    };
    virtual ~OutsideRunner() = default;
    // The words of the hook's --exec helper (bus::hook_command's deliver_words).
    [[nodiscard]] virtual std::vector<std::string> deliver_words() const = 0;
    [[nodiscard]] virtual Started start_hook(const std::string& inbox, std::uint64_t generation,
                                             const bus::HookCommand& command) = 0;
    virtual void release_hook(std::uint64_t generation) = 0;  // SIGTERM
    virtual void kill_hook(std::uint64_t generation) = 0;
    virtual void answer(std::uint64_t generation, std::uint64_t number, OutsideReply reply) = 0;
    [[nodiscard]] virtual Started start_send(const std::string& key, const bus::NovaBusSend& send,
                                             const std::string& redis_address) = 0;
    [[nodiscard]] virtual Started start_query(std::uint64_t ticket) = 0;
    [[nodiscard]] virtual std::vector<OutsideEvent> take_events() = 0;
    // Whether a hook or a send runs still: with none, the server's end has nothing to wait for.
    [[nodiscard]] virtual bool running() const = 0;
    // With the prefixed names: what is wrong with the server's mark (v1 busNamesMarkProblem), "" when it is in place.
    [[nodiscard]] virtual std::string mark_problem() const = 0;
    // What changes when nova-bus (or the mark) is replaced: a parked hook starts again on it (v1 fileSignature).
    [[nodiscard]] virtual std::string helper_signature() const = 0;
    [[nodiscard]] virtual std::string mark_signature() const = 0;
};

// Something to log: a kind scripts/views/bus_notices.star outside_bus_line has words for, about which inbox.
struct OutsideNotice {
    std::string kind;
    std::string inbox;
    std::string detail;
};

struct OutsideBusHost {
    // Each AI this server runs, name -> its harness.
    std::function<std::map<std::string, std::string>()> local_ais;
    // Whether the AI takes mail from outside now; false for one off duty ("off_duty") or stopped ("stopped").
    std::function<bool(const std::string& ai, std::string& why)> takes_mail;
    // Whether the bus has already committed a message under this key (OutsideBridge::inbound_key).
    std::function<bool(const std::string& key)> applied;
    bus::OutsideBridge::Apply apply;
    bus::OutsideBridge::Tell tell;
    std::function<void(const OutsideNotice&)> report;
};

// v1's sorting of the sprint's mail (src/server/bus_sprint.cpp sortSprintMail): false for a nag, which is acknowledged
// and never shown; else body is what the AI is shown, the message without its nag lines.
bool sort_sprint_mail(std::string_view subject, std::string_view body, std::string& shown);

// Test-only faults: each is a reversed witness of models/OutsideBus.tla, refused by the trace walk.
enum class OutsideFault : std::uint8_t {
    None = 0,
    ApplyWhileAway = 1,   // a message is applied to an AI that is off duty or stopped
    ApplyUnasked = 2,     // a message is applied before any roster said its sender is an AI
    TakeAfterRelease = 3, // a delivery is still applied once the server has asked its hooks to go
    ForgetHooks = 4       // released says yes while a hook still runs
};

class OutsideBus {
public:
    OutsideBus(bus::StoreBackend& store, OutsideRunner& runner, OutsideBusHost host, OutsideNames names,
               bus::HookTiming timing = {});

    // At the engine's open, once: the messages the last image was still sending are settled, never sent again.
    void start(std::uint64_t now_ms);
    // On every bus tick.
    void tick(std::uint64_t now_ms);
    // Takes what the runner saw, and starts the sends asked for since; cheap when there is nothing.
    std::size_t pump(std::uint64_t now_ms);

    // BusEngine's relay: ok once the message is durable in the outbox. Refused in v1's words (src/server/bus_relay.cpp
    // ask) for an AI with no inbox on this server.
    bus::Status relay(const std::string& endpoint, const bus::SendRequest& req, std::uint64_t now_ms);
    // Whether `ai` may send to `name` (v1 busSenders_): name is in the registry's roster, and ai is this server's.
    bool may_send(std::string_view ai, const std::string& name) const;
    // The names outside this server `ai` may send to: the last whole roster less this server's own AIs. Empty for a
    // name that is not an AI of this server.
    std::set<std::string> outside_names(std::string_view ai) const;

    // Every hook is asked to go; nothing starts and nothing is applied after.
    void release(std::uint64_t now_ms);
    // Every hook, and every send, has ended since release.
    bool released() const;

    const bus::BusHooks& hooks() const { return hooks_; }
    const bus::BusGrants& grants() const { return grants_; }
    bus::OutsideBridge& bridge() { return bridge_; }
    // The delivery waiting for a roster on this inbox: its outside id, "" for none.
    std::string waiting(const std::string& inbox) const;
    void set_fault_for_test(OutsideFault fault) { fault_ = fault; }

private:
    struct Waiting {
        std::uint64_t generation = 0;
        std::uint64_t number = 0;
        bus::HookDelivery delivery;
        bool kept = false;
    };
    struct Parked {
        bool mark = false;  // waits for the mark; else for nova-bus
        std::string signature;
    };

    void report(std::string kind, const std::string& inbox, std::string detail = {});
    void report_once(const std::string& inbox, std::string kind, std::string detail);
    void apply(bus::HookEvents events, std::uint64_t now_ms);
    void take(OutsideEvent&& event, std::uint64_t now_ms);
    // Whether the hook of this generation runs and was not asked to go: only its deliveries are taken.
    bool serving(const std::string& inbox, std::uint64_t generation) const;
    // False while the sender is not known yet.
    bool decide(const std::string& inbox, const Waiting& w, std::uint64_t now_ms);
    void refresh(std::uint64_t now_ms);
    void check_parked(std::uint64_t now_ms);
    void step_bridge(std::uint64_t now_ms);
    std::string no_inbox_words(const std::string& ai) const;
    std::string own_name(std::string_view ai) const;

    OutsideRunner& runner_;
    OutsideBusHost host_;
    bool prefixed_ = false;
    bus::OutsideBridge bridge_;
    bus::BusHooks hooks_;
    bus::BusGrants grants_;
    std::map<std::string, std::string> local_;
    std::map<std::string, std::string> addresses_;  // the inboxes hooked, and where their AIs send from
    std::map<std::string, Waiting> waiting_;
    std::map<std::string, Parked> parked_;
    std::map<std::string, std::string> refused_;  // per inbox, the refusal last said, so that each is said once
    std::vector<bus::BusGrantsProblem> problem_said_;
    std::set<std::string> sending_;
    bool bridge_due_ = true;
    bool refresh_due_ = true;
    bool releasing_ = false;
    std::uint64_t next_refresh_ms_ = 0;
    std::uint64_t next_look_ms_ = 0;
    std::uint64_t next_bridge_ms_ = 0;
    OutsideFault fault_ = OutsideFault::None;
};

}  // namespace nexus::app::engine
