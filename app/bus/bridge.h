// The bridge between v2's bus and the outside message bus (roadmap row 6.1, t-sp-bridge): while some AIs run in v2
// and the rest still in v1 (or outside nexus), they message each other through the outside bus, in both directions,
// each message applied exactly once (models/BusBridge.tla).
//
// Out (v2 to the outside). BusEngine::send hands a message for an outside name to the relay hook; wired to
// enqueue, the send is accepted only once the message is durable in this bridge's outbox under a stable key (the
// sender's upstream id, else the bus's message id). take_due hands the pending messages to the transport (off the
// event loop: each attempt is a job of the engine's async job coordinator); finish ends each attempt. Only Relayed
// records the key as relayed; NotSent (nothing appended: the outside bus down, nova-bus refused) and Unknown (cut
// before its answer: appended or not) leave it pending, tried again after a backoff with the SAME key, so the
// outside applies it once however many times it is appended (BusBridge.tla RecordedAfterRelay, OutNothingLost,
// OutAppliedOnce). The outside bus being down for a long time only keeps messages pending.
//
// In (the outside to v2). The outside bus delivers a message on one of v2's inboxes until v2 acknowledges it
// (nova-bus hook --exec: exit 0 is the delivery; v1 src/server/bus_listener.h). receive applies it through
// BusEngine::receive_bridge, which records its dedupe key in the same store commit as the message, and says whether
// to acknowledge: only once that commit is made, or the message is a duplicate, or it is refused for good. The key
// is the inbox and the outside bus's id together: the outside bus's ids are per inbox (v1 models/BusDelivery.tla).
//
// Nothing here runs a program, waits or sleeps: the transport is the caller's.
#pragma once

#include "traits.h"
#include "types.h"

#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace nexus::app::bus {

// One message v2 relays to the outside bus.
struct OutboundMail {
    std::string key;       // stable for the message's life: the outside applies a key once
    std::string endpoint;  // the outside name it goes to, e.g. "rowan-code"
    std::string from_ai;   // the v2 AI that sent it: the name it goes as on the outside bus
    std::string subject;
    std::string body;
    std::string reply_to;
    bool operator==(const OutboundMail& o) const {
        return key == o.key && endpoint == o.endpoint && from_ai == o.from_ai && subject == o.subject &&
               body == o.body && reply_to == o.reply_to;
    }
};

// A message in the outbox, waiting for a relay that the transport says took it.
struct OutboxEntry {
    OutboundMail mail;
    std::uint64_t accepted_at_ms = 0;
    std::uint64_t failed_attempts = 0;  // attempts ended NotSent or Unknown
    std::uint64_t next_attempt_ms = 0;  // not handed to the transport before this time
    std::string last_outcome;           // "", "not_sent" or "unknown"
};

// The bridge's durable record.
struct BridgeState {
    std::map<std::string, OutboxEntry> pending;  // by key
    std::set<std::string> relayed;               // keys the transport took: recorded only after it said so
};

enum class RelayOutcome : std::uint8_t {
    Relayed = 0,  // the transport took the message (nova-bus send exited 0)
    NotSent = 1,  // refused before anything was appended
    Unknown = 2   // cut before its answer: it may or may not have been appended
};

// One message the outside bus delivered on one of v2's inboxes.
struct InboundMail {
    std::string inbox;       // the inbox's stream, lowercase "nexus/<name>"
    std::string outside_id;  // the outside bus's id for it on that inbox
    std::string from;        // the sender's name on the outside bus
    std::string subject;
    std::string body;
    std::string reply_to;
};

struct [[nodiscard]] InboundResult {
    enum class Kind : std::uint8_t {
        Applied = 0,    // committed to v2's bus: acknowledge
        Duplicate = 1,  // its key was already recorded: acknowledge, nothing applied
        Refused = 2,    // it can never be applied (malformed, retired address, secret): acknowledge, say why
        Retry = 3       // the store could not take it now: do not acknowledge, the outside bus delivers it again
    };
    Kind kind = Kind::Retry;
    std::string message_id;  // Applied: the bus's id for it
    Status status;           // Refused, Retry: why
    bool acknowledge() const { return kind != Kind::Retry; }
};

// Test-only faults: each is a reversed witness of BusBridge.tla, refused by the trace walk.
enum class BridgeFault : std::uint8_t {
    None = 0,
    RecordBeforeRelay = 1,  // the key recorded relayed when its attempt starts
    FreshKey = 2,           // a new key for each attempt
    NoDedupe = 3,           // inbound keys made unique per delivery, so no redelivery is ever a duplicate
    KeyWithoutInbox = 4     // the inbound key is the outside bus's id alone
};

struct BridgeOptions {
    // The wait after a failed attempt: first_retry_ms, doubling with each failure, never past retry_cap_ms. v1's
    // numbers for an inbox that keeps refusing (src/server/bus_listener.h refusedRetryAfter: 1 s doubling, capped
    // by policy bus_refused_retry_cap, 30 s).
    std::uint64_t first_retry_ms = 1000;
    std::uint64_t retry_cap_ms = 30000;
};

class OutsideBridge {
public:
    // Applies an inbound message to v2's bus: BusEngine::receive_bridge.
    using Apply = std::function<SendReceipt(const BridgeReceiveRequest&)>;

    OutsideBridge(StoreBackend& store, Apply apply, BridgeOptions opts = {});

    // Out. enqueue makes the message durable in the outbox (then the sender may be given its receipt). A key already
    // pending or relayed is a duplicate: nothing changes, *duplicate is set, and the answer is Ok.
    Status enqueue(const OutboundMail& mail, std::uint64_t now_ms, bool* duplicate = nullptr);
    // The pending messages due by now_ms that no attempt is relaying: each is now in flight until finish. A crash
    // forgets what is in flight; every pending message is due again after it.
    std::vector<OutboundMail> take_due(std::uint64_t now_ms);
    // Ends the attempt take_due started for key. Refused not_in_flight for a key no attempt of this bridge runs (an
    // answer that outlived a crash: the message is still pending and is tried again).
    Status finish(const std::string& key, RelayOutcome outcome, std::uint64_t now_ms);
    // The earliest next attempt among pending messages not in flight; false when there is none.
    bool next_due(std::uint64_t& at_ms) const;
    bool in_flight(const std::string& key) const;

    // In.
    InboundResult receive(const InboundMail& mail);
    // The dedupe key of an inbound message: its inbox and the outside bus's id.
    static std::string inbound_key(std::string_view inbox, std::string_view outside_id);

    // The durable record, read from the store.
    Status load(BridgeState& out) const;
    // The wait after the failed_attempts'th failure in a row.
    static std::uint64_t retry_after(std::uint64_t failed_attempts, const BridgeOptions& opts);

    void set_fault_for_test(BridgeFault fault);

private:
    // Loads, applies fn, commits when fn says it changed the state; retried on a version conflict.
    Status mutate(const std::function<Status(BridgeState&, bool&)>& fn);

    StoreBackend& store_;
    Apply apply_;
    BridgeOptions opts_;
    mutable std::mutex mu_;
    std::map<std::string, std::string> in_flight_;  // the key handed to the transport -> the outbox key
    std::uint64_t fault_serial_ = 0;
    BridgeFault fault_ = BridgeFault::None;
};

std::string encode_bridge_state(const BridgeState& st);
Status decode_bridge_state(std::string_view bytes, BridgeState& out);

}  // namespace nexus::app::bus
