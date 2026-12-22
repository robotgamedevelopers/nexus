// The bridge between v2's bus and the outside message bus (app/bus/bridge.h, models/BusBridge.tla): unit tests with
// a fake transport and a fake outside bus, memory stores, a manual clock. No sockets, no programs, no real time.
#include "bridge.h"
#include "bus.h"

#include <cstdio>
#include <map>
#include <memory>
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
            bridge_store, [this](const BridgeReceiveRequest& r) { return bus->receive_bridge(r); });
    }
    BridgeState state() {
        BridgeState st;
        check(bridge->load(st).ok, "bridge state loads");
        return st;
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

// A fake outside bus that applies each key once (what BusBridge.tla assumes of the outside), counting appends.
struct FakeOutside {
    std::map<std::string, int> appends;
    std::set<std::string> applied;
    void append(const OutboundMail& m) {
        ++appends[m.key];
        applied.insert(m.key);
    }
};

void test_key_recorded_only_after_relay() {
    std::printf("-- key_recorded_only_after_relay\n");
    Rig rig;
    const SendReceipt rc = rig.bus->send(SendRequest{0, "emma", "rowan-code", "hello", "outside hello", {}, {}});
    check(rc.status.ok && rc.outside_bridge, "send to an outside name is accepted");
    BridgeState st = rig.state();
    check(st.pending.size() == 1 && st.relayed.empty(), "accepted means durable in the outbox, not yet relayed");
    const std::string key = st.pending.begin()->first;
    check(key == rc.message_id, "with no upstream id the key is the bus's message id");

    auto due = rig.bridge->take_due(rig.clock.now_ms());
    check(due.size() == 1 && due[0].key == key && rig.bridge->in_flight(key), "take_due hands it to the transport");
    check(rig.bridge->take_due(rig.clock.now_ms()).empty(), "an attempt in flight is not started twice");
    st = rig.state();
    check(st.relayed.empty() && st.pending.count(key) == 1, "starting an attempt records nothing as relayed");

    check(rig.bridge->finish(key, RelayOutcome::NotSent, rig.clock.now_ms()).ok, "finish NotSent");
    st = rig.state();
    check(st.relayed.empty() && st.pending.count(key) == 1 && st.pending.at(key).failed_attempts == 1 &&
              st.pending.at(key).last_outcome == "not_sent",
          "a refused relay leaves the message pending, its failure counted");
    check(rig.bridge->take_due(rig.clock.now_ms()).empty(), "not tried again before its backoff");
    rig.clock.advance(1000);
    due = rig.bridge->take_due(rig.clock.now_ms());
    check(due.size() == 1 && due[0].key == key, "tried again after the backoff, with the same key");
    check(rig.bridge->finish(key, RelayOutcome::Relayed, rig.clock.now_ms()).ok, "finish Relayed");
    st = rig.state();
    check(st.pending.empty() && st.relayed.count(key) == 1, "only a relay that succeeded records the key");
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
    check(rig.state().pending.size() == 1 && rig.state().pending.count("u-9") == 1,
          "one outbox entry, keyed by the upstream id");
}

void test_unknown_resends_same_key_applied_once() {
    std::printf("-- unknown_resends_same_key_applied_once\n");
    Rig rig;
    FakeOutside outside;
    check(rig.bus->send(SendRequest{0, "emma", "rowan-code", "cut", "cut after append", {}, "u-cut"}).status.ok,
          "accepted");
    auto due = rig.bridge->take_due(rig.clock.now_ms());
    check(due.size() == 1, "attempt one");
    outside.append(due[0]);  // appended, then the answer is cut
    check(rig.bridge->finish(due[0].key, RelayOutcome::Unknown, rig.clock.now_ms()).ok, "finish Unknown");
    check(rig.state().pending.at("u-cut").last_outcome == "unknown", "Unknown stays pending");
    rig.clock.advance(1000);
    due = rig.bridge->take_due(rig.clock.now_ms());
    check(due.size() == 1 && due[0].key == "u-cut", "attempt two carries the same key");
    outside.append(due[0]);
    check(rig.bridge->finish(due[0].key, RelayOutcome::Relayed, rig.clock.now_ms()).ok, "finish Relayed");
    check(outside.appends["u-cut"] == 2 && outside.applied.size() == 1,
          "appended twice (at least once), one key: the outside applies it once");
}

void test_crash_forgets_in_flight_not_pending() {
    std::printf("-- crash_forgets_in_flight_not_pending\n");
    Rig rig;
    check(rig.bus->send(SendRequest{0, "emma", "rowan-code", "crash", "across a crash", {}, "u-c"}).status.ok,
          "accepted");
    const auto due = rig.bridge->take_due(rig.clock.now_ms());
    check(due.size() == 1, "in flight");
    rig.open();  // v2 crashes with the attempt in flight
    check(!rig.bridge->in_flight("u-c"), "the new image watches no attempt");
    const Status late = rig.bridge->finish("u-c", RelayOutcome::Relayed, rig.clock.now_ms());
    check(!late.ok && late.code == "not_in_flight", "an answer that outlived the crash is not taken");
    check(rig.state().pending.count("u-c") == 1, "the message is still pending");
    const auto again = rig.bridge->take_due(rig.clock.now_ms());
    check(again.size() == 1 && again[0].key == "u-c", "and is relayed again by the new image");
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
    check(rig.state().pending.empty() && rig.state().relayed.size() == 1, "nothing queued again");
    check(rig.bridge->enqueue(OutboundMail{"", "rowan-code", "emma", "s", "b", {}}, 0).code == "missing_key",
          "a message without a key is refused");
    check(rig.bridge->enqueue(OutboundMail{"k-2", "", "emma", "s", "b", {}}, 0).code == "missing_endpoint",
          "a message without an outside name is refused");

    // The window between the outbox commit and the bus's upstream-id commit: the bus has not recorded the id, the
    // bridge has; the retry is collapsed onto the first.
    check(rig.bridge->enqueue(OutboundMail{"u-w", "rowan-code", "emma", "s", "b", {}}, 0).ok, "outbox has u-w");
    check(rig.bus->send(SendRequest{0, "emma", "rowan-code", "s", "b", {}, "u-w"}).status.ok,
          "the bus's retry is answered");
    check(rig.state().pending.size() == 1, "and is not queued a second time");
}

void test_backoff_schedule() {
    std::printf("-- backoff_schedule\n");
    const BridgeOptions o;
    const std::uint64_t want[] = {1000, 1000, 2000, 4000, 8000, 16000, 30000, 30000};
    for (std::uint64_t n = 0; n < 8; ++n) {
        check(OutsideBridge::retry_after(n, o) == want[n], "1 s doubling to 30 s, as v1's refused-inbox retry");
    }
    check(OutsideBridge::retry_after(~0ull, o) == 30000, "no overflow at any count");
    BridgeOptions big;
    big.first_retry_ms = 1ull << 62;
    big.retry_cap_ms = ~0ull;
    check(OutsideBridge::retry_after(5, big) == ~0ull, "doubling stops at the cap without overflowing");
    BridgeOptions zero;
    zero.first_retry_ms = 0;
    check(OutsideBridge::retry_after(~0ull, zero) == 0, "a zero first wait stays zero");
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
    check(st.pending.size() == 1, "queued");
    const OutboundMail& m = st.pending.begin()->second.mail;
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
    bool held = false;
    for (const auto& m : rig.bus->snapshot().messages) {
        if (m.subject == "held") held = m.stage == MessageStage::Held;
    }
    check(held, "held until a tab opens, never refused as a retired address");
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

void test_outbound_store_failure_refuses_send() {
    std::printf("-- outbound_store_failure_refuses_send\n");
    FailingStore store;
    OutsideBridge bridge(store, {});
    store.fail_code = "store_io";
    check(bridge.enqueue(OutboundMail{"k", "rowan-code", "emma", "s", "b", {}}, 0).code == "store_io",
          "no receipt without the outbox commit");
    store.fail_code.clear();
    check(bridge.enqueue(OutboundMail{"k", "rowan-code", "emma", "s", "b", {}}, 0).ok, "taken once the store is back");
    check(bridge.take_due(0).size() == 1, "due");
    store.fail_code = "store_io";
    check(!bridge.finish("k", RelayOutcome::Relayed, 0).ok, "the relayed record could not be written");
    store.fail_code.clear();
    BridgeState st;
    check(bridge.load(st).ok && st.pending.count("k") == 1 && st.relayed.empty(),
          "still pending: relayed again (the outside dedupes the key), never lost");
    check(bridge.take_due(0).size() == 1, "and due again");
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
    check(rig.bridge->next_due(at) && at == 200, "one in flight is not waited for");
    check(rig.bridge->finish("a", RelayOutcome::NotSent, 150).ok, "a refused");
    check(rig.bridge->next_due(at) && at == 200, "b first; a at 1150");
    check(rig.bridge->take_due(200).size() == 1 && rig.bridge->next_due(at) && at == 1150, "a after its backoff");
}

void test_codec() {
    std::printf("-- codec\n");
    BridgeState st;
    OutboxEntry e;
    e.mail = OutboundMail{"k1", "rowan-code", "emma", "subj", std::string("body\0with nul", 13), "re-1"};
    e.accepted_at_ms = 5;
    e.failed_attempts = 3;
    e.next_attempt_ms = 9;
    e.last_outcome = "unknown";
    st.pending.emplace("k1", e);
    st.relayed.insert("k0");
    const std::string bytes = encode_bridge_state(st);
    BridgeState back;
    check(decode_bridge_state(bytes, back).ok, "round trip decodes");
    check(back.pending.size() == 1 && back.pending.at("k1").mail == e.mail &&
              back.pending.at("k1").failed_attempts == 3 && back.pending.at("k1").next_attempt_ms == 9 &&
              back.pending.at("k1").last_outcome == "unknown" && back.relayed == st.relayed,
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
    BridgeState both = st;
    both.relayed.insert("k1");
    check(decode_bridge_state(encode_bridge_state(both), t).code == "corrupt_store",
          "a key both pending and relayed is refused");
}

void test_faults_do_what_the_witnesses_say() {
    std::printf("-- faults_do_what_the_witnesses_say\n");
    {
        Rig rig;
        rig.bridge->set_fault_for_test(BridgeFault::RecordBeforeRelay);
        check(rig.bridge->enqueue(OutboundMail{"k", "rowan-code", "emma", "s", "b", {}}, 0).ok, "queued");
        check(rig.bridge->take_due(0).size() == 1, "started");
        check(rig.bridge->finish("k", RelayOutcome::NotSent, 0).ok, "refused");
        check(rig.state().pending.empty() && rig.bridge->take_due(1000000).empty(),
              "record-before-relay: a refused relay is never tried again (lost)");
    }
    {
        Rig rig;
        rig.bridge->set_fault_for_test(BridgeFault::FreshKey);
        check(rig.bridge->enqueue(OutboundMail{"k", "rowan-code", "emma", "s", "b", {}}, 0).ok, "queued");
        const auto one = rig.bridge->take_due(0);
        check(one.size() == 1 && rig.bridge->finish(one[0].key, RelayOutcome::Unknown, 0).ok, "cut");
        const auto two = rig.bridge->take_due(1000);
        check(two.size() == 1 && two[0].key != one[0].key, "fresh key: the resend looks new to the outside");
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
        Rig rig;
        rig.bridge->set_fault_for_test(BridgeFault::KeyWithoutInbox);
        (void)rig.bridge->receive(InboundMail{"nexus/emma", "1-0", "x-code", "first", "b", {}});
        const InboundResult r = rig.bridge->receive(InboundMail{"nexus/rowan", "1-0", "x-code", "second", "b", {}});
        check(r.kind == InboundResult::Kind::Duplicate && rig.bus_messages_with_subject("second") == 0,
              "key-without-inbox: another inbox's message is taken for a duplicate and lost");
    }
}

}  // namespace

int main() {
    test_key_recorded_only_after_relay();
    test_failed_relay_does_not_burn_upstream_id();
    test_unknown_resends_same_key_applied_once();
    test_crash_forgets_in_flight_not_pending();
    test_duplicate_enqueue_collapses();
    test_backoff_schedule();
    test_relayed_text_is_scanned_and_sender_resolved();
    test_inbound_applied_once_across_redelivery();
    test_inbound_key_carries_inbox();
    test_inbound_to_ai_with_no_tab_is_held();
    test_inbound_refused_for_good_is_acknowledged();
    test_inbound_store_failure_is_retried();
    test_outbound_store_failure_refuses_send();
    test_next_due();
    test_codec();
    test_faults_do_what_the_witnesses_say();
    std::printf("bridge_test: %d checks, %d failed\n", g_checks, g_failed);
    return g_failed == 0 ? 0 : 1;
}
