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
//   NotStarted  v1's spawn failure (BusRelay::ask): the runner could not start the send at all, so nothing ran.
//            Settled as not sent, never retried, and the sending AI is told once, in v1's words ("the server could not
//            start the send. Send it again shortly."). The runner reports it; sort_nova_bus_send never returns it;
//   Unknown  cut before its answer, appended or not: settled as unknown, never sent again; the sending AI is told,
//            in v1's words, that it may or may not have reached its addressee (tell);
//   Refused  any other end that is not a success, a timeout or a signal (nova_bus.h sort_nova_bus_send, as v1):
//            nova-bus refused it, the outside bus was down, or nova-secrets and nova-bus could not be run. Settled
//            as not sent, never retried (v1 never retries a send), and the sending AI is told why, in v1's words.
// A message still marked sending that no attempt of this image runs (a crash between the mark and its answer, or a
// finish whose save failed) is unknown too (recover, at start and on every tick): never resent blindly. Settled keys
// are kept for settled_kept_ms, then forgotten.
//
// Each message is a record of its own in the store (OutboxStore), so that one AI's sends cost no other AI's: a change
// writes that message's record alone, one that cannot be written or read holds up no other, and what is kept in memory
// of each is its place, never its text. An AI's sends go one after another, in the order it made them: take_due gives at
// most one for each AI that has none running (BusBridge.tla OnePerSender). How many it may send is not bounded.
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
#include <utility>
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
    NotSent = 4   // refused, or its send could not be started: never sent
};

struct OutboxEntry {
    OutboundMail mail;
    OutboxStage stage = OutboxStage::Pending;
    std::uint64_t accepted_at_ms = 0;
    std::uint64_t next_attempt_ms = 0;  // Pending: not handed to the transport before this time
    std::uint64_t settled_at_ms = 0;    // Relayed, Unknown, NotSent: when
    bool told = false;                  // Unknown, NotSent: the sending AI was told (or there is none left to tell)
    std::uint64_t order = 0;            // the order they were accepted in, across restarts
    std::string detail;                 // Relayed: the outside bus's id for it; Unknown: how it was cut; NotSent:
                                        // what its sender is told after "Not sent to <name>: "
};

// Every message the outbox holds, by key: read whole for a test or the walk alone.
struct BridgeState {
    std::map<std::string, OutboxEntry> entries;
};

// Where the outbox is kept: one record a key.
class OutboxStore {
public:
    virtual ~OutboxStore() = default;
    virtual Status keys(std::vector<std::string>& out) = 0;
    virtual Status get(const std::string& key, std::string& bytes, bool& found) = 0;
    virtual Status put(const std::string& key, const std::string& bytes) = 0;
    virtual Status erase(const std::vector<std::string>& keys) = 0;
};

class MemoryOutboxStore : public OutboxStore {
public:
    Status keys(std::vector<std::string>& out) override {
        out.clear();
        for (const auto& r : records) out.push_back(r.first);
        return Status::Ok();
    }
    Status get(const std::string& key, std::string& bytes, bool& found) override {
        const auto r = records.find(key);
        found = r != records.end();
        bytes = found ? r->second : std::string();
        return Status::Ok();
    }
    Status put(const std::string& key, const std::string& bytes) override {
        records[key] = bytes;
        return Status::Ok();
    }
    Status erase(const std::vector<std::string>& keys) override {
        for (const std::string& key : keys) records.erase(key);
        return Status::Ok();
    }
    std::map<std::string, std::string> records;
};

enum class RelayOutcome : std::uint8_t {
    Relayed = 0,  // the transport took the message (nova-bus send exited 0)
    NotStarted = 1,  // the runner could not start the send (nothing ran): not sent, never tried again, its sender told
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
    std::string file = {};   // its text is in this file of the recipient's, not in body (BridgeReceiveRequest::file)
    std::uint64_t file_bytes = 0;
};

struct [[nodiscard]] InboundResult {
    enum class Kind : std::uint8_t {
        Applied = 0,    // committed to v2's bus: acknowledge
        Duplicate = 1,  // its key was already recorded: acknowledge, nothing applied
        Refused = 2,    // it can never be applied (never_deliverable): acknowledge, once its recipient is told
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
    RefusedRequeued = 6,    // a refused message is made pending again, and so sent again
    AllAtOnce = 7           // every pending message of an AI is started at once
};

// Why recover finds a message sending that no attempt of this image runs: it says so to the message's sender.
enum class RecoverCause : std::uint8_t {
    Restart = 0,        // at start: the last image ended between the mark and its answer
    AnswerNotSaved = 1  // on the tick: an attempt ended, but its answer could not be saved
};

// The refusals of BusEngine::receive_bridge that no later delivery changes: the message's own fault. Any other code, one
// added later too, is the bus's trouble, and the message stays on the outside bus.
bool never_deliverable(std::string_view code);

struct BridgeOptions {
    // How long a settled key (relayed, or unknown or not sent and told) is kept: as long as a retired bridge stream drains.
    std::uint64_t settled_kept_ms = kBridgeDrainMs;
};

class OutsideBridge {
public:
    // Applies an inbound message to v2's bus: BusEngine::receive_bridge.
    using Apply = std::function<SendReceipt(const BridgeReceiveRequest&)>;
    // Tells a v2 AI something about a message it sent: BusEngine::notice.
    using Tell = std::function<Status(const std::string& to_ai, const std::string& subject, const std::string& body)>;

    OutsideBridge(OutboxStore& store, Apply apply, Tell tell = {}, BridgeOptions opts = {});

    // Out. enqueue makes the message durable in the outbox (then the sender may be given its receipt). A key the
    // bridge already holds is a duplicate: nothing changes, *duplicate is set, and the answer is Ok.
    Status enqueue(const OutboundMail& mail, std::uint64_t now_ms, bool* duplicate = nullptr);
    // Of each AI with no send running, its oldest pending message, if due by now_ms, marked sending in the store before
    // it is returned. One whose mark could not be written is left out: nothing is handed to the transport that the store
    // does not say is being sent.
    std::vector<OutboundMail> take_due(std::uint64_t now_ms);
    // Ends the attempt take_due started for key. how: Relayed's outside bus id; Unknown's cause ("it ran past 15 s")
    // or Refused's, in the words the AI is told (NotStarted has v1's own words, and takes none). Refused not_in_flight for a key no attempt of this bridge runs.
    Status finish(const std::string& key, RelayOutcome outcome, std::uint64_t now_ms, std::string how = {});
    // At start and on every tick: every message the store says is sending, which no attempt of this image runs (the
    // last image ended between its mark and its answer, or a finish could not save its answer), is settled unknown,
    // never resent.
    Status recover(std::uint64_t now_ms, RecoverCause cause);
    // How many records could not be read (kept as they are, and never sent).
    std::size_t unreadable() const;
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

    // Every record, read from the store: for tests and the walk.
    Status load(BridgeState& out) const;
    // What the sending AI is told of a message that ended unknown (v1 src/server/bus_relay.cpp outcome).
    static std::string unknown_subject(const OutboundMail& mail);
    static std::string unknown_body(const OutboundMail& mail, std::string_view how);
    static std::string not_sent_subject(const OutboundMail& mail);
    // words: what follows "Not sent to <name>: " (OutboxEntry::detail of a message that ended not sent).
    static std::string not_sent_body(const OutboundMail& mail, std::string_view words);

    void set_fault_for_test(BridgeFault fault);

private:
    // What is kept in memory of a message: never its text.
    struct Place {
        std::string from_ai;
        OutboxStage stage = OutboxStage::Pending;
        std::uint64_t next_attempt_ms = 0;
        std::uint64_t order = 0;
        bool told = false;
    };
    void open_locked();
    Status read_locked(const std::string& key, OutboxEntry& out) const;
    // Writes e under key and, once written, takes its place from it.
    Status write_locked(const std::string& key, const OutboxEntry& e);
    void place_locked(const std::string& key, const OutboxEntry& e);
    void unplace_locked(const std::string& key);
    void settle(OutboxEntry& e, OutboxStage stage, std::uint64_t now_ms, std::string detail);
    void forget_old_locked(std::uint64_t now_ms);

    OutboxStore& store_;
    Apply apply_;
    Tell tell_;
    BridgeOptions opts_;
    mutable std::mutex mu_;
    bool opened_ = false;
    std::uint64_t next_order_ = 1;
    std::size_t unreadable_ = 0;
    std::map<std::string, Place> places_;
    std::map<std::string, std::map<std::uint64_t, std::string>> pending_;  // each AI's, oldest first: order -> key
    std::set<std::string> sending_, untold_;
    std::set<std::pair<std::uint64_t, std::string>> settled_;  // when, key
    std::set<std::string> in_flight_;  // keys this image handed to the transport and has had no answer for
    BridgeFault fault_ = BridgeFault::None;
};

std::string encode_outbox_entry(const OutboxEntry& e);
Status decode_outbox_entry(std::string_view bytes, OutboxEntry& out);

}  // namespace nexus::app::bus
