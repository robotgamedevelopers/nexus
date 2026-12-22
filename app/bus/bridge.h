// The bridge between v2's bus and the outside message bus (roadmap row 6.1, t-sp-bridge): while some AIs run in v2
// and the rest still in v1 (or outside nexus), they message each other through the outside bus, in both directions
// (models/BusBridge.tla).
//
// Out (v2 to the outside), as v1's relay (src/server/bus_relay.h): the outside bus applies every append (nova-bus
// send has no idempotency key and never retries), so a message is appended AT MOST ONCE. BusEngine::send hands a
// message for an outside name to the relay hook; wired to enqueue, the send is accepted only once the message is
// durable in this bridge's outbox under a stable key (the sender's upstream id, else the bus's message id). take_due
// marks each due message as sending, durably, BEFORE handing it to the transport (v1 notes a nonce before its send);
// finish ends the attempt:
//   Relayed  the transport took it: the key is recorded relayed, only now (BusBridge.tla RecordedAfterRelay);
//   NotSent  only v1's spawn failure: the runner could not start the send at all, so nothing ran ("the server
//            could not start the send. Send it again shortly", v1 BusRelay::ask), left to the runner to report:
//            pending again, tried after a backoff. sort_nova_bus_send never returns it;
//   Unknown  cut before its answer, appended or not: settled as unknown, never sent again; the sending AI is told,
//            in v1's words, that it may or may not have reached its addressee (tell);
//   Refused  any other end that is not a success, a timeout or a signal (nova_bus.h sort_nova_bus_send, as v1):
//            nova-bus refused it, the outside bus was down, or nova-secrets and nova-bus could not be run. Settled
//            as not sent, never retried (v1 never retries a send), and the sending AI is told why, in v1's words.
// A message still marked sending that no attempt of this image runs (a crash between the mark and its answer, or a
// finish whose save failed) is unknown too (recover, at start and on every tick): never resent blindly. Settled keys
// are kept for settled_kept_ms, then forgotten.
//
// In (the outside to v2). The outside bus delivers a message on one of v2's inboxes until v2 acknowledges it
// (nova-bus hook --exec: exit 0 is the delivery; v1 src/server/bus_listener.h). receive applies it through
// BusEngine::receive_bridge, which records its dedupe key in the same store commit as the message, and says whether
// to acknowledge: only once that commit is made, or the message is a duplicate, or it is refused for good. The key
// is the inbox and the outside bus's id together: the outside bus's ids are per inbox (v1 models/BusDelivery.tla).
// An outside reply id is shown to the AI ("In reply to: <id>", as v1), never taken as a v2 message id.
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
    std::string key;       // stable for the message's life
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

enum class OutboxStage : std::uint8_t {
    Pending = 0,  // waiting for an attempt
    Sending = 1,  // handed to the transport (durable before it is)
    Relayed = 2,  // the transport took it
    Unknown = 3,  // an attempt ended without an answer: never sent again
    NotSent = 4   // refused for good: never sent
};

struct OutboxEntry {
    OutboundMail mail;
    OutboxStage stage = OutboxStage::Pending;
    std::uint64_t accepted_at_ms = 0;
    std::uint64_t failed_attempts = 0;  // attempts ended NotSent
    std::uint64_t next_attempt_ms = 0;  // Pending: not handed to the transport before this time
    std::uint64_t settled_at_ms = 0;    // Relayed, Unknown: when
    bool told = false;                  // Unknown, NotSent: the sending AI was told (or there is none left to tell)
    std::string detail;                 // Relayed: the outside bus's id for it; Unknown: how it was cut; NotSent,
                                        // Pending: why it was refused
};

// The bridge's durable record: every key it holds, by key.
struct BridgeState {
    std::map<std::string, OutboxEntry> entries;
};

enum class RelayOutcome : std::uint8_t {
    Relayed = 0,  // the transport took the message (nova-bus send exited 0)
    NotSent = 1,  // only the runner's own failure to start the send (nothing ran): tried again after a backoff
    Unknown = 2,  // cut before its answer: it may or may not have been appended
    Refused = 3   // any other failure, an outage included (as v1): not sent, never tried again, its sender told
};

// One message the outside bus delivered on one of v2's inboxes.
struct InboundMail {
    std::string inbox;       // the inbox's stream, lowercase "nexus/<name>"
    std::string outside_id;  // the outside bus's id for it on that inbox
    std::string from;        // the sender's name on the outside bus
    std::string subject;
    std::string body;
    std::string reply_to;    // the outside bus's id of the message it answers, if any: shown, never resolved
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
    ResendUnknown = 2,      // an attempt cut before its answer (or by a crash) is sent again
    NoDedupe = 3,           // inbound keys made unique per delivery, so no redelivery is ever a duplicate
    KeyWithoutInbox = 4,    // the inbound key is the outside bus's id alone
    RecoverInFlight = 5,    // recover settles a message an attempt of this image still runs
    RefusedRequeued = 6     // a refused message is made pending again, and so sent again
};

// Why recover finds a message sending that no attempt of this image runs: it says so to the message's sender.
enum class RecoverCause : std::uint8_t {
    Restart = 0,        // at start: the last image ended between the mark and its answer
    AnswerNotSaved = 1  // on the tick: an attempt ended, but its answer could not be saved
};

struct BridgeOptions {
    // The wait after a refused attempt: first_retry_ms, doubling with each refusal, never past retry_cap_ms. v1's
    // numbers for an inbox that keeps refusing (src/server/bus_listener.h refusedRetryAfter: 1 s doubling, capped
    // by policy bus_refused_retry_cap, 30 s).
    std::uint64_t first_retry_ms = 1000;
    std::uint64_t retry_cap_ms = 30000;
    // How long a settled key (relayed, or unknown and told) is kept: as long as a retired bridge stream drains.
    std::uint64_t settled_kept_ms = kBridgeDrainMs;
};

class OutsideBridge {
public:
    // Applies an inbound message to v2's bus: BusEngine::receive_bridge.
    using Apply = std::function<SendReceipt(const BridgeReceiveRequest&)>;
    // Tells a v2 AI something about a message it sent: BusEngine::notice.
    using Tell = std::function<Status(const std::string& to_ai, const std::string& subject, const std::string& body)>;

    OutsideBridge(StoreBackend& store, Apply apply, Tell tell = {}, BridgeOptions opts = {});

    // Out. enqueue makes the message durable in the outbox (then the sender may be given its receipt). A key the
    // bridge already holds is a duplicate: nothing changes, *duplicate is set, and the answer is Ok.
    Status enqueue(const OutboundMail& mail, std::uint64_t now_ms, bool* duplicate = nullptr);
    // The pending messages due by now_ms, each marked sending in the store before it is returned. Empty when the
    // mark could not be written: nothing is handed to the transport that the store does not say is being sent.
    std::vector<OutboundMail> take_due(std::uint64_t now_ms);
    // Ends the attempt take_due started for key. how: Relayed's outside bus id; Unknown's cause ("it ran past 15 s")
    // or Refused's, in the words the AI is told. Refused not_in_flight for a key no attempt of this bridge runs.
    Status finish(const std::string& key, RelayOutcome outcome, std::uint64_t now_ms, std::string how = {});
    // At start and on every tick: every message the store says is sending, which no attempt of this image runs (the
    // last image ended between its mark and its answer, or a finish could not save its answer), is settled unknown,
    // never resent.
    Status recover(std::uint64_t now_ms, RecoverCause cause);
    // Tells each sending AI of its messages that ended unknown or not sent and were not yet told; the count told. A
    // sender no longer on the bus (removed: the notice is refused unknown_ai) has no one to tell: marked told, so its
    // key ages out.
    std::size_t tell(std::uint64_t now_ms);
    // The earliest next attempt among pending messages; false when there is none.
    bool next_due(std::uint64_t& at_ms) const;
    bool in_flight(const std::string& key) const;

    // In.
    InboundResult receive(const InboundMail& mail);
    // The dedupe key of an inbound message: its inbox and the outside bus's id.
    static std::string inbound_key(std::string_view inbox, std::string_view outside_id);

    // The durable record, read from the store.
    Status load(BridgeState& out) const;
    // The wait after the failed_attempts'th refusal in a row.
    static std::uint64_t retry_after(std::uint64_t failed_attempts, const BridgeOptions& opts);
    // What the sending AI is told of a message that ended unknown (v1 src/server/bus_relay.cpp outcome).
    static std::string unknown_subject(const OutboundMail& mail);
    static std::string unknown_body(const OutboundMail& mail, std::string_view how);
    static std::string not_sent_subject(const OutboundMail& mail);
    static std::string not_sent_body(const OutboundMail& mail, std::string_view cause);

    void set_fault_for_test(BridgeFault fault);

private:
    // Loads, applies fn, forgets settled keys past their time, commits when anything changed; retried on a version
    // conflict.
    Status mutate(std::uint64_t now_ms, const std::function<Status(BridgeState&, bool&)>& fn);

    StoreBackend& store_;
    Apply apply_;
    Tell tell_;
    BridgeOptions opts_;
    mutable std::mutex mu_;
    std::set<std::string> in_flight_;  // keys this image handed to the transport and has had no answer for
    BridgeFault fault_ = BridgeFault::None;
};

std::string encode_bridge_state(const BridgeState& st);
Status decode_bridge_state(std::string_view bytes, BridgeState& out);

}  // namespace nexus::app::bus
