// The bridge between v2's bus and the outside message bus (app/bus/bridge.h, models/BusBridge.tla): unit tests with
// a fake transport and a fake outside bus, memory stores, a manual clock. No sockets, no programs, no real time.
#include "bridge.h"
#include "bus.h"

#include <cstdio>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace {

using namespace nexus::app::bus;

int g_checks = 0;
int g_failed = 0;

void check(bool cond, const char* msg) {
    ++g_checks;
    if (!cond) {
        ++g_failed;
        std::fprintf(stderr, "CHECK FAILED: %s\n", msg);
    }
}

const char* const kGuid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a4";

// A store whose next commit fails with the given code (a disk error, a conflict that never clears).
class FailingStore final : public StoreBackend {
public:
    std::string fail_code;
    Status load(StoredState& out) override { return inner_.load(out); }
    Status commit(std::uint64_t expected_version, const StoredState& next) override {
        if (!fail_code.empty()) return Status::Refused(fail_code, "the store refused the commit", "fix the store");
        return inner_.commit(expected_version, next);
    }

private:
    MemoryStoreBackend inner_;
};

// The bus and the bridge on memory stores; reopen() is a crash of v2: both objects go, the stores stay.
struct Rig {
    explicit Rig(BusOptions opts = {}) : opts_(opts) {
        open();
        check(bus->init_home(kGuid).ok, "init_home");
        check(bus->add_ai("emma", "studio", {"emma-code"}).ok, "add emma with emma-code outside");
        check(bus->add_ai("rowan", "studio", {"rowan-code"}).ok, "add rowan with rowan-code outside");
    }
    void open() {
        bridge.reset();
        bus.reset();
        bus = std::make_unique<BusEngine>(bus_store, clock, scanner, sink, opts_);
        bus->set_outside_relay_fn([this](const std::string& endpoint, const SendRequest& req) {
            if (!relay_status.ok) return relay_status;
            return bridge->enqueue(
                OutboundMail{req.upstream_id, endpoint, req.from_ai, req.subject, req.body, req.reply_to},
                clock.now_ms());
        });
        bridge = std::make_unique<OutsideBridge>(
            bridge_store, [this](const BridgeReceiveRequest& r) { return bus->receive_bridge(r); },
            [this](const std::string& ai, const std::string& subject, const std::string& body) {
                return bus->notice(ai, subject, body);
            });
        check(bridge->recover(clock.now_ms(), RecoverCause::Restart).ok, "recover");
    }
    BridgeState state() {
        BridgeState st;
        check(bridge->load(st).ok, "bridge state loads");
        return st;
    }
    OutboxStage stage(const std::string& key) {
        const BridgeState st = state();
        const auto it = st.entries.find(key);
        check(it != st.entries.end(), "the key is held");
        return it == st.entries.end() ? OutboxStage::Pending : it->second.stage;
    }
    std::optional<BusMessage> bus_message(const std::string& subject_prefix) const {
        for (const auto& m : bus->snapshot().messages) {
            if (m.subject.rfind(subject_prefix, 0) == 0) return m;
        }
        return std::nullopt;
    }
    std::size_t bus_messages_with_subject(const std::string& subject) const {
        std::size_t n = 0;
        for (const auto& m : bus->snapshot().messages) n += m.subject == subject ? 1u : 0u;
        return n;
    }

    BusOptions opts_;
    MemoryStoreBackend bus_store;
    MemoryStoreBackend bridge_store;
    ManualClock clock{1'796'000'000'000ull};
    BuiltinSecretScanner scanner;
    NullWakeSink sink;
    Status relay_status = Status::Ok();
    std::unique_ptr<BusEngine> bus;
    std::unique_ptr<OutsideBridge> bridge;
};

void test_key_recorded_only_after_relay() {
    std::printf("-- key_recorded_only_after_relay\n");
    Rig rig;
    const SendReceipt rc = rig.bus->send(SendRequest{0, "emma", "rowan-code", "hello", "outside hello", {}, {}});
    check(rc.status.ok && rc.outside_bridge, "send to an outside name is accepted");
    BridgeState st = rig.state();
    check(st.entries.size() == 1, "accepted means durable in the outbox");
    const std::string key = st.entries.begin()->first;
    check(key == rc.message_id, "with no upstream id the key is the bus's message id");
    check(rig.stage(key) == OutboxStage::Pending, "pending, not relayed");

    auto due = rig.bridge->take_due(rig.clock.now_ms());
    check(due.size() == 1 && due[0].key == key && rig.bridge->in_flight(key), "take_due hands it to the transport");
    check(rig.stage(key) == OutboxStage::Sending, "marked sending in the store before the transport has it");
    check(rig.bridge->take_due(rig.clock.now_ms()).empty(), "an attempt in flight is not started twice");

    check(rig.bridge->finish(key, RelayOutcome::Relayed, rig.clock.now_ms()).ok, "finish Relayed");
    st = rig.state();
    check(st.entries.at(key).stage == OutboxStage::Relayed && st.entries.at(key).mail.body.empty(),
          "only a relay that succeeded records the key, and its text is not kept");
    check(rig.bridge->take_due(rig.clock.now_ms() + 100000).empty(), "a relayed message is never sent again");
}

void test_failed_relay_does_not_burn_upstream_id() {
    std::printf("-- failed_relay_does_not_burn_upstream_id (audit 06 M2)\n");
    Rig rig;
    rig.relay_status = Status::Refused("relay_down", "the relay is down", "try again");
    const SendRequest req{0, "emma", "rowan-code", "once", "exactly once", {}, "u-9"};
    const SendReceipt first = rig.bus->send(req);
    check(!first.status.ok && first.status.code == "relay_down", "a relay that fails refuses the send");
    rig.relay_status = Status::Ok();
    const SendReceipt retry = rig.bus->send(req);
    check(retry.status.ok && retry.outside_bridge,
          "the retry with the same upstream id is accepted, not refused as a duplicate");
    const SendReceipt again = rig.bus->send(req);
    check(!again.status.ok && again.status.code == "duplicate_upstream",
          "once relayed, the upstream id is recorded: a third send is a duplicate");
    check(rig.state().entries.size() == 1 && rig.state().entries.count("u-9") == 1,
          "one outbox entry, keyed by the upstream id");
}

// The outside bus as it is: every append is applied (nova-bus send has no idempotency key).
struct FakeOutside {
    std::map<std::string, int> applied;
    void append(const OutboundMail& m) { ++applied[m.key]; }
};

void test_unknown_is_never_resent_and_its_sender_is_told() {
    std::printf("-- unknown_is_never_resent_and_its_sender_is_told\n");
    Rig rig;
    FakeOutside outside;
    check(rig.bus->send(SendRequest{0, "emma", "rowan-code", "cut", "cut after append", {}, "u-cut"}).status.ok,
          "accepted");
    auto due = rig.bridge->take_due(rig.clock.now_ms());
    check(due.size() == 1, "attempt one");
    outside.append(due[0]);  // appended, then the answer is cut
    check(rig.bridge->finish("u-cut", RelayOutcome::Unknown, rig.clock.now_ms(), "it ran past 15 s").ok,
          "finish Unknown");
    check(rig.stage("u-cut") == OutboxStage::Unknown, "settled unknown");
    check(rig.bridge->take_due(rig.clock.now_ms() + 1000000).empty(), "never sent again, however long we wait");
    check(outside.applied["u-cut"] == 1, "appended once: the outside bus applied it once");

    check(rig.bridge->tell(rig.clock.now_ms()) == 1, "its sender is told");
    const std::optional<BusMessage> told = rig.bus_message("Not confirmed");
    check(told && told->to_ai == "emma" && told->from_ai == "nexus", "a notice from nexus to emma");
    check(told &&
              told->body.find("Not confirmed: nova-bus send did not finish (it ran past 15 s), so the message may "
                              "or may not have reached rowan-code. Ask rowan-code before sending it again.") == 0,
          "in v1's words (src/server/bus_relay.cpp)");
    check(rig.bridge->tell(rig.clock.now_ms()) == 0, "told once");
    check(rig.state().entries.at("u-cut").told && rig.state().entries.at("u-cut").mail.body.empty(),
          "marked told, its text dropped");
}

void test_crash_while_sending_is_unknown_not_resent() {
    std::printf("-- crash_while_sending_is_unknown_not_resent\n");
    Rig rig;
    check(rig.bus->send(SendRequest{0, "emma", "rowan-code", "crash", "across a crash", {}, "u-c"}).status.ok,
          "accepted");
    check(rig.bridge->take_due(rig.clock.now_ms()).size() == 1, "in flight, marked sending");
    rig.open();  // v2 crashes between the mark and the answer; the new bridge recovers
    check(!rig.bridge->in_flight("u-c"), "the new image watches no attempt");
    const BridgeState st = rig.state();
    check(st.entries.at("u-c").stage == OutboxStage::Unknown &&
              st.entries.at("u-c").detail == "the server stopped while it ran",
          "a message left sending is unknown: it may have been appended");
    check(rig.bridge->take_due(rig.clock.now_ms() + 1000000).empty(), "and is never resent blindly");
    const Status late = rig.bridge->finish("u-c", RelayOutcome::Relayed, rig.clock.now_ms());
    check(!late.ok && late.code == "not_in_flight", "an answer that outlived the crash is not taken");
    check(rig.bridge->tell(rig.clock.now_ms()) == 1, "its sender is told");
    const std::optional<BusMessage> told = rig.bus_message("Not confirmed");
    check(told && told->body.find("(the server stopped while it ran)") != std::string::npos, "with the cause");
}

void test_tell_survives_a_failed_notice() {
    std::printf("-- tell_survives_a_failed_notice\n");
    MemoryStoreBackend store;
    int calls = 0;
    bool refuse = true;
    OutsideBridge bridge(store, {}, [&](const std::string&, const std::string&, const std::string&) {
        ++calls;
        return refuse ? Status::Refused("store_io", "no", "later") : Status::Ok();
    });
    check(bridge.enqueue(OutboundMail{"k", "rowan-code", "emma", "s", "b", {}}, 0).ok, "queued");
    check(bridge.take_due(0).size() == 1 && bridge.finish("k", RelayOutcome::Unknown, 0).ok, "unknown");
    check(bridge.tell(0) == 0 && calls == 1, "a notice that fails is not marked told");
    refuse = false;
    check(bridge.tell(0) == 1 && calls == 2, "and is told on the next pass");
    OutsideBridge silent(store, {});
    check(silent.tell(0) == 0, "a bridge with no one to tell tells nothing");
}

void test_duplicate_enqueue_collapses() {
    std::printf("-- duplicate_enqueue_collapses\n");
    Rig rig;
    const OutboundMail mail{"k-1", "rowan-code", "emma", "s", "b", {}};
    bool dup = true;
    check(rig.bridge->enqueue(mail, rig.clock.now_ms(), &dup).ok && !dup, "first enqueue");
    check(rig.bridge->enqueue(mail, rig.clock.now_ms(), &dup).ok && dup, "same key while pending: duplicate");
    const auto due = rig.bridge->take_due(rig.clock.now_ms());
    check(due.size() == 1 && rig.bridge->finish("k-1", RelayOutcome::Relayed, rig.clock.now_ms()).ok, "relayed");
    check(rig.bridge->enqueue(mail, rig.clock.now_ms(), &dup).ok && dup, "same key once relayed: duplicate");
    check(rig.state().entries.size() == 1 && rig.stage("k-1") == OutboxStage::Relayed, "nothing queued again");
    check(rig.bridge->enqueue(OutboundMail{"", "rowan-code", "emma", "s", "b", {}}, 0).code == "missing_key",
          "a message without a key is refused");
    check(rig.bridge->enqueue(OutboundMail{"k-2", "", "emma", "s", "b", {}}, 0).code == "missing_endpoint",
          "a message without an outside name is refused");

    // The window between the outbox commit and the bus's upstream-id commit: the bus has not recorded the id, the
    // bridge has; the retry is collapsed onto the first.
    check(rig.bridge->enqueue(OutboundMail{"u-w", "rowan-code", "emma", "s", "b", {}}, rig.clock.now_ms()).ok,
          "outbox has u-w");
    check(rig.bus->send(SendRequest{0, "emma", "rowan-code", "s", "b", {}, "u-w"}).status.ok,
          "the bus's retry is answered");
    check(rig.state().entries.size() == 2, "and is not queued a second time");
}

void test_settled_keys_age_out() {
    std::printf("-- settled_keys_age_out\n");
    MemoryStoreBackend store;
    BridgeOptions opts;
    opts.settled_kept_ms = 1000;
    OutsideBridge bridge(store, {}, [](const std::string&, const std::string&, const std::string&) {
        return Status::Ok();
    }, opts);
    check(bridge.enqueue(OutboundMail{"r", "x-code", "emma", "s", "b", {}}, 0).ok &&
              bridge.enqueue(OutboundMail{"u", "x-code", "emma", "s", "b", {}}, 0).ok &&
              bridge.enqueue(OutboundMail{"p", "x-code", "emma", "s", "b", {}}, 0).ok,
          "three queued");
    check(bridge.take_due(0).size() == 3, "all three sending");
    check(bridge.finish("r", RelayOutcome::Relayed, 10).ok && bridge.finish("u", RelayOutcome::Unknown, 10).ok &&
              bridge.enqueue(OutboundMail{"w", "x-code", "emma", "s", "b", {}}, 10).ok,
          "relayed, unknown, still sending; and one waiting");
    check(bridge.enqueue(OutboundMail{"n1", "x-code", "emma", "s", "b", {}}, 1010).ok, "within the time");
    BridgeState st;
    check(bridge.load(st).ok && st.entries.size() == 5, "nothing forgotten within its time");
    check(bridge.enqueue(OutboundMail{"n2", "x-code", "emma", "s", "b", {}}, 1011).ok, "past the time");
    check(bridge.load(st).ok && st.entries.count("r") == 0 && st.entries.count("u") == 1,
          "a relayed key past its time is forgotten; an unknown one not yet told is kept");
    check(bridge.tell(1011) == 1, "told");
    check(bridge.enqueue(OutboundMail{"n3", "x-code", "emma", "s", "b", {}}, 2000).ok, "later");
    check(bridge.load(st).ok && st.entries.count("u") == 0 && st.entries.count("p") == 1 &&
              st.entries.count("w") == 1,
          "once told and past its time it goes; one sending or pending never does");
}

void test_relayed_text_is_scanned_and_sender_resolved() {
    std::printf("-- relayed_text_is_scanned_and_sender_resolved\n");
    BusOptions opts;
    opts.secret_policy = SecretPolicy::Redact;
    Rig rig(opts);
    std::uint64_t e1 = 0;
    check(rig.bus->open_session("emma", e1, "main", "studio", true).ok, "open emma's tab");
    const std::string secret = "access_token=tok_live_1234567890abcdef";
    const SendReceipt rc = rig.bus->send(SendRequest{e1, {}, "rowan-code", "redact me", "see " + secret, {}, {}});
    check(rc.status.ok, "accepted under Redact");
    const BridgeState st = rig.state();
    check(st.entries.size() == 1, "queued");
    const OutboundMail& m = st.entries.begin()->second.mail;
    check(m.body.find("1234567890abcdef") == std::string::npos, "the relayed body is the redacted one");
    check(m.from_ai == "emma", "the sender is the session's AI, not the empty from_ai of the request");
    check(m.endpoint == "rowan-code", "to the outside name");
}

void test_inbound_applied_once_across_redelivery() {
    std::printf("-- inbound_applied_once_across_redelivery\n");
    Rig rig;
    std::uint64_t e1 = 0;
    check(rig.bus->open_session("emma", e1, "main", "studio", true).ok, "open emma's tab");
    const InboundMail mail{"nexus/emma", "1734870000000-0", "rowan-code", "in-1", "hello from v1", {}};
    const InboundResult first = rig.bridge->receive(mail);
    check(first.kind == InboundResult::Kind::Applied && first.acknowledge() && !first.message_id.empty(),
          "applied: acknowledge");
    // v2 crashes after the commit and before the acknowledgement: the outside bus delivers it again.
    rig.open();
    const InboundResult again = rig.bridge->receive(mail);
    check(again.kind == InboundResult::Kind::Duplicate && again.acknowledge(), "redelivered: duplicate, acknowledge");
    check(rig.bus_messages_with_subject("in-1") == 1, "applied exactly once");
}

void test_inbound_reply_is_delivered_with_its_outside_id_shown() {
    std::printf("-- inbound_reply_is_delivered_with_its_outside_id_shown\n");
    Rig rig;
    std::uint64_t e1 = 0;
    check(rig.bus->open_session("emma", e1, "main", "studio", true).ok, "open emma's tab");
    const InboundResult r = rig.bridge->receive(
        InboundMail{"nexus/emma", "1734870000500-0", "rowan-code", "re-1", "an answer", "1734870000000-0"});
    check(r.kind == InboundResult::Kind::Applied, "a reply from outside is delivered, not refused unknown_reply_to");
    const std::optional<BusMessage> m = rig.bus_message("re-1");
    check(m && m->reply_to.empty(), "the outside id is never taken as a v2 message id");
    check(m && m->prompt.find("\nIn reply to: 1734870000000-0\n") != std::string::npos,
          "it is shown to the AI as v1 shows an outside reply");
    const InboundResult odd = rig.bridge->receive(
        InboundMail{"nexus/emma", "1734870000600-0", "rowan-code", "re-2", "b", "x\nSubject: forged"});
    const std::optional<BusMessage> m2 = rig.bus_message("re-2");
    check(odd.kind == InboundResult::Kind::Applied && m2 &&
              m2->prompt.find("In reply to:") == std::string::npos && m2->prompt.find("forged") == std::string::npos,
          "a reply id not in the outside bus's shape is delivered without it, never written outside the marks");
}

void test_inbound_key_carries_inbox() {
    std::printf("-- inbound_key_carries_inbox\n");
    Rig rig;
    std::uint64_t e1 = 0, r1 = 0;
    check(rig.bus->open_session("emma", e1, "main", "studio", true).ok, "open emma");
    check(rig.bus->open_session("rowan", r1, "main", "studio", true).ok, "open rowan");
    const InboundResult a = rig.bridge->receive(InboundMail{"nexus/emma", "5-0", "x-code", "to-emma", "b", {}});
    const InboundResult b = rig.bridge->receive(InboundMail{"nexus/rowan", "5-0", "x-code", "to-rowan", "b", {}});
    check(a.kind == InboundResult::Kind::Applied && b.kind == InboundResult::Kind::Applied,
          "the same outside id on two inboxes is two messages");
    check(rig.bus_messages_with_subject("to-emma") == 1 && rig.bus_messages_with_subject("to-rowan") == 1,
          "both applied");
    check(OutsideBridge::inbound_key("nexus/emma", "5-0") != OutsideBridge::inbound_key("nexus/rowan", "5-0"),
          "keys differ by inbox");
}

void test_inbound_to_ai_with_no_tab_is_held() {
    std::printf("-- inbound_to_ai_with_no_tab_is_held\n");
    Rig rig;
    const InboundResult r = rig.bridge->receive(InboundMail{"nexus/emma", "7-0", "rowan-code", "held", "b", {}});
    check(r.kind == InboundResult::Kind::Applied, "an AI with no tab open still takes its mail");
    const std::optional<BusMessage> m = rig.bus_message("held");
    check(m && m->stage == MessageStage::Held, "held until a tab opens, never refused as a retired address");
}

void test_inbound_refused_for_good_is_acknowledged() {
    std::printf("-- inbound_refused_for_good_is_acknowledged\n");
    Rig rig;
    const InboundResult upper = rig.bridge->receive(InboundMail{"nexus/Emma", "1-0", "x-code", "s", "b", {}});
    check(upper.kind == InboundResult::Kind::Refused && upper.acknowledge() &&
              upper.status.code == "bad_bridge_stream",
          "a malformed inbox is refused and acknowledged, never left to block the inbox");
    const InboundResult noid = rig.bridge->receive(InboundMail{"nexus/emma", "", "x-code", "s", "b", {}});
    check(noid.kind == InboundResult::Kind::Refused && noid.acknowledge(), "no outside id: refused");
    const InboundResult secret = rig.bridge->receive(
        InboundMail{"nexus/emma", "2-0", "x-code", "s", "access_token=tok_live_1234567890abcdef", {}});
    check(secret.kind == InboundResult::Kind::Refused && secret.status.code == "secret_detected",
          "a secret is refused for good");
}

void test_inbound_store_failure_is_retried() {
    std::printf("-- inbound_store_failure_is_retried\n");
    FailingStore bus_store;
    MemoryStoreBackend bridge_store;
    ManualClock clock;
    BuiltinSecretScanner scanner;
    NullWakeSink sink;
    BusEngine bus(bus_store, clock, scanner, sink);
    check(bus.init_home(kGuid).ok && bus.add_ai("emma").ok, "bus set up");
    OutsideBridge bridge(bridge_store, [&](const BridgeReceiveRequest& r) { return bus.receive_bridge(r); });
    const InboundMail mail{"nexus/emma", "9-0", "x-code", "s", "b", {}};
    for (const char* code : {"store_io", "cas_conflict", "corrupt_store", "read_only"}) {
        bus_store.fail_code = code;
        const InboundResult r = bridge.receive(mail);
        check(r.kind == InboundResult::Kind::Retry && !r.acknowledge(),
              "a store failure is not acknowledged: the outside bus delivers it again");
    }
    bus_store.fail_code.clear();
    const InboundResult r = bridge.receive(mail);
    check(r.kind == InboundResult::Kind::Applied, "applied once the store takes it");
    OutsideBridge unwired(bridge_store, {});
    check(!unwired.receive(mail).acknowledge(), "a bridge with no bus acknowledges nothing");
}

void test_outbound_store_failure() {
    std::printf("-- outbound_store_failure\n");
    FailingStore store;
    OutsideBridge bridge(store, {});
    store.fail_code = "store_io";
    check(bridge.enqueue(OutboundMail{"k", "rowan-code", "emma", "s", "b", {}}, 0).code == "store_io",
          "no receipt without the outbox commit");
    store.fail_code.clear();
    check(bridge.enqueue(OutboundMail{"k", "rowan-code", "emma", "s", "b", {}}, 0).ok, "taken once the store is back");
    store.fail_code = "store_io";
    check(bridge.take_due(0).empty() && !bridge.in_flight("k"),
          "nothing is handed to the transport that the store does not say is being sent");
    store.fail_code.clear();
    check(bridge.take_due(0).size() == 1, "sending once the mark is written");
    store.fail_code = "store_io";
    check(!bridge.finish("k", RelayOutcome::Relayed, 0).ok, "the relayed record could not be written");
    store.fail_code.clear();
    BridgeState st;
    check(bridge.load(st).ok && st.entries.at("k").stage == OutboxStage::Sending, "the store still says sending");
    check(bridge.take_due(0).empty(), "it is not resent");
    OutsideBridge next(store, {});  // the next start
    check(next.recover(0, RecoverCause::Restart).ok && next.load(st).ok && st.entries.at("k").stage == OutboxStage::Unknown,
          "and the next start settles it unknown: it may have been appended");
}

void test_next_due() {
    std::printf("-- next_due\n");
    Rig rig;
    std::uint64_t at = 0;
    check(!rig.bridge->next_due(at), "nothing pending: no next attempt");
    check(rig.bridge->enqueue(OutboundMail{"a", "rowan-code", "emma", "s", "b", {}}, 100).ok, "a");
    check(rig.bridge->enqueue(OutboundMail{"b", "rowan-code", "emma", "s", "b", {}}, 200).ok, "b");
    check(rig.bridge->next_due(at) && at == 100, "the earliest");
    check(rig.bridge->take_due(150).size() == 1, "a starts");
    check(rig.bridge->next_due(at) && at == 200, "one sending is not waited for");
    check(rig.bridge->finish("a", RelayOutcome::NotStarted, 150).ok, "a could not start");
    check(rig.bridge->next_due(at) && at == 200, "a is not waited for again");
    check(rig.bridge->take_due(200).size() == 1 && !rig.bridge->next_due(at), "b starts, and nothing is pending");
}

void test_codec() {
    std::printf("-- codec\n");
    BridgeState st;
    OutboxEntry e;
    e.mail = OutboundMail{"k1", "rowan-code", "emma", "subj", std::string("body\0with nul", 13), "re-1"};
    e.stage = OutboxStage::Unknown;
    e.accepted_at_ms = 5;
    e.next_attempt_ms = 9;
    e.settled_at_ms = 11;
    e.told = true;
    e.detail = "it ran past 15 s";
    st.entries.emplace("k1", e);
    OutboxEntry r;
    r.mail.key = "k0";
    r.mail.endpoint = "x";
    r.stage = OutboxStage::Relayed;
    st.entries.emplace("k0", r);
    const std::string bytes = encode_bridge_state(st);
    BridgeState back;
    check(decode_bridge_state(bytes, back).ok, "round trip decodes");
    const OutboxEntry& b = back.entries.at("k1");
    check(back.entries.size() == 2 && b.mail == e.mail && b.stage == OutboxStage::Unknown &&
              b.next_attempt_ms == 9 && b.settled_at_ms == 11 && b.told && b.detail == "it ran past 15 s" &&
              back.entries.at("k0").stage == OutboxStage::Relayed,
          "round trip keeps everything");
    for (std::size_t cut = 0; cut < bytes.size(); ++cut) {
        BridgeState t;
        if (decode_bridge_state(bytes.substr(0, cut), t).ok) {
            check(false, "a truncated record decodes");
            break;
        }
    }
    BridgeState t;
    check(decode_bridge_state(bytes + "x", t).code == "corrupt_store", "trailing bytes refused");
    check(decode_bridge_state("garbage", t).code == "corrupt_store", "not a bridge record");
    std::string bad_stage = encode_bridge_state(BridgeState{{{"k", r}}});
    // The stage field's low byte: after it come four more numbers and the detail's length (encode_bridge_state).
    bad_stage[bad_stage.size() - 8 * 6] = 9;
    check(!decode_bridge_state(bad_stage, t).ok, "an unknown stage is refused");

    // NXBRIDGE4 round-trip and truncation safety with SprintClaimIntent records (while NXBRIDGE3 without sprint_claims
    // stays byte-compatible above).
    SprintClaimIntent sc;
    sc.key = "emma#1796000010000-0";
    sc.inbox = "emma";
    sc.outside_id = "1796000010000-0";
    sc.reply_to = "1796000000000-0";
    sc.subject = "DEAL card-42";
    sc.raw_body = std::string("raw\0deal", 8);
    sc.card_ids = {"card-42", "card-43"};
    sc.stage = SprintClaimStage::Claimed;
    sc.taken_body = "Brief for card-42";
    sc.outside_note = "[sprint deal]";
    sc.started_at_ms = 77;
    st.sprint_claims.emplace(sc.key, sc);
    const std::string bytes4 = encode_bridge_state(st);
    check(bytes4.rfind("NXBRIDGE4", 0) == 0, "sprint claims encode under NXBRIDGE4");
    BridgeState back4;
    check(decode_bridge_state(bytes4, back4).ok, "NXBRIDGE4 round trip decodes");
    check(back4.entries.size() == 2 && back4.sprint_claims.size() == 1 && back4.sprint_claims.at(sc.key) == sc,
          "NXBRIDGE4 preserves outbox entries and sprint claim intents");
    for (std::size_t cut = 0; cut < bytes4.size(); ++cut) {
        BridgeState trunc;
        if (decode_bridge_state(bytes4.substr(0, cut), trunc).ok) {
            check(false, "a truncated NXBRIDGE4 record decodes");
            break;
        }
    }
}

void test_faults_do_what_the_witnesses_say() {
    std::printf("-- faults_do_what_the_witnesses_say\n");
    {
        Rig rig;
        rig.bridge->set_fault_for_test(BridgeFault::RecordBeforeRelay);
        check(rig.bridge->enqueue(OutboundMail{"k", "rowan-code", "emma", "s", "b", {}}, 0).ok, "queued");
        check(rig.bridge->take_due(0).size() == 1, "started");
        check(rig.bridge->finish("k", RelayOutcome::Refused, 0).ok, "refused");
        check(rig.stage("k") == OutboxStage::Relayed && rig.bridge->take_due(1000000).empty(),
              "record-before-relay: a refused message is recorded relayed (lost untold)");
    }
    {
        Rig rig;
        rig.bridge->set_fault_for_test(BridgeFault::ResendUnknown);
        check(rig.bridge->enqueue(OutboundMail{"k", "rowan-code", "emma", "s", "b", {}}, 0).ok, "queued");
        const auto one = rig.bridge->take_due(0);
        check(one.size() == 1 && rig.bridge->finish("k", RelayOutcome::Unknown, 0).ok, "cut");
        check(rig.bridge->take_due(1000).size() == 1, "resend: a message that may have been appended is sent again");
    }
    {
        Rig rig;
        std::uint64_t e1 = 0;
        check(rig.bus->open_session("emma", e1, "main", "studio", true).ok, "open emma");
        rig.bridge->set_fault_for_test(BridgeFault::NoDedupe);
        const InboundMail mail{"nexus/emma", "1-0", "x-code", "twice", "b", {}};
        check(rig.bridge->receive(mail).kind == InboundResult::Kind::Applied &&
                  rig.bridge->receive(mail).kind == InboundResult::Kind::Applied &&
                  rig.bus_messages_with_subject("twice") == 2,
              "no-dedupe: a redelivery is applied twice");
    }
    {
        FailingStore store;
        OutsideBridge bridge(store, {});
        bridge.set_fault_for_test(BridgeFault::RecoverInFlight);
        check(bridge.enqueue(OutboundMail{"k", "rowan-code", "emma", "s", "b", {}}, 0).ok && bridge.take_due(0).size() == 1,
              "in flight");
        BridgeState st;
        check(bridge.recover(0, RecoverCause::AnswerNotSaved).ok && bridge.load(st).ok &&
                  st.entries.at("k").stage == OutboxStage::Unknown,
              "recover-in-flight: a message its attempt still runs is taken from it");
    }
    {
        Rig rig;
        rig.bridge->set_fault_for_test(BridgeFault::RefusedRequeued);
        check(rig.bridge->enqueue(OutboundMail{"k", "rowan-code", "emma", "s", "b", {}}, 0).ok, "queued");
        check(rig.bridge->take_due(0).size() == 1 && rig.bridge->finish("k", RelayOutcome::Refused, 0, "no").ok,
              "refused");
        check(rig.bridge->take_due(1000).size() == 1, "refused-requeued: a refused message is sent again");
    }
    {
        Rig rig;
        rig.bridge->set_fault_for_test(BridgeFault::KeyWithoutInbox);
        (void)rig.bridge->receive(InboundMail{"nexus/emma", "1-0", "x-code", "first", "b", {}});
        const InboundResult r = rig.bridge->receive(InboundMail{"nexus/rowan", "1-0", "x-code", "second", "b", {}});
        check(r.kind == InboundResult::Kind::Duplicate && rig.bus_messages_with_subject("second") == 0,
              "key-without-inbox: another inbox's message is taken for a duplicate and lost");
    }
    {
        Rig rig;
        rig.bridge->set_fault_for_test(BridgeFault::NoSprintClaimIntent);
        check(rig.bridge->begin_sprint_claim("emma", "900-1", {}, "DEAL c1", "raw", {"c1"}, 10).ok,
              "no-sprint-claim-intent: begin_sprint_claim starts wake in memory");
        rig.open();  // crash while wake claimed c1 outside
        std::vector<SprintClaimIntent> pending;
        check(rig.bridge->pending_sprint_claims(pending).ok && pending.empty(),
              "no-sprint-claim-intent: crash leaves no durable intent to recover or release the taken card");
    }
}

void test_refused_is_told_and_never_retried() {
    std::printf("-- refused_is_told_and_never_retried\n");
    Rig rig;
    check(rig.bus->send(SendRequest{0, "emma", "rowan-code", "nope", "refused", {}, "u-r"}).status.ok, "accepted");
    check(rig.bridge->take_due(rig.clock.now_ms()).size() == 1, "sending");
    check(rig.bridge->finish("u-r", RelayOutcome::Refused, rig.clock.now_ms(), "nova-bus: no hook has read rowan-code")
              .ok,
          "finish Refused");
    check(rig.stage("u-r") == OutboxStage::NotSent, "settled not sent");
    check(rig.bridge->take_due(rig.clock.now_ms() + 1000000).empty(), "never retried, however long we wait");
    check(rig.bridge->tell(rig.clock.now_ms()) == 1, "its sender is told");
    const std::optional<BusMessage> told = rig.bus_message("Not sent");
    check(told && told->to_ai == "emma" &&
              told->body.find("Not sent to rowan-code: nova-bus: no hook has read rowan-code. Send it again once that "
                              "is put right.") == 0,
          "in v1's words, with nova-bus's cause");
}

// v1's spawn failure (src/server/bus_relay.cpp BusRelay::ask): one attempt, the sender told once, in v1's words.
void test_not_started_is_told_once_and_never_retried() {
    std::printf("-- not_started_is_told_once_and_never_retried\n");
    Rig rig;
    check(rig.bus->send(SendRequest{0, "emma", "rowan-code", "stuck", "not started", {}, "u-s"}).status.ok, "accepted");
    check(rig.bridge->take_due(rig.clock.now_ms()).size() == 1, "sending");
    check(rig.bridge->finish("u-s", RelayOutcome::NotStarted, rig.clock.now_ms()).ok, "finish NotStarted");
    check(rig.stage("u-s") == OutboxStage::NotSent, "settled not sent");
    std::uint64_t at = 0;
    check(!rig.bridge->next_due(at) && rig.bridge->take_due(rig.clock.now_ms() + 1000000).empty(),
          "never retried, however long we wait");
    check(rig.bridge->tell(rig.clock.now_ms()) == 1 && rig.bridge->tell(rig.clock.now_ms()) == 0,
          "its sender is told, once");
    const std::optional<BusMessage> told = rig.bus_message("Not sent");
    check(told && told->to_ai == "emma" &&
              told->body == "Not sent to rowan-code: the server could not start the send. Send it again shortly.\n"
                            "Its subject: stuck",
          "in v1's words");
}

// A cause that is a whole sentence (v1's words for a bad name) keeps its one full stop.
void test_refused_words_have_one_full_stop() {
    std::printf("-- refused_words_have_one_full_stop\n");
    Rig rig;
    check(rig.bus->send(SendRequest{0, "emma", "rowan-code", "named", "bad name", {}, "u-n"}).status.ok, "accepted");
    check(rig.bridge->take_due(rig.clock.now_ms()).size() == 1, "sending");
    check(rig.bridge->finish("u-n", RelayOutcome::Refused, rig.clock.now_ms(), "a sentence.").ok, "finish Refused");
    check(rig.bridge->tell(rig.clock.now_ms()) == 1, "told");
    const std::optional<BusMessage> told = rig.bus_message("Not sent");
    check(told && told->body.rfind("Not sent to rowan-code: a sentence. Send it again once that is put right.", 0) == 0,
          "one full stop");
}

void test_removed_sender_still_ages_out() {
    std::printf("-- removed_sender_still_ages_out\n");
    Rig rig;
    check(rig.bus->send(SendRequest{0, "emma", "rowan-code", "gone", "b", {}, "u-g"}).status.ok, "accepted");
    check(rig.bridge->take_due(rig.clock.now_ms()).size() == 1 &&
              rig.bridge->finish("u-g", RelayOutcome::Unknown, rig.clock.now_ms()).ok,
          "unknown");
    check(rig.bus->remove_ai("emma").ok, "emma removed");
    check(rig.bridge->tell(rig.clock.now_ms()) == 1 && rig.state().entries.at("u-g").told,
          "no one to tell: marked told");
    rig.clock.advance(BridgeOptions{}.settled_kept_ms + 1);
    check(rig.bridge->enqueue(OutboundMail{"later", "rowan-code", "rowan", "s", "b", {}}, rig.clock.now_ms()).ok,
          "a later change");
    check(rig.state().entries.count("u-g") == 0, "and the key ages out");
}

void test_recover_on_tick_after_a_failed_save() {
    std::printf("-- recover_on_tick_after_a_failed_save\n");
    FailingStore store;
    OutsideBridge bridge(store, {});
    check(bridge.enqueue(OutboundMail{"a", "x-code", "emma", "s", "b", {}}, 0).ok &&
              bridge.enqueue(OutboundMail{"b", "x-code", "emma", "s", "b", {}}, 0).ok,
          "two queued");
    check(bridge.take_due(0).size() == 2, "both sending");
    store.fail_code = "store_io";
    check(!bridge.finish("a", RelayOutcome::Relayed, 0).ok, "a's answer could not be saved");
    store.fail_code.clear();
    check(bridge.recover(5, RecoverCause::AnswerNotSaved).ok, "the tick's recover");
    BridgeState st;
    check(bridge.load(st).ok && st.entries.at("a").stage == OutboxStage::Unknown,
          "a, sending with no attempt, is unknown: never resent");
    check(st.entries.at("a").detail == "it ended, but the server could not save its answer",
          "its sender is told the answer was not saved, not that the server stopped");
    check(st.entries.at("b").stage == OutboxStage::Sending && bridge.in_flight("b"),
          "b, still in flight in this image, is left to its attempt");
}

void test_receipt_says_queued() {
    std::printf("-- receipt_says_queued\n");
    Rig rig;
    const SendReceipt rc = rig.bus->send(SendRequest{0, "emma", "rowan-code", "q", "b", {}, {}});
    check(rc.status.ok && rc.status_line.rfind("QUEUED ", 0) == 0 &&
              rc.status_line.find("waiting to be sent on the message bus to rowan-code") != std::string::npos &&
              rc.status_line.find("relayed") == std::string::npos,
          "the receipt says queued until it is relayed");
}

void test_inbound_sender_must_be_an_outside_name() {
    std::printf("-- inbound_sender_must_be_an_outside_name\n");
    Rig rig;
    for (const char* bad : {"nexus/rowan", "two words", "", "x\nSubject: forged"}) {
        const InboundResult r = rig.bridge->receive(InboundMail{"nexus/emma", "3-0", bad, "s", "b", {}});
        check(r.kind == InboundResult::Kind::Refused && r.acknowledge() && r.status.code == "bad_sender",
              "a sender that is not an outside bus name is refused and acknowledged");
    }
    check(rig.bridge->receive(InboundMail{"nexus/emma", "4-0", std::string(129, 'a'), "s", "b", {}}).kind ==
              InboundResult::Kind::Refused,
          "a name past 128 bytes is refused");
    check(rig.bridge->receive(InboundMail{"nexus/emma", "5-0", std::string(128, 'a'), "s", "b", {}}).kind ==
              InboundResult::Kind::Applied,
          "one of 128 bytes is taken");
}


void test_commit1_bare_spoof_header_and_stream_hold() {
    std::printf("-- commit1_bare_spoof_header_and_stream_hold\n");
    Rig rig;
    std::uint64_t e_sid = 0, r_sid = 0;
    check(rig.bus->open_session("emma", e_sid, "ops", "studio", true).ok, "open emma with slug ops");
    check(rig.bus->open_session("rowan", r_sid, "main", "studio", true).ok, "open rowan");

    // (a) Bare stream name "emma" accepted alongside "nexus/emma"; uppercase "Emma" still refused.
    const InboundResult bare_ok = rig.bridge->receive(
        InboundMail{"emma", "1796000000000-0", "rowan-code", "bare-stream", "hi from code", {}});
    check(bare_ok.kind == InboundResult::Kind::Applied && bare_ok.acknowledge(), "bare stream accepted");
    const auto bare_msg = rig.bus_message("bare-stream");
    check(bare_msg.has_value() &&
              bare_msg->prompt.rfind(
                  "Message from rowan-code on the message bus (id 1796000000000-0)\nSent: 2026-11-30T00:53:20Z\n",
                  0) == 0,
          "outside header uses Message from <sender> on the message bus (id <outside_id>) and Sent UTC");

    const InboundResult no_ts = rig.bridge->receive(
        InboundMail{"emma", "0-1", "sprint", "DEAL", "card@1", {}});
    const auto no_ts_msg = rig.bus_message("DEAL");
    check(no_ts.kind == InboundResult::Kind::Applied && no_ts_msg.has_value() &&
              no_ts_msg->prompt.rfind(
                  "Message from sprint on the message bus (id 0-1)\nSent: at a time not known\n", 0) == 0,
          "sprint sender allowed and 0-ms stream id prints Sent: at a time not known");

    const InboundResult bare_upper = rig.bridge->receive(InboundMail{"Emma", "11-0", "rowan-code", "s", "b", {}});
    check(bare_upper.kind == InboundResult::Kind::Refused && bare_upper.status.code == "bad_bridge_stream",
          "uppercase bare stream refused");

    // (d) Spoof & look-alike sender wall (case-insensitive): own AIs, nexus, nexus-*, nexus.*, <ai>-<digits>, <ai>.<digits>, <ai>-<slug>.
    int idx = 20;
    for (const char* spoof : {"emma", "EMMA", "rowan", "Rowan", "nexus", "NEXUS",
                              "nexus-rowan-1", "nexus-emma", "nexus.emma.1",
                              "rowan-202", "ROWAN-1", "emma.1", "EMMA.99", "emma-ops", "EMMA-OPS"}) {
        const std::string oid = std::to_string(++idx) + "-0";
        const InboundResult res = rig.bridge->receive(InboundMail{"emma", oid, spoof, "spoof-subj", "spoof-body", {}});
        check(res.kind == InboundResult::Kind::Refused && res.acknowledge() && res.status.code == "own_ai_sender",
              spoof);
    }
    check(rig.bus_messages_with_subject("spoof-subj") == 0, "no spoofed sender ever entered BusState");

    // Tombstoned own AI name is ALSO blocked from spoofing!
    check(rig.bus->add_ai("retired-ai", "studio").ok && rig.bus->remove_ai("retired-ai").ok, "add & remove retired-ai");
    const InboundResult tomb = rig.bridge->receive(InboundMail{"emma", "99-0", "RETIRED-AI", "tomb", "b", {}});
    check(tomb.kind == InboundResult::Kind::Refused && tomb.status.code == "own_ai_sender",
          "tombstoned local AI cannot be spoofed from outside");

    // Permanent <server_guid>.<id> session identity is ALSO blocked from spoofing!
    const std::string guid_spoof = rig.bus->snapshot().server_guid + ".1";
    const InboundResult perm_spoof =
        rig.bridge->receive(InboundMail{"emma", "100-0", guid_spoof, "guid-spoof", "b", {}});
    check(perm_spoof.kind == InboundResult::Kind::Refused && perm_spoof.status.code == "own_ai_sender",
          "permanent <server_guid>.<id> identity cannot be spoofed from outside");

    // (e) Off-duty, stopped, and signed-out AIs return Retry (!acknowledge()) with v1's exact words and show up in who!
    check(rig.bus->set_duty("rowan", Duty::Off, {}, "lunch").ok, "rowan off duty");
    const InboundResult hold_off = rig.bridge->receive(
        InboundMail{"rowan", "1796000005000-0", "emma-code", "while-off", "wait on stream", {}});
    check(hold_off.kind == InboundResult::Kind::Retry && !hold_off.acknowledge(),
          "off-duty recipient leaves outside mail on stream (Retry)");
    check(hold_off.status.message ==
              "rowan is off duty; the message stays in its inbox and is delivered when it is back.",
          "v1 exact off-duty refusal words");
    check(rig.bus_messages_with_subject("while-off") == 0, "not taken into BusState while off duty");
    const std::string who_off = rig.bus->who_for("emma", "rowan", {});
    check(who_off.find("waiting\t1 messages from other AIs") != std::string::npos,
          "who counts stream-held outside mail while off duty");
    const std::string pend_off = rig.bus->pending_summary(r_sid);
    check(pend_off ==
              "Waiting 1\nMessage from emma-code on the message bus (id 1796000005000-0)  while-off  (waiting on the message bus)",
          "pending_summary shows stream-held outside mail with id and waiting on the message bus");

    // Back on duty, now stopped by person -> still Retry with v1's exact stopped words!
    check(rig.bus->set_duty("rowan", Duty::On).ok, "rowan back on duty");
    check(rig.bus->stop_by_person("rowan").ok, "rowan stopped by person");
    const InboundResult hold_stop = rig.bridge->receive(
        InboundMail{"rowan", "1796000005000-0", "emma-code", "while-off", "wait on stream", {}});
    check(hold_stop.kind == InboundResult::Kind::Retry && !hold_stop.acknowledge() &&
              hold_stop.status.message ==
                  "rowan is stopped by the person; the message stays in its inbox and is delivered once the person prompts rowan.",
          "v1 exact stopped-by-person words");

    // Prompted by person, now signed out -> Retry with v1's exact signed-out words!
    check(rig.bus->prompted_by_person("rowan").ok, "person prompts rowan");
    RuntimeAvailability av;
    av.signed_out = true;
    rig.bus->set_availability("rowan", av);
    const InboundResult hold_sign = rig.bridge->receive(
        InboundMail{"rowan", "1796000005000-0", "emma-code", "while-off", "wait on stream", {}});
    check(hold_sign.kind == InboundResult::Kind::Retry && !hold_sign.acknowledge() &&
              hold_sign.status.message == "Sign in to the recipient's account to receive this message.",
          "v1 exact signed-out words");

    // Signed back in -> redelivery now applies once and clears the stream-held waiting entry!
    rig.bus->set_availability("rowan", RuntimeAvailability{});
    const InboundResult landed = rig.bridge->receive(
        InboundMail{"rowan", "1796000005000-0", "emma-code", "while-off", "wait on stream", {}});
    check(landed.kind == InboundResult::Kind::Applied && landed.acknowledge(),
          "redelivery after sign-in applies and acknowledges");
    check(rig.bus_messages_with_subject("while-off") == 1, "delivered once");
    check(rig.bus->outside_waiting_for_ai("rowan").empty(), "stream-held entry cleared once applied");

    // Refusal logger callback & sender roster allowlist: logs stream/id/sender/reason with ZERO subject or body text!
    std::vector<BridgeRefusalLog> logs;
    rig.bus->set_bridge_refusal_log_fn([&](const BridgeRefusalLog& entry) { logs.push_back(entry); });
    rig.bus->set_outside_sender_allow_fn([](const std::string&, const std::string& sender_low) {
        return sender_low == "rowan-code" || sender_low == "emma-code";
    });
    const InboundResult unlisted = rig.bridge->receive(
        InboundMail{"emma", "200-0", "stranger-bot", "SECRET_SUBJECT_NEVER_LOG", "SECRET_BODY_NEVER_LOG", {}});
    check(unlisted.kind == InboundResult::Kind::Refused && unlisted.acknowledge() &&
              unlisted.status.code == "outside_sender_not_in_roster",
          "unlisted outside sender refused and acknowledged");
    const InboundResult spoof2 = rig.bridge->receive(
        InboundMail{"emma", "201-0", "rowan", "SECRET_SUBJECT_NEVER_LOG", "SECRET_BODY_NEVER_LOG", {}});
    check(spoof2.kind == InboundResult::Kind::Refused && spoof2.status.code == "own_ai_sender",
          "spoofed own AI refused");
    const InboundResult sprint_ok = rig.bridge->receive(
        InboundMail{"emma", "202-0", "sprint", "STREAM LANDED", "done", {}});
    check(sprint_ok.kind == InboundResult::Kind::Applied,
          "sprint sender is always admitted even when sender roster filter is active");
    check(logs.size() == 2, "two refusals logged");
    for (const auto& l : logs) {
        const std::string joined = l.stream_name + "|" + l.upstream_id + "|" + l.sender_name + "|" + l.code + "|" + l.reason;
        check(joined.find("SECRET_SUBJECT_NEVER_LOG") == std::string::npos &&
                  joined.find("SECRET_BODY_NEVER_LOG") == std::string::npos,
              "refusal log never carries subject or body");
    }

    // Non-sender permanent refusals (retired_address / bad_subject) also log with zero message text!
    const InboundResult bad_ret = rig.bridge->receive(
        InboundMail{"nexus/no-such-ai", "203-0", "rowan-code", "SECRET_SUBJECT_NEVER_LOG", "SECRET_BODY_NEVER_LOG", {}});
    check(bad_ret.kind == InboundResult::Kind::Refused && bad_ret.status.code == "retired_address",
          "unknown prefixed stream refused as retired_address");
    check(logs.size() == 3 && logs.back().code == "retired_address" &&
              logs.back().reason.find("SECRET_SUBJECT_NEVER_LOG") == std::string::npos &&
              logs.back().reason.find("SECRET_BODY_NEVER_LOG") == std::string::npos,
          "non-sender permanent refusal logged without message text");

    // Shared BusEngine::outside_wake_refusal covers hold_for_person (await_person), signed_out, out_of_credits, and unknown AI!
    check(!rig.bus->outside_wake_refusal("no-such-ai").empty(), "unknown AI has wake refusal");
    check(rig.bus->outside_wake_refusal("rowan").empty(), "awake rowan has empty wake refusal");
    check(rig.bus->hold_for_person("rowan").ok && !rig.bus->stopped("rowan") && rig.bus->awaiting_person("rowan"),
          "hold_for_person sets await_person without stopped");
    check(rig.bus->outside_wake_refusal("rowan").find("stopped by the person") != std::string::npos,
          "outside_wake_refusal catches await_person");
    check(rig.bus->prompted_by_person("rowan").ok && rig.bus->outside_wake_refusal("rowan").empty(),
          "prompted_by_person clears await_person refusal");
    RuntimeAvailability ooc;
    ooc.out_of_credits = true;
    rig.bus->set_availability("rowan", ooc);
    check(rig.bus->outside_wake_refusal("rowan").find("out of credits") != std::string::npos,
          "outside_wake_refusal catches out_of_credits");
    rig.bus->set_availability("rowan", RuntimeAvailability{});
}

void test_sprint_claim_intent_crash_recovery_and_dedupe() {
    std::printf("-- sprint_claim_intent_crash_recovery_and_dedupe\n");

    // 1. Normal lifecycle: begin_sprint_claim -> note_sprint_claimed -> commit_sprint_claim -> clears durable intent.
    {
        Rig rig;
        std::uint64_t e_sid = 0;
        check(rig.bus->open_session("emma", e_sid, "main", "studio", true).ok, "open emma session");
        check(rig.bridge
                  ->begin_sprint_claim("emma", "1796000010000-0", {}, "DEAL C-101", "raw deal C-101", {"C-101"},
                                       rig.clock.now_ms())
                  .ok,
              "begin_sprint_claim persists Claiming intent");
        check(rig.bridge->claiming_sprint_deal("emma#1796000010000-0"), "in-memory claiming flag active");
        check(rig.state().sprint_claims.count("emma#1796000010000-0") == 1 &&
                  rig.state().sprint_claims.at("emma#1796000010000-0").stage == SprintClaimStage::Claiming,
              "durable intent stored on disk before wake runs");
        std::vector<SprintClaimIntent> live_pending;
        check(rig.bridge->pending_sprint_claims(live_pending).ok && live_pending.empty(),
              "active claim in this image is not listed as orphaned startup recovery");

        const auto found_claiming = rig.bridge->find_sprint_claim("emma", "1796000010000-0");
        check(found_claiming.has_value() && found_claiming->stage == SprintClaimStage::Claiming,
              "find_sprint_claim returns active Claiming intent");
        check(rig.bridge
                  ->note_sprint_claimed("emma", "1796000010000-0", "Card C-101 brief", "[sprint deal]",
                                        rig.clock.now_ms())
                  .ok,
              "note_sprint_claimed persists Claimed brief");
        const auto found_claimed = rig.bridge->find_sprint_claim("emma", "1796000010000-0");
        check(found_claimed.has_value() && found_claimed->stage == SprintClaimStage::Claimed &&
                  found_claimed->taken_body == "Card C-101 brief",
              "find_sprint_claim returns saved Claimed brief");
        check(rig.state().sprint_claims.count("emma#1796000010000-0") == 1 &&
                  rig.state().sprint_claims.at("emma#1796000010000-0").stage == SprintClaimStage::Claimed,
              "stage upgraded to Claimed");

        const InboundResult committed =
            rig.bridge->commit_sprint_claim("emma", "1796000010000-0", {}, {}, rig.clock.now_ms());
        check(committed.kind == InboundResult::Kind::Applied && committed.acknowledge(),
              "commit_sprint_claim delivers brief turn and acknowledges");
        check(!rig.bridge->claiming_sprint_deal("emma#1796000010000-0") && rig.state().sprint_claims.empty(),
              "commit_sprint_claim clears both in-memory flag and durable intent");
        const auto msg = rig.bus_message("DEAL C-101");
        check(msg && msg->body == "Card C-101 brief" &&
                  msg->prompt.find("Message from sprint on the message bus (id 1796000010000-0)") != std::string::npos &&
                  msg->prompt.find("[sprint deal]") != std::string::npos,
              "turn carries wake's taken brief, outside note, and outside id");
    }

    // 2. Crash during nova-sprint wake after card was claimed outside:
    //    startup pending_sprint_claims -> resolve_sprint_claim_recovered -> Redis replay deduplicated!
    {
        Rig rig;
        std::uint64_t e_sid = 0;
        check(rig.bus->open_session("emma", e_sid, "main", "studio", true).ok, "open emma session");
        check(rig.bridge
                  ->begin_sprint_claim("emma", "1796000020000-0", "1796000000000-0", "DEAL C-202", "raw deal C-202",
                                       {"C-202"}, rig.clock.now_ms())
                  .ok,
              "begin_sprint_claim before crash");

        // Crash v2 while nova-sprint wake already claimed C-202 in external Postgres!
        rig.open();

        std::vector<SprintClaimIntent> pending;
        check(rig.bridge->pending_sprint_claims(pending).ok && pending.size() == 1,
              "surviving SprintClaimIntent found after crash");
        if (pending.size() == 1) {
            check(pending[0].inbox == "emma" && pending[0].outside_id == "1796000020000-0" &&
                      pending[0].card_ids == std::vector<std::string>{"C-202"},
                  "surviving intent retains inbox, outside_id, and card_ids");
        }

        const InboundResult rec = rig.bridge->resolve_sprint_claim_recovered(
            "emma", "1796000020000-0", "Recovered brief for C-202", "[sprint deal recovered]", rig.clock.now_ms());
        check(rec.kind == InboundResult::Kind::Applied && rec.acknowledge(),
              "resolve_sprint_claim_recovered delivers brief turn");
        check(rig.state().sprint_claims.empty(), "durable intent cleared after recovery");

        // Now Redis replays the unacked DEAL message on stream "emma": BusEngine must deduplicate it!
        const InboundResult replay = rig.bridge->receive(InboundMail{
            "emma", "1796000020000-0", "sprint", "DEAL C-202", "raw deal C-202", "1796000000000-0"});
        check(replay.kind == InboundResult::Kind::Duplicate && replay.acknowledge(),
              "replayed DEAL stream entry after crash recovery is deduplicated and acknowledged");
        check(rig.bus_messages_with_subject("DEAL C-202") == 1, "DEAL C-202 delivered exactly once");
    }

    // 3. Crash during nova-sprint wake when card was NOT taken (or released back via nova-sprint release):
    //    pending_sprint_claims -> resolve_sprint_claim_released clears intent with zero turns.
    {
        Rig rig;
        std::uint64_t e_sid = 0;
        check(rig.bus->open_session("emma", e_sid, "main", "studio", true).ok, "open emma session");
        check(rig.bridge
                  ->begin_sprint_claim("emma", "1796000030000-0", {}, "DEAL C-303", "raw deal C-303", {"C-303"},
                                       rig.clock.now_ms())
                  .ok,
              "begin_sprint_claim C-303");
        rig.open();  // crash!
        std::vector<SprintClaimIntent> pending;
        check(rig.bridge->pending_sprint_claims(pending).ok && pending.size() == 1,
              "C-303 intent survives crash");
        check(rig.bridge->resolve_sprint_claim_released("emma", "1796000030000-0", rig.clock.now_ms()).ok,
              "resolve_sprint_claim_released clears intent");
        check(rig.state().sprint_claims.empty() && rig.bus_messages_with_subject("DEAL C-303") == 0,
              "released claim opens zero turns and leaves empty sprint_claims");
    }

    // 4. Store failure during begin_sprint_claim refuses before wake can run; Retry during commit_sprint_claim
    //    (e.g. recipient went off duty mid-wake) preserves the durable Claimed intent so the card is never forgotten!
    {
        FailingStore fstore;
        Rig rig;
        std::uint64_t e_sid = 0;
        check(rig.bus->open_session("emma", e_sid, "main", "studio", true).ok, "open emma");
        OutsideBridge fbridge(fstore, [&](const BridgeReceiveRequest& r) { return rig.bus->receive_bridge(r); });
        fstore.fail_code = "store_io";
        check(!fbridge.begin_sprint_claim("emma", "400-0", {}, "DEAL C-404", "raw", {"C-404"}, 1).ok &&
                  !fbridge.claiming_sprint_deal("emma#400-0"),
              "store_io during begin_sprint_claim refuses and does not mark claim running");

        fstore.fail_code.clear();
        check(fbridge.begin_sprint_claim("emma", "401-0", {}, "DEAL C-405", "raw", {"C-405"}, 2).ok,
              "begin_sprint_claim succeeds once store recovers");
        check(rig.bus->set_duty("emma", Duty::Off).ok, "emma goes off duty while wake runs");
        const InboundResult held =
            fbridge.commit_sprint_claim("emma", "401-0", "Saved C-405 brief", "[sprint deal]", 3);
        check(held.kind == InboundResult::Kind::Retry && !held.acknowledge(),
              "commit_sprint_claim returns Retry when recipient went off duty mid-wake");
        BridgeState st;
        check(fbridge.load(st).ok && st.sprint_claims.count("emma#401-0") == 1 &&
                  st.sprint_claims.at("emma#401-0").stage == SprintClaimStage::Claimed &&
                  st.sprint_claims.at("emma#401-0").taken_body == "Saved C-405 brief",
              "Retry preserves durable Claimed intent and taken brief so card C-405 is never forgotten");

        check(rig.bus->set_duty("emma", Duty::On).ok, "emma back on duty");
        const InboundResult delivered = fbridge.resolve_sprint_claim_recovered("emma", "401-0", {}, {}, 4);
        check(delivered.kind == InboundResult::Kind::Applied && fbridge.load(st).ok && st.sprint_claims.empty(),
              "subsequent recovery delivers the saved brief and clears the intent");
    }
}

}  // namespace

int main() {
    test_key_recorded_only_after_relay();
    test_failed_relay_does_not_burn_upstream_id();
    test_unknown_is_never_resent_and_its_sender_is_told();
    test_crash_while_sending_is_unknown_not_resent();
    test_tell_survives_a_failed_notice();
    test_duplicate_enqueue_collapses();
    test_settled_keys_age_out();
    test_relayed_text_is_scanned_and_sender_resolved();
    test_inbound_applied_once_across_redelivery();
    test_inbound_reply_is_delivered_with_its_outside_id_shown();
    test_inbound_key_carries_inbox();
    test_inbound_to_ai_with_no_tab_is_held();
    test_inbound_refused_for_good_is_acknowledged();
    test_inbound_store_failure_is_retried();
    test_outbound_store_failure();
    test_next_due();
    test_codec();
    test_faults_do_what_the_witnesses_say();
    test_refused_is_told_and_never_retried();
    test_not_started_is_told_once_and_never_retried();
    test_refused_words_have_one_full_stop();
    test_removed_sender_still_ages_out();
    test_recover_on_tick_after_a_failed_save();
    test_receipt_says_queued();
    test_inbound_sender_must_be_an_outside_name();
    test_commit1_bare_spoof_header_and_stream_hold();
    test_sprint_claim_intent_crash_recovery_and_dedupe();
    std::printf("bridge_test: %d checks, %d failed\n", g_checks, g_failed);
    return g_failed == 0 ? 0 : 1;
}
