// fable-whole.md H6: the bus store is bounded (retention.h). A finished message is cut to its receipt and retires
// by age and per-recipient count; bridge upstream ids, fired timer occurrences and session notices retire from the
// meta record; nothing in flight is ever cut or retired; a legacy single-blob store migrates whole, then is bounded.
#include "bus.h"
#include "retention.h"

#include <algorithm>
#include <cstdio>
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

class AcceptingSink final : public WakeSink {
public:
    WakeDeliveryOutcome deliver(const WakeDeliveryRequest& req) override {
        return WakeDeliveryOutcome{WakeDeliveryOutcome::Kind::AcceptedInTurn,
                                   "vt-" + std::to_string(req.expected_attempt), {}};
    }
    ReconcileProbe probe_attempt(std::uint64_t, std::uint64_t, const std::string&) override {
        return ReconcileProbe::ConfirmedAccepted;
    }
};

constexpr std::uint64_t kDayMs = 24ull * 60 * 60 * 1000;

struct Rig {
    MemoryStoreBackend store;
    ManualClock clock{1'796'000'000'000ull};
    BuiltinSecretScanner scanner;
    AcceptingSink sink;
    BusEngine bus{store, clock, scanner, sink};
    std::uint64_t se = 0, sr = 0;
    Rig() {
        check(bus.init_home("0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a4").ok, "init_home");
        check(bus.add_ai("emma").ok, "add emma");
        check(bus.add_ai("rowan").ok, "add rowan");
        check(bus.open_session("emma", se, {}, "local", true).ok, "open emma");
        check(bus.open_session("rowan", sr, {}, "local", true).ok, "open rowan");
    }
    SendReceipt send(const std::string& subject, const std::string& upstream = {}, std::size_t body_bytes = 64) {
        SendRequest req;
        req.from_ai = "emma";
        req.from_session = se;
        req.to = "rowan";
        req.subject = subject;
        req.body = std::string(body_bytes, 'x');
        req.upstream_id = upstream;
        return bus.send(req);
    }
    // n messages to rowan, each given in its own turn.
    std::vector<std::string> send_delivered(int n, const std::string& tag, std::size_t body_bytes = 64) {
        std::vector<std::string> ids;
        for (int i = 0; i < n; ++i) {
            const SendReceipt rc = send(tag + "-" + std::to_string(i), {}, body_bytes);
            check(rc.status.ok, "send");
            ids.push_back(rc.message_id);
            clock.advance(1000);
            (void)bus.dispatch_session(sr);
        }
        return ids;
    }
    KeyedSnapshot stored() {
        KeyedSnapshot snap;
        check(store.load_keyed(snap).ok, "load_keyed");
        return snap;
    }
};

std::size_t count_stage(const BusState& st, MessageStage stage) {
    return static_cast<std::size_t>(std::count_if(st.messages.begin(), st.messages.end(),
                                                  [&](const BusMessage& m) { return m.stage == stage; }));
}

BusMessage receipt_for(std::uint64_t seq, const std::string& to, std::uint64_t at_ms) {
    BusMessage m;
    m.seq = seq;
    m.id = "nx-1-" + std::to_string(seq);
    m.to_ai = to;
    m.sent_at_ms = m.delivered_at_ms = at_ms;
    m.stage = MessageStage::Delivered;
    return m;
}

void test_finished_stages() {
    std::printf("-- finished_stages\n");
    BusMessage m;
    for (MessageStage stg : {MessageStage::Queued, MessageStage::Held, MessageStage::TakenPending,
                             MessageStage::WakeFailed, MessageStage::Unknown}) {
        m.stage = stg;
        check(!message_finished(m), "in-flight stage is not finished");
    }
    m.stage = MessageStage::Unknown;
    m.unknown_told_to_ai = true;
    check(message_finished(m), "unknown once told is finished");
    for (MessageStage stg : {MessageStage::Delivered, MessageStage::Returned, MessageStage::Refused}) {
        m.stage = stg;
        check(message_finished(m), "terminal stage is finished");
    }
}

void test_delivered_leaves_a_receipt() {
    std::printf("-- delivered_leaves_a_receipt\n");
    Rig rig;
    const std::size_t meta0 = rig.stored().meta_bytes.size();
    const auto ids = rig.send_delivered(300, "d", 2048);
    const KeyedSnapshot snap = rig.stored();
    check(snap.messages.size() == 300, "every delivered message keeps a receipt");
    std::size_t biggest = 0, total = 0;
    for (const auto& [k, v] : snap.messages) {
        biggest = std::max(biggest, k.size() + v.size());
        total += k.size() + v.size();
    }
    check(biggest <= 256, "a delivered message's stored record is a receipt of at most 256 bytes, not its body");
    check(total <= 300u * 256u, "300 deliveries of 2 KiB bodies store at most 300 x 256 bytes");
    check(snap.meta_bytes.size() <= meta0 + 64, "the meta record does not grow with delivered traffic");
    bool all = true;
    for (const auto& id : ids) all = all && rig.bus.delivery_status("emma", id).rfind("DELIVERED", 0) == 0;
    check(all, "delivery status still answers DELIVERED from the receipt");
    for (const auto& m : rig.bus.snapshot().messages) {
        check(is_receipt(m) && m.turn != 0 && m.delivered_at_ms != 0 && m.to_ai == "rowan",
              "a receipt keeps turn, time and recipient");
    }
}

void test_in_flight_kept_whole() {
    std::printf("-- in_flight_kept_whole\n");
    Rig rig;
    const auto delivered = rig.send_delivered(10, "done");
    check(rig.bus.set_duty("rowan", Duty::Off).ok, "rowan off duty");
    const std::size_t live = kReceiptsKeptPerRecipient / 8;
    for (std::size_t i = 0; i < live; ++i) check(rig.send("live-" + std::to_string(i)).status.ok, "send held");
    rig.clock.advance(kTerminalKeptMs + kDayMs);
    check(rig.send("after").status.ok, "a commit after the window");
    const BusState st = rig.bus.snapshot();
    check(count_stage(st, MessageStage::Delivered) == 0, "receipts past the window are retired");
    check(st.messages.size() == live + 1, "every in-flight message is kept past the window");
    bool whole = true;
    for (const auto& m : st.messages) whole = whole && m.body.size() == 64 && !m.prompt.empty() && !m.subject.empty();
    check(whole, "an in-flight message keeps its subject, body and prompt");
    check(rig.bus.delivery_status("emma", delivered.front()).empty(), "an aged receipt is gone");
}

void test_receipt_count_bound() {
    std::printf("-- receipt_count_bound\n");
    const std::uint64_t now = 1'796'000'000'000ull;
    BusState st;
    std::uint64_t seq = 1;
    for (std::size_t i = 0; i < kReceiptsKeptPerRecipient + 500; ++i) st.messages.push_back(receipt_for(seq++, "rowan", now));
    for (std::size_t i = 0; i < 10; ++i) st.messages.push_back(receipt_for(seq++, "Emma", now));
    BusMessage held = receipt_for(seq++, "rowan", now - 2 * kTerminalKeptMs);
    held.stage = MessageStage::Held;
    held.body = "still waiting";
    st.messages.insert(st.messages.begin(), held);
    const RetentionReport r = apply_retention(st, now);
    check(r.messages == 500, "receipts past the per-recipient cap are retired");
    check(st.messages.size() == kReceiptsKeptPerRecipient + 10 + 1, "cap is per recipient; held one kept");
    check(st.messages.front().body == "still waiting", "an old held message is never retired");
    check(st.messages.back().to_ai == "Emma" && st.messages[1].seq == 501,
          "the newest receipts are kept, in order");
    RetentionLimits tight;
    tight.terminal_per_recipient = 2;
    (void)apply_retention(st, now, tight);
    check(st.messages.size() == 2 + 2 + 1, "a smaller cap bounds further");
}

void test_upstream_ids() {
    std::printf("-- upstream_ids\n");
    // Unit: an id outlives the receipt retired by the cap, inside the window.
    const std::uint64_t now = 1'796'000'000'000ull;
    BusState st;
    BusMessage m = receipt_for(1, "rowan", now);
    m.upstream_id = "up-1";
    st.messages.push_back(m);
    st.seen_upstream_ids.insert("up-1");
    RetentionLimits none;
    none.terminal_per_recipient = 0;
    (void)apply_retention(st, now, none);
    check(st.messages.empty() && st.seen_upstream_ids.count("up-1") == 1 && st.seen_upstream_at.at("up-1") == now,
          "upstream id stamped and kept after its receipt is retired");

    // Engine: a replay inside the window is a duplicate; after it, an id with no kept message goes, a held one stays.
    Rig rig;
    check(rig.send("bridged", "up-a").status.ok, "send with upstream id");
    (void)rig.bus.dispatch_session(rig.sr);
    check(rig.send("replay", "up-a").status.code == "duplicate_upstream", "replay inside the window is a duplicate");
    check(rig.bus.set_duty("rowan", Duty::Off).ok, "rowan off duty");
    check(rig.send("held-bridged", "up-held").status.ok, "held send with upstream id");
    rig.clock.advance(kTerminalKeptMs + 60'000);
    check(rig.send("tick").status.ok, "a commit after the window");
    const BusState after = rig.bus.snapshot();
    check(after.seen_upstream_ids.count("up-a") == 0 && after.seen_upstream_at.count("up-a") == 0,
          "old upstream id retired after the window");
    check(after.seen_upstream_ids.count("up-held") == 1, "upstream id of a held message is kept past the window");
    check(rig.send("replay-held", "up-held").status.code == "duplicate_upstream",
          "replay of a held message is still a duplicate");
}

void test_fired_occurrences() {
    std::printf("-- fired_occurrences\n");
    Rig rig;
    const ScheduleReceipt every =
        rig.bus.schedule(ScheduleRequest{rig.se, "emma", "rowan", "tick", "every 5m", "", "5m", "5m", "beat"});
    check(every.status.ok, "repeating timer set");
    std::size_t fired = 0;
    for (int i = 0; i < 288; ++i) {
        rig.clock.advance(5ull * 60'000);
        fired += rig.bus.tick();
        (void)rig.bus.dispatch_session(rig.sr);
    }
    check(fired == 288, "the timer fired every interval for a day");
    const BusState st = rig.bus.snapshot();
    check(st.fired_occurrences.size() <= 1, "fired occurrences do not accumulate");
    check(st.wakes.size() == 1, "the timer is one record");
    bool receipts = true;
    for (const auto& m : st.messages) receipts = receipts && (!message_finished(m) || is_receipt(m));
    check(receipts, "delivered timer notes are receipts");
    check(rig.bus.tick() == 0, "no occurrence fires twice");
}

void test_legacy_blob_migration() {
    std::printf("-- legacy_blob_migration\n");
    // A store from before retention, as one blob: delivered messages kept whole (recent and long past the window),
    // held ones, unstamped upstream ids and many notices. The migration read path keeps every record as it was; the
    // first commit after it brings the store within bounds and keeps everything in flight whole.
    Rig seed;
    (void)seed.send_delivered(20, "seed");
    BusState st = seed.bus.snapshot();
    BusMessage whole = st.messages.back();
    whole.subject = "s";
    whole.body = std::string(2048, 'b');
    whole.prompt = std::string(2100, 'p');
    std::vector<BusMessage> msgs;
    for (std::size_t i = 0; i < 300; ++i) {
        BusMessage m = whole;
        m.seq = st.next_seq++;
        m.id = "nx-legacy-" + std::to_string(i);
        m.sent_at_ms = m.delivered_at_ms = 1'700'000'000'000ull;  // long past the window
        m.given_at_ms = m.moved_at_ms = 0;
        msgs.push_back(m);
    }
    for (std::size_t i = 0; i < 50; ++i) {
        BusMessage m = whole;
        m.seq = st.next_seq++;
        m.id = "nx-recent-" + std::to_string(i);
        msgs.push_back(m);
    }
    for (std::size_t i = 0; i < 7; ++i) {
        BusMessage m = whole;
        m.seq = st.next_seq++;
        m.id = "nx-held-" + std::to_string(i);
        m.stage = MessageStage::Held;
        m.sent_at_ms = 1'700'000'000'000ull;
        m.delivered_at_ms = m.given_at_ms = m.moved_at_ms = 0;
        msgs.push_back(m);
    }
    st.messages = msgs;
    for (int i = 0; i < 500; ++i) {
        st.seen_upstream_ids.insert("legacy-up-" + std::to_string(i));
        st.session_notices.push_back("notice " + std::to_string(i));
    }
    st.seen_upstream_at.clear();

    MemoryStoreBackend store;
    store.seed_legacy_blob(encode_state(st));
    BusEngine bus(store, seed.clock, seed.scanner, seed.sink);
    check(bus.migrate_legacy().ok, "legacy blob migrates");
    check(!store.has_legacy_blob(), "legacy blob removed");
    const BusState migrated = bus.snapshot();
    check(migrated.messages.size() == msgs.size() && migrated.messages.front().body.size() == 2048,
          "migration keeps every record as it was");

    check(bus.add_ai("patrick").ok, "first commit after migration");
    const BusState after = bus.snapshot();
    std::size_t held = 0, recent = 0, legacy = 0;
    for (const auto& m : after.messages) {
        if (m.id.rfind("nx-held-", 0) == 0) {
            ++held;
            check(m.body.size() == 2048 && m.prompt.size() == 2100, "held message kept whole");
        } else if (m.id.rfind("nx-recent-", 0) == 0) {
            ++recent;
            check(is_receipt(m), "recent delivered message cut to its receipt");
        } else if (m.id.rfind("nx-legacy-", 0) == 0) {
            ++legacy;
        }
    }
    check(held == 7 && recent == 50 && legacy == 0, "held kept, recent receipts kept, aged ones retired");
    check(after.session_notices.size() == kSessionNoticesKept && after.session_notices.back() == "notice 499",
          "newest session notices kept, bounded");
    check(after.seen_upstream_ids.size() == 500 && after.seen_upstream_at.size() == 500,
          "unstamped legacy upstream ids are stamped, not dropped");
    seed.clock.advance(kTerminalKeptMs + 60'000);
    check(bus.add_ai("johnny").ok, "commit after the window");
    check(bus.snapshot().seen_upstream_ids.empty(), "legacy upstream ids retire a window after stamping");
}

void test_read_only_home_untouched() {
    std::printf("-- read_only_home_untouched\n");
    const std::uint64_t now = 1'796'000'000'000ull;
    BusState st;
    for (std::uint64_t i = 1; i <= 600; ++i) {
        BusMessage m = receipt_for(i, "rowan", now - 2 * kTerminalKeptMs);
        m.body = "kept";
        st.messages.push_back(m);
    }
    st.read_only = true;
    const RetentionReport r0 = apply_retention(st, now);
    check(r0.total() == 0 && r0.receipts_cut == 0 && st.messages.size() == 600 && st.messages[0].body == "kept",
          "a read-only home is kept as it was");
    st.read_only = false;
    const RetentionReport r = apply_retention(st, now);
    check(r.messages == 600 && st.messages.empty(), "a writable one retires them");
}

void test_receipt_record_roundtrip() {
    std::printf("-- receipt_record_roundtrip\n");
    BusMessage m = receipt_for(42, "rowan", 1'796'000'000'000ull);
    m.from_ai = "emma";
    m.from_session = 3;
    m.to_address = "rowan.7";
    m.to_session = 7;
    m.turn = 9;
    m.from_timer = true;
    m.unknown_told_to_ai = true;
    check(message_finished(m) && is_receipt(m), "a cut delivered message is a receipt");
    const std::string enc = encode_message(m);
    check(enc.find("\nRCPT\n") != std::string::npos && enc.size() < 200, "a receipt is written as a small RCPT record");
    BusMessage back;
    check(decode_message(enc, back).ok && encode_message(back) == enc && back.id == m.id && back.turn == 9 &&
              back.from_timer && back.unknown_told_to_ai && back.to_address == "rowan.7",
          "a receipt reads back as the same message");
    BusState st;
    st.messages.push_back(m);
    BusState st_back;
    check(decode_state(encode_state(st), st_back).ok && st_back.messages.size() == 1 &&
              encode_message(st_back.messages[0]) == enc,
          "a receipt round-trips through the single-blob form too");
    std::string held = enc;
    const std::string stage_delivered = "U:" + std::to_string(static_cast<int>(MessageStage::Delivered)) + "\nS:0:\nU:";
    const std::string stage_held = "U:" + std::to_string(static_cast<int>(MessageStage::Held)) + "\nS:0:\nU:";
    const auto at = held.find(stage_delivered);
    check(at != std::string::npos, "stage field located");
    if (at != std::string::npos) held.replace(at, stage_delivered.size(), stage_held);
    check(!decode_message(held, back).ok, "an RCPT record for a message in flight is refused as corrupt");
    BusMessage live = m;
    live.stage = MessageStage::Queued;
    live.body = "b";
    check(encode_message(live).find("\nMSG\n") != std::string::npos, "a message in flight is written whole");
}

} // namespace

int main() {
    test_finished_stages();
    test_delivered_leaves_a_receipt();
    test_in_flight_kept_whole();
    test_receipt_count_bound();
    test_upstream_ids();
    test_fired_occurrences();
    test_legacy_blob_migration();
    test_read_only_home_untouched();
    test_receipt_record_roundtrip();
    std::printf("app_bus_retention_test: %d checks, %d failed\n", g_checks, g_failed);
    return g_failed == 0 ? 0 : 1;
}
