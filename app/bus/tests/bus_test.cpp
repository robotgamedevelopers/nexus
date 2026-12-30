#include "bus.h"

#include <algorithm>
#include <atomic>
#include <limits>
#include <map>
#include <memory>
#include <set>
#include <cassert>
#include <cstdio>
#include <string>
#include <thread>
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

class TestWakeSink final : public WakeSink {
public:
    WakeDeliveryOutcome::Kind next_kind = WakeDeliveryOutcome::Kind::AcceptedInTurn;
    ReconcileProbe probe_result = ReconcileProbe::ConfirmedAccepted;
    std::string fail_detail = "mock driver launch failed";
    std::vector<WakeDeliveryRequest> delivered;
    MemoryStoreBackend* conflict_on_finish = nullptr;
    bool defer_prompt = false;
    int split_requests = 0;
    bool split_oversize = false;
    std::vector<WakeDeliveryRequest> split_attempts;

    WakeDeliveryOutcome deliver(const WakeDeliveryRequest& req) override {
        if (split_oversize) split_attempts.push_back(req);
        if (defer_prompt && req.includes_self_wake && req.peer_mail) {
            ++split_requests;
            WakeDeliveryOutcome out;
            out.kind = WakeDeliveryOutcome::Kind::BusyRetryLater;
            out.split = WakeDeliveryOutcome::Split::BeforeOwnerChange;
            return out;
        }
        if (split_oversize && req.message_ids.size() > 1) {
            WakeDeliveryOutcome out;
            out.kind = WakeDeliveryOutcome::Kind::BusyRetryLater;
            out.split = WakeDeliveryOutcome::Split::Oldest;
            return out;
        }
        delivered.push_back(req);
        if (conflict_on_finish) conflict_on_finish->inject_conflict_once();
        if (next_kind == WakeDeliveryOutcome::Kind::FailedStart) {
            return WakeDeliveryOutcome{WakeDeliveryOutcome::Kind::FailedStart, {}, fail_detail};
        }
        if (next_kind == WakeDeliveryOutcome::Kind::BusyRetryLater) {
            return WakeDeliveryOutcome{WakeDeliveryOutcome::Kind::BusyRetryLater, {}, "driver busy"};
        }
        if (next_kind == WakeDeliveryOutcome::Kind::DispatchedPendingConfirm) {
            return WakeDeliveryOutcome{WakeDeliveryOutcome::Kind::DispatchedPendingConfirm, {}, {}};
        }
        return WakeDeliveryOutcome{WakeDeliveryOutcome::Kind::AcceptedInTurn,
                                   "vt-" + std::to_string(req.expected_attempt), {}};
    }

    ReconcileProbe probe_attempt(std::uint64_t, std::uint64_t, const std::string&) override {
        return probe_result;
    }
};


void plant_record(MemoryStoreBackend& store, const char* kind, const std::string& key,
                  const std::string& bytes) {
    KeyedSnapshot snap;
    check(store.load_keyed(snap).ok, "plant: load snapshot");
    KeyedDelta delta;
    delta.meta_bytes = snap.meta_bytes;
    if (std::string(kind) == "msg") delta.msg_puts[key] = bytes;
    if (std::string(kind) == "wake") delta.wake_puts[key] = bytes;
    if (std::string(kind) == "board") delta.board_puts[key] = bytes;
    if (std::string(kind) == "quarantine") delta.quarantine_puts[key] = bytes;
    if (std::string(kind) == "aside_owed") delta.aside_owed_puts[key] = bytes;
    check(store.commit_keyed(snap.meta_version, delta).ok, "plant: commit");
}

void test_bus_quarantine() {
    MemoryStoreBackend store;
    ManualClock clock(1'796'000'000'000ull);
    BuiltinSecretScanner scanner;
    TestWakeSink sink;
    BusEngine bus(store, clock, scanner, sink);
    check(bus.init_home("0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a4").ok, "quarantine: init home");
    check(bus.add_ai("emma").ok && bus.add_ai("aurora").ok, "quarantine: add ais");
    std::uint64_t emma = 0, aurora = 0;
    check(bus.open_session("emma", emma).ok && bus.open_session("aurora", aurora).ok,
          "quarantine: sessions");
    const auto valid = bus.send(SendRequest{emma, {}, "aurora", "Valid", "keep me", {}, {}});
    check(valid.status.ok, "quarantine: valid send");

    KeyedSnapshot snap0;
    check(store.load_keyed(snap0).ok, "quarantine: snapshot before planting");
    const std::string valid_bytes = snap0.messages.at(valid.message_id);
    std::string newer_bytes = valid_bytes;
    check(newer_bytes.rfind("NXBUS\t2\n", 0) == 0, "quarantine: record carries a version header");
    newer_bytes.replace(6, 1, "3");
    plant_record(store, "msg", "corrupt1", "bad");
    plant_record(store, "msg", "newer1", newer_bytes);
    plant_record(store, "wake", "badwake", "bad");
    plant_record(store, "board", "badnote", "bad");

    // Production's setting (the engine sets it): a record at this build's own
    // version that fails to decode is set aside, not refused. The strict default
    // is tested below.
    BusOptions lax_opts;
    lax_opts.strict_quarantine = false;
    BusEngine bus2(store, clock, scanner, sink, lax_opts);
    const auto loaded = bus2.snapshot();
    check(std::any_of(loaded.messages.begin(), loaded.messages.end(),
                      [&](const BusMessage& m) { return m.id == valid.message_id; }),
          "quarantine: valid message still loads");
    check(loaded.quarantined.size() == 4, "quarantine: four records set aside at load");
    check(std::all_of(loaded.quarantined.begin(), loaded.quarantined.end(),
                      [](const QuarantinedRecord& q) { return !q.error.empty(); }),
          "quarantine: each set-aside record carries its decode error");

    check(bus2.owed_set_aside_notices().empty(), "quarantine: a load alone moves nothing and owes no notice");
    const auto second = bus2.send(SendRequest{emma, {}, "aurora", "Second", "move them", {}, {}});
    check(second.status.ok, "quarantine: send after load commits");
    {
        // The commit that moves them owes the person a notice of each, durably: an engine
        // that starts again on the same store still owes it.
        BusEngine restarted(store, clock, scanner, sink, lax_opts);
        const auto moved = restarted.owed_set_aside_notices();
        check(moved.size() == 4, "quarantine: the moving commit owes a notice of the four records it moved");
        const auto has = [&](const char* kind, const char* key, bool newer) {
            return std::any_of(moved.begin(), moved.end(), [&](const SetAsideMove& mv) {
                return mv.kind == kind && mv.key == key && mv.newer == newer;
            });
        };
        check(has("msg", "corrupt1", false) && has("msg", "newer1", true) && has("wake", "badwake", false) &&
                  has("board", "badnote", false),
              "quarantine: each move names its kind, key and whether a newer build wrote it");
        KeyedSnapshot owed_snap;
        check(store.load_keyed(owed_snap).ok && owed_snap.aside_owed.size() == 4,
              "quarantine: the owed notices are in the store, written by the moving commit");
        check(bus2.owed_set_aside_notices().size() == 4, "quarantine: still owed until told");
        check(restarted.told_set_aside(moved).ok, "quarantine: told");
        check(bus2.owed_set_aside_notices().empty() && restarted.owed_set_aside_notices().empty(),
              "quarantine: once told, nothing is owed");
    }
    KeyedSnapshot snap1;
    check(store.load_keyed(snap1).ok, "quarantine: snapshot after commit");
    check(snap1.quarantine.at("msg/corrupt1") == "bad", "quarantine: corrupt bytes kept untouched");
    check(snap1.quarantine.at("msg/newer1") == newer_bytes,
          "quarantine: newer-build bytes kept untouched for its own build");
    check(snap1.quarantine.count("wake/badwake") == 1 && snap1.quarantine.count("board/badnote") == 1,
          "quarantine: wake and board set aside under their own kind");
    check(snap1.messages.count("corrupt1") == 0 && snap1.messages.count("newer1") == 0,
          "quarantine: originals moved out of the message kind");

    BusEngine bus3(store, clock, scanner, sink, lax_opts);
    check(bus3.snapshot().quarantined.size() == 4, "quarantine: later loads still count them");
    check(bus3.settle_set_aside().ok && bus3.owed_set_aside_notices().empty(),
          "quarantine: records already moved are not moved or told again");

    BusMessage revived;
    revived.seq = 50;
    revived.id = "revived1";
    revived.from_ai = "emma";
    revived.to_ai = "aurora";
    revived.subject = "back";
    revived.body = "revived";
    plant_record(store, "quarantine", "msg/revived1", encode_message(revived));
    plant_record(store, "aside_owed", "msg/revived1", "corrupt");
    BusEngine bus4(store, clock, scanner, sink, lax_opts);
    const auto revived_loaded = bus4.snapshot();
    check(std::any_of(revived_loaded.messages.begin(), revived_loaded.messages.end(),
                      [&](const BusMessage& m) { return m.id == "revived1"; }),
          "quarantine: a record this build can decode comes back to life");
    const auto third = bus4.send(SendRequest{emma, {}, "aurora", "Third", "restore it", {}, {}});
    check(third.status.ok, "quarantine: send after revival commits");
    KeyedSnapshot snap2;
    check(store.load_keyed(snap2).ok, "quarantine: snapshot after revival commit");
    check(snap2.messages.count("revived1") == 1, "quarantine: revived record is home again");
    check(snap2.quarantine.count("msg/revived1") == 0, "quarantine: revived copy removed");
    check(snap2.aside_owed.count("msg/revived1") == 0,
          "quarantine: a revival drops its owed notice in the same commit (nothing is aside to tell of)");

    check(bus3.snapshot().session_notices.empty(), "quarantine: nothing is written into the meta record");

    // A set-aside copy of an already-live id never duplicates or replaces it.
    BusMessage stale;
    stale.seq = 60;
    stale.id = second.message_id;
    stale.from_ai = "emma";
    stale.to_ai = "aurora";
    stale.subject = "stale copy";
    plant_record(store, "quarantine", "msg/" + second.message_id, encode_message(stale));
    BusEngine bus_dup(store, clock, scanner, sink, lax_opts);
    const auto dup = bus_dup.snapshot();
    check(std::count_if(dup.messages.begin(), dup.messages.end(),
                        [&](const BusMessage& m) { return m.id == second.message_id; }) == 1,
          "quarantine: a set-aside copy of a live id does not duplicate it");
    const auto fourth = bus_dup.send(SendRequest{emma, {}, "aurora", "Fourth", "still there", {}, {}});
    check(fourth.status.ok, "quarantine: send after duplicate guard commits");
    KeyedSnapshot snap3;
    check(store.load_keyed(snap3).ok, "quarantine: snapshot after duplicate guard");
    check(snap3.quarantine.count("msg/" + second.message_id) == 1,
          "quarantine: unrevived copy stays set aside");

    // Strict loads (the tests' own mode) refuse a record at this build's version
    // that fails to decode, and still set aside a newer build's record.
    MemoryStoreBackend store4;
    BusEngine plain(store4, clock, scanner, sink);
    check(plain.init_home("0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a4").ok, "strict: init home");
    check(plain.add_ai("emma").ok && plain.add_ai("aurora").ok, "strict: add ais");
    std::uint64_t emma4 = 0, aurora4 = 0;
    check(plain.open_session("emma", emma4).ok && plain.open_session("aurora", aurora4).ok,
          "strict: sessions");
    check(plain.send(SendRequest{emma4, {}, "aurora", "Seed", "version two", {}, {}}).status.ok,
          "strict: seed a version-2 record");
    plant_record(store4, "msg", "bad1", "bad");
    BusOptions strict_opts;
    strict_opts.strict_quarantine = true;
    BusEngine strict_bus(store4, clock, scanner, sink, strict_opts);
    check(!strict_bus.add_ai("mallory").ok, "strict: corrupt own-version record refuses the load");
    BusEngine lax(store4, clock, scanner, sink, lax_opts);
    check(lax.snapshot().quarantined.size() == 1,
          "strict: default load sets the corrupt record aside");
    MemoryStoreBackend store5;
    BusEngine plain2(store5, clock, scanner, sink);
    check(plain2.init_home("0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a4").ok, "strict: newer home");
    check(plain2.add_ai("emma").ok && plain2.add_ai("aurora").ok, "strict: newer ais");
    std::uint64_t emma5 = 0, aurora5 = 0;
    check(plain2.open_session("emma", emma5).ok && plain2.open_session("aurora", aurora5).ok,
          "strict: newer sessions");
    check(plain2.send(SendRequest{emma5, {}, "aurora", "Seed", "version two", {}, {}}).status.ok,
          "strict: newer seed");
    KeyedSnapshot snap4;
    check(store5.load_keyed(snap4).ok, "strict: snapshot for newer plant");
    std::string newer2;
    for (const auto& kv : snap4.messages) {
        if (kv.second.rfind("NXBUS\t2\n", 0) == 0) { newer2 = kv.second; break; }
    }
    check(!newer2.empty(), "strict: a version-2 record exists to bump");
    if (!newer2.empty()) newer2.replace(6, 1, "3");
    plant_record(store5, "msg", "newer9", newer2);
    BusEngine strict2(store5, clock, scanner, sink, strict_opts);
    check(strict2.snapshot().quarantined.size() == 1,
          "strict: newer-build record still sets aside, never refuses");
    check(BusOptions{}.strict_quarantine, "strict: a BusEngine is strict unless told otherwise");

    // A header whose version is a digit run longer than any build's is damage, never
    // a newer build: it is not counted (no overflow) and strict loads refuse it.
    plant_record(store5, "msg", "longhdr", "NXBUS\t" + std::string(40, '9') + "\nMSG\n");
    BusEngine strict3(store5, clock, scanner, sink, strict_opts);
    check(!strict3.add_ai("mallory").ok, "version cap: an over-long version refuses a strict load");
    BusEngine lax3(store5, clock, scanner, sink, lax_opts);
    {
        const auto aside = lax3.snapshot().quarantined;
        check(std::any_of(aside.begin(), aside.end(),
                          [](const QuarantinedRecord& q) { return q.key == "longhdr" && !q.newer; }),
              "version cap: an over-long version is set aside as damaged, not as a newer build's");
    }

    // settle_set_aside: the one commit that moves what a load set aside, reported once;
    // nothing to move commits nothing; a read-only home keeps the record in its own kind.
    KeyedSnapshot before_settle;
    check(store5.load_keyed(before_settle).ok, "settle: snapshot before");
    check(lax3.settle_set_aside().ok, "settle: moves the set-aside records");
    KeyedSnapshot after_settle;
    check(store5.load_keyed(after_settle).ok, "settle: snapshot after");
    check(after_settle.meta_version != before_settle.meta_version && after_settle.messages.count("longhdr") == 0 &&
              after_settle.quarantine.count("msg/longhdr") == 1 && after_settle.quarantine.count("msg/newer9") == 1,
          "settle: one commit moved both records into bus.quarantine");
    {
        const auto moved = lax3.owed_set_aside_notices();
        check(moved.size() == 2, "settle: a notice is owed for both records");
        check(std::count_if(moved.begin(), moved.end(), [](const SetAsideMove& mv) { return mv.newer; }) == 1,
              "settle: the newer build's record is owed as such");
        check(lax3.told_set_aside(moved).ok, "settle: told");
    }
    KeyedSnapshot after_told;
    check(store5.load_keyed(after_told).ok && after_told.aside_owed.empty(), "settle: told marks erased");
    check(lax3.settle_set_aside().ok, "settle: again with nothing to move");
    KeyedSnapshot idle_settle;
    check(store5.load_keyed(idle_settle).ok && idle_settle.meta_version == after_told.meta_version,
          "settle: nothing to move commits nothing");
    check(lax3.owed_set_aside_notices().empty(), "settle: nothing moved is nothing owed");
    check(lax3.set_read_only(true).ok, "settle: home made read-only");
    plant_record(store5, "msg", "rodamage", "bad");
    check(lax3.settle_set_aside().ok, "settle: read-only home");
    KeyedSnapshot ro_after;
    check(store5.load_keyed(ro_after).ok && ro_after.messages.count("rodamage") == 1 &&
              ro_after.quarantine.count("msg/rodamage") == 0,
          "settle: a read-only home keeps the record where it is");
    check(lax3.snapshot().quarantined.size() == 3 && lax3.owed_set_aside_notices().empty(),
          "settle: it is still set aside at every load, and nothing was told of a move that did not happen");

    // The meta record itself still refuses: everything else hangs off it.
    MemoryStoreBackend store2;
    BusEngine bus5(store2, clock, scanner, sink);
    check(bus5.init_home("0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a4").ok, "quarantine: meta home");
    KeyedSnapshot msnap;
    check(store2.load_keyed(msnap).ok, "quarantine: meta snapshot");
    KeyedDelta bad_meta;
    bad_meta.meta_bytes = "bad";
    check(store2.commit_keyed(msnap.meta_version, bad_meta).ok, "quarantine: corrupt the meta");
    BusEngine bus6(store2, clock, scanner, sink);
    check(!bus6.add_ai("mallory").ok, "quarantine: unreadable meta still refuses the open");
}

void test_peer_mail_passes_held_peer_timer() {
    MemoryStoreBackend store;
    ManualClock clock(1'796'000'000'000ull);
    BuiltinSecretScanner scanner;
    TestWakeSink sink;
    BusEngine bus(store, clock, scanner, sink);
    check(bus.init_home("0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a4").ok, "peer timer: initialize home");
    check(bus.add_ai("emma").ok && bus.add_ai("rowan").ok, "peer timer: add peers");
    std::uint64_t emma = 0, rowan = 0;
    check(bus.open_session("emma", emma).ok && bus.open_session("rowan", rowan).ok, "peer timer: open sessions");

    RuntimeAvailability availability;
    availability.kinds_off = bit(NoteKind::WakeFromOthers);
    bus.set_availability("rowan", availability);
    const auto wake = bus.schedule(ScheduleRequest{
        emma, "emma", "rowan", "Peer timer", "Review queue", "", "1m", "5m", "review-queue"});
    check(wake.status.ok, "peer timer: schedule repeating wake");
    clock.advance(60'000);
    check(bus.tick() == 1, "peer timer: materialize one occurrence");
    const auto held = bus.messages_for_session(rowan);
    check(held.size() == 1 && held.front().from_timer && held.front().stage == MessageStage::Held,
          "peer timer: opting out holds the due timer while the driver is down");

    const auto mail = bus.send(SendRequest{emma, {}, "rowan", "Peer mail", "Please check the patch", {}, {}});
    check(mail.status.ok && mail.stage == MessageStage::Queued, "peer timer: ordinary peer mail is queued");
    const auto delivered = bus.dispatch_session(rowan);
    check(delivered.status.ok && delivered.delivered_messages == 1 && sink.delivered.size() == 1 &&
          sink.delivered.front().message_ids == std::vector<std::string>{mail.message_id},
          "peer timer: ordinary peer mail reaches the driver on its own");

    DriverSessionState running;
    running.driver_running = true;
    bus.on_driver_state(rowan, running);
    const auto released = bus.dispatch_session(rowan);
    check(released.status.ok && released.delivered_messages == 1 && sink.delivered.size() == 2 &&
          held.size() == 1 && sink.delivered.back().message_ids == std::vector<std::string>{held.front().id},
          "peer timer: the retained occurrence reaches the idle running driver in a separate batch");
}

void test_due_batch_preserves_order() {
    MemoryStoreBackend store;
    ManualClock clock(1'796'000'000'000ull);
    BuiltinSecretScanner scanner;
    TestWakeSink sink;
    BusEngine bus(store, clock, scanner, sink);
    check(bus.init_home("0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a4").ok, "batch home");
    check(bus.add_ai("beta").ok, "batch AI");
    std::uint64_t sid = 0;
    check(bus.open_session("beta", sid, {}, "local", true).ok, "batch session");
    auto add = [&](const char* name, const char* delay, const char* period) {
        const auto r = bus.schedule(ScheduleRequest{sid, "beta", "beta", name, "body", "", delay,
                                                   period, *period ? name : ""});
        check(r.status.ok, "schedule batch");
    };
    add("late", "4m", "");
    add("future", "20m", "");
    add("periodic", "2m", "5m");
    add("tie", "2m", "");
    add("early", "1m", "");
    clock.advance(4 * 60000);
    check(bus.tick() == 4, "batch fires four");
    const auto after = bus.snapshot();
    check(after.messages.size() == 4 && after.messages[0].subject == "early" &&
          after.messages[1].subject == "periodic" && after.messages[2].subject == "tie" &&
          after.messages[3].subject == "late", "stable deadline order");
    check(after.wakes.size() == 5 && after.wakes[1].subject == "future" &&
          after.wakes[2].subject == "periodic" && after.wakes[2].due_at_ms == clock.now_ms() + 3 * 60000,
          "future and rescheduled rows remain in original order");
    check(bus.tick() == 0, "no duplicate firings");
    clock.advance(3 * 60000);
    check(bus.tick() == 0, "pending periodic timer coalesces at next boundary");
    const auto pending = bus.snapshot();
    check(pending.wakes.size() == 5 && pending.wakes[2].due_at_ms == clock.now_ms() + 5 * 60000,
          "coalesced periodic timer preserves its phase");
    check(bus.dispatch_session(sid).delivered_messages == 4, "deliver the original four occurrences");
    clock.advance(5 * 60000);
    check(bus.tick() == 1, "periodic timer fires after delivery at next boundary");
}

void test_stop_separates_self_wakes_from_external_work() {
    MemoryStoreBackend store;
    ManualClock clock(1'796'000'000'000ull);
    BuiltinSecretScanner scanner;
    TestWakeSink sink;
    BusEngine bus(store, clock, scanner, sink);
    check(bus.init_home("0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a4").ok, "stop wake home");
    check(bus.add_ai("alpha").ok && bus.add_ai("beta").ok, "stop wake add peers");
    std::uint64_t alpha = 0, beta = 0;
    check(bus.open_session("alpha", alpha).ok && bus.open_session("beta", beta).ok, "stop wake open peers");
    DriverSessionState running;
    running.driver_running = true;
    bus.on_driver_state(beta, running);

    const auto external = bus.schedule(ScheduleRequest{
        alpha, {}, "beta", "External wake", "external wake payload", "", "1m", "", ""});
    const auto self = bus.schedule(ScheduleRequest{
        beta, {}, "beta", "Self wake", "self wake payload", "", "2m", "", ""});
    clock.advance(60'000);
    check(bus.tick() == 1, "stop wake materialize the external occurrence");
    const auto mail = bus.send(SendRequest{alpha, {}, "beta", "Peer mail", "peer mail payload", {}, {}});
    check(external.status.ok && self.status.ok && mail.status.ok, "stop wake stage work");
    const std::string external_id = external.id + "@" + std::to_string(external.due_at_ms);
    const std::string self_id = self.id + "@" + std::to_string(self.due_at_ms);
    clock.advance(60'000);
    check(bus.tick() == 1, "stop wake materialize the self occurrence");

    sink.defer_prompt = true;
    const auto first = bus.dispatch_session(beta);
    check(sink.split_requests == 1, "deferred sink refused the mixed batch before taking it");
    check(first.status.ok && first.delivered_messages == 2 && sink.delivered.size() == 1,
          "external wake may share the peer prompt, self wake waits");
    if (sink.delivered.empty()) return;
    const auto first_ids = sink.delivered.front().message_ids;
    check(std::find(first_ids.begin(), first_ids.end(), external_id) != first_ids.end() &&
          std::find(first_ids.begin(), first_ids.end(), mail.message_id) != first_ids.end() &&
          std::find(first_ids.begin(), first_ids.end(), self_id) == first_ids.end(),
          "only external work was included");

    check(bus.stop_by_person("beta").ok, "stop wake record the person's stop");
    check(bus.give_cut_turn_again({sink.delivered.front().expected_attempt}, {}).ok,
          "stop wake return the known-unwritten batch");
    check(bus.dispatch_session(beta).delivered_messages == 0, "stop wake no dispatch while stopped");
    check(bus.prompted_by_person("beta").ok, "stop wake the person resumes");
    check(bus.dispatch_session(beta).delivered_messages == 2 && sink.delivered.size() == 2 &&
          sink.delivered.back().message_ids == first_ids,
          "stop wake both unwritten external items resume under their original IDs and order");
    check(bus.delivery_status("beta", self_id).find("blank slate") != std::string::npos,
          "stop wake the self wake was cancelled");
    if (sink.delivered.size() != 2) return;
    check(bus.give_cut_turn_again({}, {sink.delivered.back().expected_attempt}).ok,
          "stop wake recover a batch that may already have been read");
    check(bus.dispatch_session(beta).delivered_messages == 1 && sink.delivered.size() == 3 &&
          sink.delivered.back().message_ids == std::vector<std::string>{mail.message_id},
          "a timed occurrence is not replayed without proof that it was unwritten");
}

void test_split_owner_then_size_in_one_dispatch() {
    for (const bool uncertain : {false, true}) {
        MemoryStoreBackend store;
        ManualClock clock(1'796'000'000'000ull);
        BuiltinSecretScanner scanner;
        TestWakeSink sink;
        BusEngine bus(store, clock, scanner, sink);
        check(bus.init_home("0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a4").ok, "split home");
        check(bus.add_ai("alpha").ok && bus.add_ai("beta").ok, "split add peers");
        std::uint64_t alpha = 0, beta = 0;
        check(bus.open_session("alpha", alpha).ok && bus.open_session("beta", beta).ok, "split open peers");
        DriverSessionState running;
        running.driver_running = true;
        bus.on_driver_state(beta, running);

        const auto external = bus.schedule(ScheduleRequest{
            alpha, {}, "beta", "External wake", "external payload", "", "1m", "", ""});
        const auto self = bus.schedule(ScheduleRequest{
            beta, {}, "beta", "Self wake", "self payload", "", "2m", "", ""});
        clock.advance(60'000);
        check(bus.tick() == 1, "split materialize external");
        const auto mail = bus.send(SendRequest{alpha, {}, "beta", "Peer mail", "peer payload", {}, {}});
        check(external.status.ok && self.status.ok && mail.status.ok, "split stage three messages");
        const std::string external_id = external.id + "@" + std::to_string(external.due_at_ms);
        const std::string self_id = self.id + "@" + std::to_string(self.due_at_ms);
        clock.advance(60'000);
        check(bus.tick() == 1, "split materialize self");

        sink.defer_prompt = true;
        sink.split_oversize = true;
        if (uncertain) sink.next_kind = WakeDeliveryOutcome::Kind::DispatchedPendingConfirm;
        const auto report = bus.dispatch_session(beta);
        const auto& attempts = sink.split_attempts;
        check(report.status.ok && report.attempted_messages == 6 &&
              report.delivered_messages == (uncertain ? 0u : 1u), "split reports all three bounded takes");
        check(attempts.size() == 3, "split calls sink at most three times");
        if (attempts.size() != 3) continue;
        check(attempts[0].message_ids == std::vector<std::string>{external_id, mail.message_id, self_id} &&
              attempts[1].message_ids == std::vector<std::string>{external_id, mail.message_id} &&
              attempts[2].message_ids == std::vector<std::string>{external_id}, "split preserves rendered prefix order");
        check(attempts[0].expected_attempt < attempts[1].expected_attempt &&
              attempts[1].expected_attempt < attempts[2].expected_attempt, "split assigns each take a new attempt");
        const auto state = bus.snapshot();
        for (const auto& item : state.messages) {
            if (item.id == external_id) {
                const auto expected = uncertain ? MessageStage::TakenPending : MessageStage::Delivered;
                check(item.stage == expected && item.attempt == attempts[2].expected_attempt,
                      "split final take owns only the first item");
            }
            if (item.id == mail.message_id || item.id == self_id) {
                check(item.stage == MessageStage::Queued && item.attempt == 0, "split leaves both later items waiting");
            }
        }
        if (uncertain) {
            check(bus.dispatch_session(beta).attempted_messages == 0 && attempts.size() == 3,
                  "split does not retake an unconfirmed write");
        }
    }
}

void test_idle_dispatch_loads() {
    struct CountingStore final : StoreBackend {
        MemoryStoreBackend inner;
        std::size_t loads = 0;
        Status load(StoredState& out) override { return inner.load(out); }
        Status commit(std::uint64_t v, const StoredState& next) override { return inner.commit(v, next); }
        bool supports_keyed() const override { return true; }
        Status load_keyed(KeyedSnapshot& out) override {
            ++loads;
            return inner.load_keyed(out);
        }
        Status commit_keyed(std::uint64_t v, const KeyedDelta& delta) override {
            return inner.commit_keyed(v, delta);
        }
    } store;
    ManualClock clock(1'796'000'000'000ull);
    BuiltinSecretScanner scanner;
    TestWakeSink sink;
    BusEngine bus(store, clock, scanner, sink);
    check(bus.init_home("0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a4").ok, "idle dispatch home");
    check(bus.add_ai("alpha").ok, "idle dispatch AI");
    std::uint64_t first = 0, last = 0;
    check(bus.open_session("alpha", first).ok, "first session");
    for (int n = 2; n <= 64; ++n) {
        check(bus.open_session("alpha", last).ok, "additional session");
        if (n != 2 && n != 16 && n != 64) continue;
        store.loads = 0;
        check(bus.dispatch_all() == 0, "idle dispatch attempts nothing");
        std::printf("idle loads at %d sessions: %zu\n", n, store.loads);
        check(store.loads == 1, "idle dispatch loads a single snapshot");
    }
    const auto req = SendRequest{first, {}, "alpha." + std::to_string(last), "subject", "text", {}, {}};
    check(bus.send(req).status.ok, "queue after idle");
    check(bus.dispatch_all() == 1 && sink.delivered.size() == 1, "deliver after idle");
    store.loads = 0;
    check(bus.dispatch_all() == 0 && store.loads == 1, "delivered history remains idle");
}

void test_failed_start_finish_commit() {
    // Fail only the write after deliver(), leaving the durable take intact.
    struct FinishStore final : StoreBackend {
        MemoryStoreBackend data;
        bool fail = false;
        Status load(StoredState& out) override { return data.load(out); }
        Status commit(std::uint64_t expected, const StoredState& next) override {
            if (fail) return Status::Refused("write_failed", "mock finish write failed");
            return data.commit(expected, next);
        }
    } store;
    struct FailedStartSink final : WakeSink {
        FinishStore& store;
        int calls = 0;
        explicit FailedStartSink(FinishStore& s) : store(s) {}
        WakeDeliveryOutcome deliver(const WakeDeliveryRequest&) override {
            ++calls;
            store.fail = true;
            return {WakeDeliveryOutcome::Kind::FailedStart, {}, "driver unavailable"};
        }
        ReconcileProbe probe_attempt(std::uint64_t, std::uint64_t, const std::string&) override {
            return ReconcileProbe::StillPending;
        }
    } sink(store);
    ManualClock clock;
    BuiltinSecretScanner scanner;
    BusEngine bus(store, clock, scanner, sink);
    check(bus.init_home("0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a4").ok, "finish failure: init");
    check(bus.add_ai("alpha").ok && bus.add_ai("beta").ok, "finish failure: roster");
    std::uint64_t from = 0, to = 0;
    check(bus.open_session("alpha", from).ok && bus.open_session("beta", to).ok, "finish failure: sessions");
    const auto receipt = bus.send(SendRequest{from, {}, "beta", "test", "hello", {}, {}});
    check(receipt.status.ok, "finish failure: sent");
    const auto report = bus.dispatch_session(to);
    store.fail = false;
    check(!report.status.ok && report.status.code == "write_failed" && report.attempted_messages == 1 &&
          report.wake_failed_messages == 0 && report.failure_detail == "driver unavailable",
          "finish failure: surface storage failure with driver detail and no committed wake failure");
    check(bus.delivery_status("alpha", receipt.message_id).find("awaiting confirmation") != std::string::npos,
          "finish failure: durable state still pending");
    // Row 3.8 BUS-1 (audit 06 M1): this asserted attempted_messages == 0, the tab held behind a take whose finish
    // was refused. The bus now keeps the driver's answer (a failed start: the driver never had the message) and
    // records it before the next take, so the tab is not held; the message, recorded wake_failed, is tried again,
    // which gives it no second time: the driver never had it.
    const auto again = bus.dispatch_session(to);
    check(again.attempted_messages == 1 && sink.calls == 2,
          "finish failure: the kept failed start is recorded and the message is tried again, not held");
    store.fail = false;
}

// Row 3.8 BUS-1 (audit 06 M1): the driver accepted the turn and the finish commit that records it was refused. The bus
// keeps that answer and records it with the tab's next commit: the message reads delivered, the next one is given,
// and the first is never given again, neither by the next dispatch nor by a probe after the driver exits.
void test_accepted_finish_refused_is_recorded_later() {
    struct KeyedFailStore final : StoreBackend {
        MemoryStoreBackend data;
        bool fail = false;
        Status load(StoredState& out) override { return data.load(out); }
        Status commit(std::uint64_t expected, const StoredState& next) override {
            if (fail) return Status::Refused("write_failed", "mock finish write failed");
            return data.commit(expected, next);
        }
        bool supports_keyed() const override { return true; }
        bool peek_keyed_version(std::uint64_t& v) const override { return data.peek_keyed_version(v); }
        Status load_keyed(KeyedSnapshot& out) override { return data.load_keyed(out); }
        Status commit_keyed(std::uint64_t expected, const KeyedDelta& delta) override {
            if (fail) return Status::Refused("write_failed", "mock finish write failed");
            return data.commit_keyed(expected, delta);
        }
    };
    struct ArmingSink final : WakeSink {
        KeyedFailStore& store;
        bool arm = true;
        ReconcileProbe probe = ReconcileProbe::StillPending;
        std::vector<WakeDeliveryRequest> delivered;
        explicit ArmingSink(KeyedFailStore& s) : store(s) {}
        WakeDeliveryOutcome deliver(const WakeDeliveryRequest& req) override {
            delivered.push_back(req);
            if (arm) store.fail = true;
            return {WakeDeliveryOutcome::Kind::AcceptedInTurn, "vt-" + std::to_string(req.expected_attempt), {}};
        }
        ReconcileProbe probe_attempt(std::uint64_t, std::uint64_t, const std::string&) override { return probe; }
    };
    for (const bool forget : {false, true}) {
        KeyedFailStore store;
        ArmingSink sink(store);
        ManualClock clock;
        BuiltinSecretScanner scanner;
        BusEngine bus(store, clock, scanner, sink);
        // The negative control: the refused finish forgotten, as before (AppBus.tla Mode "finishforget").
        if (forget) bus.set_fault_for_test(BusFault::FinishForget);
        check(bus.init_home("0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a4").ok, "accepted finish refused: init");
        check(bus.add_ai("alpha").ok && bus.add_ai("beta").ok, "accepted finish refused: roster");
        std::uint64_t from = 0, to = 0;
        check(bus.open_session("alpha", from).ok && bus.open_session("beta", to, {}, "local", true).ok,
              "accepted finish refused: sessions");
        const auto m1 = bus.send(SendRequest{from, {}, "beta", "one", "first", {}, {}});
        const auto first = bus.dispatch_session(to);
        store.fail = false;
        sink.arm = false;
        check(!first.status.ok && first.attempted_messages == 1 && sink.delivered.size() == 1,
              "accepted finish refused: the driver had m1 and the finish was refused");
        check(bus.delivery_status("alpha", m1.message_id).find("awaiting confirmation") != std::string::npos,
              "accepted finish refused: the store still says m1 is taken");
        const auto m2 = bus.send(SendRequest{from, {}, "beta", "two", "second", {}, {}});
        const auto second = bus.dispatch_session(to);
        const bool m2_given = sink.delivered.size() == 2 && sink.delivered[1].message_ids.size() == 1 &&
                              sink.delivered[1].message_ids[0] == m2.message_id;
        if (!forget) {
            check(second.status.ok && second.attempted_messages == 1 && m2_given,
                  "accepted finish refused: the next dispatch gives m2 alone, not m1 again");
            check(bus.delivery_status("alpha", m1.message_id).rfind("DELIVERED", 0) == 0,
                  "accepted finish refused: m1 is recorded delivered");
        } else {
            check(second.attempted_messages == 0 && sink.delivered.size() == 1,
                  "finish forgotten (negative control): the tab is held behind m1");
        }
        // The driver exits and a probe that cannot know says not accepted: m1 must not be requeued and given twice.
        sink.probe = WakeSink::ReconcileProbe::ConfirmedNotAccepted;
        check(bus.on_driver_exit(to).ok, "accepted finish refused: driver exit reconciles");
        (void)bus.dispatch_session(to);
        std::size_t m1_given = 0;
        for (const auto& d : sink.delivered)
            m1_given += static_cast<std::size_t>(std::count(d.message_ids.begin(), d.message_ids.end(), m1.message_id));
        if (!forget) {
            check(m1_given == 1, "accepted finish refused: m1 was given once in all");
        } else {
            check(m1_given == 2, "finish forgotten (negative control): the probe requeues m1 and it is given twice");
        }
    }
}

// The kept answer is also recorded when the driver exits before any further dispatch, and a probe is never asked
// about that attempt while it is kept.
void test_kept_finish_recorded_on_driver_exit() {
    struct KeyedFailStore final : StoreBackend {
        MemoryStoreBackend data;
        int fail = 0;
        Status load(StoredState& out) override { return data.load(out); }
        Status commit(std::uint64_t expected, const StoredState& next) override { return data.commit(expected, next); }
        bool supports_keyed() const override { return true; }
        bool peek_keyed_version(std::uint64_t& v) const override { return data.peek_keyed_version(v); }
        Status load_keyed(KeyedSnapshot& out) override { return data.load_keyed(out); }
        Status commit_keyed(std::uint64_t expected, const KeyedDelta& delta) override {
            if (fail > 0) {
                --fail;
                return Status::Refused("write_failed", "mock write failed");
            }
            return data.commit_keyed(expected, delta);
        }
    };
    struct OnceSink final : WakeSink {
        KeyedFailStore& store;
        int probes = 0;
        explicit OnceSink(KeyedFailStore& s) : store(s) {}
        WakeDeliveryOutcome deliver(const WakeDeliveryRequest&) override {
            store.fail = 2;  // the finish, and the first try to record it
            return {WakeDeliveryOutcome::Kind::AcceptedInTurn, "vt-once", {}};
        }
        ReconcileProbe probe_attempt(std::uint64_t, std::uint64_t, const std::string&) override {
            ++probes;
            return ReconcileProbe::ConfirmedNotAccepted;
        }
    };
    KeyedFailStore store;
    OnceSink sink(store);
    ManualClock clock;
    BuiltinSecretScanner scanner;
    BusEngine bus(store, clock, scanner, sink);
    check(bus.init_home("0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a4").ok, "kept finish: init");
    check(bus.add_ai("alpha").ok && bus.add_ai("beta").ok, "kept finish: roster");
    std::uint64_t from = 0, to = 0;
    check(bus.open_session("alpha", from).ok && bus.open_session("beta", to, {}, "local", true).ok, "kept finish: sessions");
    const auto m1 = bus.send(SendRequest{from, {}, "beta", "one", "first", {}, {}});
    check(!bus.dispatch_session(to).status.ok, "kept finish: the finish was refused");
    check(!bus.on_driver_exit(to).ok, "kept finish: a refused record is reported, not hidden");
    check(bus.delivery_status("alpha", m1.message_id).find("awaiting confirmation") != std::string::npos &&
              sink.probes == 0,
          "kept finish: still taken, and no probe was asked about a kept answer");
    check(bus.on_driver_exit(to).ok, "kept finish: the store writes again and the exit is reconciled");
    check(bus.delivery_status("alpha", m1.message_id).rfind("DELIVERED", 0) == 0 && sink.probes == 0,
          "kept finish: recorded delivered from the kept answer, never requeued by the probe");
}

void test_session_page_after_id() {
    BusState state;
    AiEndpoint ai;
    ai.ai_uid = 1;
    ai.name = "ada";
    state.ais.push_back(ai);
    ai.ai_uid = 2;
    ai.name = "bea";
    state.ais.push_back(ai);
    for (std::uint64_t id = 36; id > 0; --id) {
        SessionEndpoint s;
        s.id = id;
        s.ai_uid = id == 5 ? 2 : 1;
        s.ai_name = id == 5 ? "bea" : "ada";
        s.archived = id == 3;
        state.sessions.push_back(s);
    }
    const auto first = session_page(state, "ada", 1);
    check(first.rows.size() == 32 && first.rows.front().id == 2 && first.rows.back().id == 35 &&
          first.next_after == 35, "session page filters before limiting and orders by numeric id");
    const auto tail = session_page(state, "ada", 35);
    check(tail.rows.size() == 1 && tail.rows.front().id == 36 && !tail.next_after,
          "after cursor excludes last returned id");
    const auto exact = session_page(state, "*", 4);
    check(exact.rows.size() == 32 && exact.rows.front().id == 5 && !exact.next_after,
          "exactly 32 rows do not advertise another page");
    check(session_page(state, "*", 36).rows.empty(), "end of session directory");
    state.ais.back().removed = true;
    check(session_page(state, "*", 4).rows.size() == 31, "removed AI is absent");
}

void test_continuing_instance_order() {
    MemoryStoreBackend store;
    ManualClock clock(1'796'000'000'000ull);
    BuiltinSecretScanner scanner;
    TestWakeSink sink;
    auto bus = std::make_unique<BusEngine>(store, clock, scanner, sink);
    check(bus->init_home("0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a4").ok, "continuing: init");
    check(bus->add_ai("sender").ok && bus->add_ai("receiver").ok, "continuing: register");
    std::uint64_t sender = 0, original = 0, away = 0, first = 0, second = 0;
    check(bus->open_session("sender", sender).ok, "continuing: sender");
    check(bus->open_session("receiver", original).ok, "continuing: original");
    check(bus->open_session("receiver", away, "other", "portable").ok, "continuing: away");
    check(bus->open_session("receiver", first).ok, "continuing: first successor");
    check(bus->open_session("receiver", second).ok, "continuing: second successor");
    auto expect = [&](std::uint64_t id, const char* label) {
        const auto receipt = bus->send(SendRequest{sender, {}, "receiver", label, "hello", {}, {}});
        check(receipt.status.ok && receipt.target_session == id, label);
    };
    check(bus->archive_session(original).ok, "continuing: archive original");
    expect(first, "continuing: prefer lowest default-instance id over older remote");
    bus = std::make_unique<BusEngine>(store, clock, scanner, sink);
    check(bus->simulate_restart_recovery().ok, "continuing: restart");
    expect(first, "continuing: restart preserves chosen session");
    check(bus->archive_session(first).ok, "continuing: archive first successor");
    expect(second, "continuing: next default-instance id");
    check(bus->archive_session(second).ok, "continuing: archive last default-instance tab");
    expect(away, "continuing: fall back to remaining remote");
}

void test_addressing_and_sessions() {
    std::printf("-- addressing_and_sessions\n");
    MemoryStoreBackend store;
    ManualClock clock(1'796'000'000'000ull);
    BuiltinSecretScanner scanner;
    TestWakeSink sink;
    BusEngine bus(store, clock, scanner, sink);

    const std::string guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a4";
    check(!bus.init_home("not-a-guid").ok, "bad server guid refused");
    check(bus.init_home(guid, "000000000000000a").ok, "init_home succeeds");

    // #1016 §2.4 uniqueness-by-construction name validation
    check(!bus.add_ai("rowan.2").ok, "AI name ending in .<digits> refused");
    check(!bus.add_ai(guid).ok, "AI name shaped like GUID refused");
    // One name, one directory on every platform: names Windows would alter or alias are refused everywhere.
    for (const char* aliased : {"emma.", "emma..", "con", "CON", "Nul", "aux.txt", "prn.tar.gz", "com1", "COM9.x",
                                "lpt1", "lpt0", "com0", "emma~1"}) {
        check(!bus.add_ai(aliased).ok, (std::string("Windows-aliased AI name refused: ") + aliased).c_str());
    }
    for (const char* fine : {"console", "connie", "com", "com10", "lpt", "lptx", "nulla", "e.mma", "aux-2"}) {
        std::string why;
        check(valid_ai_name(fine, &why), (std::string("near-miss AI name accepted: ") + fine).c_str());
    }
    check(bus.add_ai("emma", "studio", {"emma-code"}).ok, "add emma + emma-code");
    check(bus.add_ai("rowan", "studio", {"rowan-code"}).ok, "add rowan + rowan-code");

    std::uint64_t e1 = 0, e2 = 0, r1 = 0;
    check(bus.open_session("emma", e1, "Core L3!!", "studio", true).ok, "open emma session 1");
    check(bus.open_session("emma", e2, "second", "studio", true).ok, "open emma session 2");
    check(bus.open_session("rowan", r1, "coord", "studio", false).ok, "open rowan session 1");

    // Precedence & normalization (#1016 §2.1-2.2)
    check(bus.set_session_slug(e1, "CORE L3!!").ok, "case-only tab rename");
    check(bus.snapshot().retired_bridges.empty(), "unchanged normalized address remains live");
    check(bus.set_session_slug(e2, "core-l3").code == "address_taken", "cannot take sibling address");
    BusEngine reopened(store, clock, scanner, sink);
    const auto saved = reopened.snapshot();
    check(saved.sessions.size() == 3 && saved.sessions[0].slug == "CORE L3!!" && saved.sessions[1].slug == "second", "persist distinct tab labels");
    check(bus.set_session_slug(e1, "code").code == "address_taken", "slug 'code' refused against outside emma-code");
    check(bus.set_session_slug(e1, "test.99").code == "bad_slug", "slug ending in .<digits> refused");

    // Bare name reaches continuing session (e1); self-send refused, cross-session same-AI works
    SendReceipt self = bus.send(SendRequest{e1, {}, "emma", "hi", "body", {}, {}});
    check(!self.status.ok && self.status.code == "self_send", "direct self-send to same session refused");

    SendReceipt cross_same = bus.send(SendRequest{e1, {}, "emma." + std::to_string(e2), "self-other", "cross session", {}, {}});
    check(cross_same.status.ok && cross_same.target_session == e2, "cross-session same-AI delivery succeeds");

    const auto send_tab = [&](std::uint64_t sender, const std::string& address) {
        return bus.send(SendRequest{sender, {}, address, "exact tab", "hello tab", {}, {}});
    };
    const std::string second_tab = "nexus-emma-" + std::to_string(e2);
    const auto direct = send_tab(r1, second_tab);
    check(direct.status.ok && direct.target_session == e2, "tab address selects non-continuing session");
    check(bus.set_session_slug(e2, "renamed").ok, "rename addressed tab");
    const auto sibling = send_tab(e1, second_tab);
    check(sibling.status.ok && sibling.target_session == e2, "same-AI tab address survives rename");
    check(send_tab(e2, second_tab).status.code == "self_send", "tab address cannot send to itself");
    check(send_tab(e1, "nexus-rowan-" + std::to_string(e2)).status.code == "unknown_session",
          "wrong owner never redirects to the owner's continuing session");
    check(send_tab(r1, "nexus-emma-999").status.code == "unknown_session", "unknown tab refused");

    // nexus/ stripping + case-insensitive lookup + short slug lookup
    SendReceipt prefixed = bus.send(SendRequest{r1, {}, "NEXUS/EMMA", "prefixed", "hello emma", {}, {}});
    check(prefixed.status.ok && prefixed.target_session == e1, "nexus/emma routes to continuing e1");

    SendReceipt by_slug = bus.send(SendRequest{r1, {}, "EMMA-CORE-L3", "by-slug", "hi slug", {}, {}});
    check(by_slug.status.ok && by_slug.target_session == e1, "case-insensitive slug routing works");

    // Permanent <server_guid>.<id> identity
    const std::string perm_e2 = guid + "." + std::to_string(e2);
    SendReceipt by_perm = bus.send(SendRequest{r1, {}, perm_e2, "by-guid", "hi permanent id", {}, {}});
    check(by_perm.status.ok && by_perm.target_session == e2, "permanent <guid>.<id> routing works");

    // Foreign nexus identity refused until v2-coordination
    SendReceipt foreign = bus.send(SendRequest{r1, {}, "11111111-2222-7333-8444-555555555555.42", "x", "hi", {}, {}});
    check(!foreign.status.ok && foreign.status.code == "cross_nexus_unsupported", "foreign GUID refused cleanly");

    // Outside-session endpoint (<ai>-code) must NOT carry nexus/
    SendReceipt bad_code = bus.send(SendRequest{e1, {}, "nexus/rowan-code", "x", "hi", {}, {}});
    check(!bad_code.status.ok && bad_code.status.code == "outside_not_local", "nexus/<ai>-code refused");

    std::string relayed_to;
    bus.set_outside_relay_fn([&](const std::string& ep, const SendRequest&) {
        relayed_to = ep;
        return Status::Ok();
    });
    SendReceipt ok_code = bus.send(SendRequest{e1, {}, "rowan-code", "outside", "outside ping", {}, {}});
    check(ok_code.status.ok && ok_code.outside_bridge && relayed_to == "rowan-code", "rowan-code routes to outside bridge");

    // Reply strictly validates original sender identity
    check(bus.dispatch_session(e2).status.ok, "dispatch e2 ok");
    SendReceipt bad_reply = bus.send(SendRequest{e2, {}, "emma", "re", "wrong recipient", by_perm.message_id, {}});
    check(!bad_reply.status.ok && bad_reply.status.code == "reply_target_mismatch", "reply target mismatch refused");
    SendReceipt good_reply = bus.send(SendRequest{e2, {}, "rowan", "re", "good reply", by_perm.message_id, {}});
    check(good_reply.status.ok, "reply to original sender succeeds");

    // Reply to a reply from e2. Bare emma normally routes to e1.
    check(bus.dispatch_session(r1).status.ok, "dispatch reply to r1");
    const auto wrong_tab = bus.send(SendRequest{r1, {}, "emma." + std::to_string(e1),
                                                "re", "wrong tab", good_reply.message_id, {}});
    check(!wrong_tab.status.ok && wrong_tab.status.code == "reply_target_mismatch",
          "explicit sibling tab disagrees with original sender");
    const auto threaded = bus.send(SendRequest{r1, {}, "NEXUS/EMMA", "re", "follow up", good_reply.message_id, {}});
    check(threaded.status.ok && threaded.target_session == e2 && threaded.resolved_address == perm_e2,
          "reply returns to sender tab instead of continuing tab");
    const auto thread = bus.messages_for_session(e2);
    check(!thread.empty() && thread.back().id == threaded.message_id &&
          thread.back().reply_to == good_reply.message_id &&
          thread.back().prompt.find("In reply to: " + good_reply.message_id) != std::string::npos,
          "follow-up retains immediate parent in the inbox and prompt");

    // Archive continuing session e1 -> continuing advances to e2; untaken mail moves; archived short addr refused
    check(bus.archive_session(e1).ok, "archive e1 succeeds");
    check(send_tab(r1, "nexus-emma-" + std::to_string(e1)).status.code == "unknown_session",
          "closed tab refused even when a continuing session exists");
    SendReceipt after_arch_short = bus.send(SendRequest{r1, {}, "emma-core-l3", "s", "should fail", {}, {}});
    check(!after_arch_short.status.ok && after_arch_short.status.code == "archived_short_address" &&
          after_arch_short.status.message.find(guid + ".1") != std::string::npos,
          "archived short address refused naming lastHolder and continuing session");

    SendReceipt after_arch_perm = bus.send(SendRequest{r1, {}, guid + ".1", "id-fwd", "should forward to e2", {}, {}});
    check(after_arch_perm.status.ok && after_arch_perm.target_session == e2, "archived permanent identity forwards to e2");
    check(bus.delivery_status("rowan", prefixed.message_id).find("waiting") != std::string::npos,
          "moved untaken message moved from e1 to e2");

    // Lowercase bridge receive + upstream_id dedup + 7d drain window
    SendReceipt upper_bridge = bus.receive_bridge(BridgeReceiveRequest{"nexus/Emma.2", "u-1", "rowan-code", "hi", "body", {}});
    check(!upper_bridge.status.ok && upper_bridge.status.code == "bad_bridge_stream", "uppercase bridge stream refused");
    SendReceipt br1 = bus.receive_bridge(BridgeReceiveRequest{"nexus/emma.2", "u-1", "rowan-code", "hi", "bridge body", {}});
    check(br1.status.ok, "lowercase bridge receive accepted");
    SendReceipt br1_dup = bus.receive_bridge(BridgeReceiveRequest{"nexus/emma.2", "u-1", "rowan-code", "hi", "bridge body", {}});
    check(br1_dup.status.ok && br1_dup.message_id.empty(), "duplicate upstream_id deduplicated cleanly");

    // Retired stream within 7d forwards via identity, after 7d returns "refused: retired address"
    SendReceipt br_ret = bus.receive_bridge(BridgeReceiveRequest{"nexus/emma-core-l3", "u-2", "rowan-code", "drain", "within 7d", {}});
    check(br_ret.status.ok && br_ret.target_session == e2, "7d bridge drain forwards to continuing e2");
    clock.advance(kBridgeDrainMs + 1000);
    bus.tick();
    SendReceipt br_exp = bus.receive_bridge(BridgeReceiveRequest{"nexus/emma-core-l3", "u-3", "rowan-code", "expired", "past 7d", {}});
    check(!br_exp.status.ok && br_exp.status.code == "retired_address", "expired bridge stream returns retired refusal");
    check(bus.who().find("server=" + guid) != std::string::npos, "who lists server GUID");
}

void test_secret_scanner_gate() {
    std::printf("-- secret_scanner_gate\n");
    MemoryStoreBackend store;
    ManualClock clock;
    BuiltinSecretScanner scanner;
    scanner.add_known_secret("custom_vault_secret", "topsecret-token-xyz-999");
    TestWakeSink sink;
    BusEngine bus(store, clock, scanner, sink);
    check(bus.init_home("0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a4").ok, "init_home");
    check(bus.add_ai("emma").ok, "add emma");
    check(bus.add_ai("rowan").ok, "add rowan");
    std::uint64_t e1 = 0, r1 = 0;
    check(bus.open_session("emma", e1).ok, "open e1");
    check(bus.open_session("rowan", r1).ok, "open r1");

    const std::string leaks[] = {
        "sk-ant-api03-abcdefghijklmnopqrstuvwxyz1234",
        "sk-proj-abcdefghijklmnopqrstuvwxyz1234",
        "AKIAIOSFODNN7EXAMPLE",
        "ghp_1234567890abcdef1234567890abcdef",
        "xoxb-1234567890-1234567890-abcdefghijkl",
        "AGE-SECRET-KEY-1QQQQQQQQQQQQQQQQQQQQQQQQQQQQQQQQQQ",
        "-----BEGIN OPENSSH PRIVATE KEY-----\nabc\n-----END OPENSSH PRIVATE KEY-----",
        "topsecret-token-xyz-999"
    };
    for (const auto& secret : leaks) {
        const SendReceipt rc = bus.send(SendRequest{e1, {}, "rowan", "leak test", "here: " + secret, {}, {}});
        check(!rc.status.ok && rc.status.code == "secret_detected", "secret send refused");
        check(rc.status.message.find(secret) == std::string::npos, "refusal never echoes secret bytes");
    }
    check(bus.snapshot().messages.empty(), "refused secret messages never persisted in store");
    check(!bus.board_post(BoardPostRequest{"emma", {}, "token=ghp_1234567890abcdef1234567890abcdef", {}}).status.ok,
          "board_post refuses secret material");
    check(!bus.schedule(ScheduleRequest{e1, "emma", "rowan", "wake", "sk-ant-api03-secretvalue12345678", "", "10m", "", ""}).status.ok,
          "schedule refuses secret material");

    // Redact mode stores only redacted placeholder
    BusEngine redact_bus(store, clock, scanner, sink, BusOptions{SecretPolicy::Redact, true, false});
    const SendReceipt red = redact_bus.send(SendRequest{e1, {}, "rowan", "check key", "key AKIAIOSFODNN7EXAMPLE here", {}, {}});
    check(red.status.ok, "redact policy delivers sanitized message");
    check(sink.delivered.back().prompt.find("AKIAIOSFODNN7EXAMPLE") == std::string::npos &&
          sink.delivered.back().prompt.find("[REDACTED:aws_access_key]") != std::string::npos,
          "redacted message replaces secret before storage/delivery");
}

// What an AI left running is named whole in the first summary it is really given, and counted from then on; a start that
// fails, or a driver that is busy, gave it nothing, and the next one says it all again.
void test_left_running_is_told_when_it_is_given() {
    std::printf("-- left_running_is_told_when_it_is_given\n");
    MemoryStoreBackend store;
    ManualClock clock(1'796'000'000'000ull);
    BuiltinSecretScanner scanner;
    TestWakeSink sink;
    BusEngine bus(store, clock, scanner, sink);
    check(bus.init_home("0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a5").ok, "init_home");
    check(bus.add_ai("emma").ok && bus.add_ai("rowan").ok, "add AIs");
    std::uint64_t e1 = 0, r1 = 0;
    check(bus.open_session("emma", e1, {}, "local", true).ok && bus.open_session("rowan", r1, {}, "local", true).ok, "open");
    std::vector<std::string> running = {"own-1: a job"};
    int told = 0;
    bus.set_left_running_fn([&](const std::string& ai) { return ai == "rowan" ? running : std::vector<std::string>{}; },
                            [&](const std::string&, const std::vector<std::string>& lines) { told += static_cast<int>(lines.size()); });
    const auto send = [&](const char* subject) {
        check(bus.send(SendRequest{e1, {}, "rowan", subject, "x", {}, {}}).status.ok, "send");
    };
    const auto has = [&](const char* part) { return !sink.delivered.empty() && sink.delivered.back().prompt.find(part) != std::string::npos; };
    send("first");
    check(bus.dispatch_session(r1).delivered_messages == 1 && !has("What you left running"), "a session's first turn has no summary");
    const auto away = [&] {
        clock.advance(3 * 3600 * 1000);
        bus.on_driver_state(r1, DriverSessionState{true, false, 0, clock.now_ms() - 3 * 3600 * 1000 + 1, false, false});
    };
    away();
    send("second");
    for (const auto kind : {WakeDeliveryOutcome::Kind::BusyRetryLater, WakeDeliveryOutcome::Kind::FailedStart}) {
        sink.next_kind = kind;
        (void)bus.dispatch_session(r1);
        check(has("- own-1: a job") && told == 0, "named to a driver that did not take it");
        clock.advance(120000);
    }
    sink.next_kind = WakeDeliveryOutcome::Kind::AcceptedInTurn;
    (void)bus.dispatch_session(r1);
    check(has("- own-1: a job") && !has("named in an earlier summary") && told == 1, "and named whole again to the one that did");
    away();
    running.push_back("own-2: another");
    send("third");
    (void)bus.dispatch_session(r1);
    check(has("- own-2: another") && !has("- own-1: a job") && has("- and 1 more you declared, named in an earlier summary"),
          "a long gap with work running is reason enough; what was named is counted");
    send("a moment later");
    (void)bus.dispatch_session(r1);
    check(!has("since you were last here"), "nothing changed since its last turn: no summary");
    away();
    send("fourth");
    (void)bus.dispatch_session(r1);
    check(!has("- own-1: a job") && !has("- own-2: another") && has("- and 2 more you declared"), "named once, counted after");
    check(told == 1 + 2 + 2, "told is said once for each summary that was given, and for none that was not");
}

// What is past the time an AI gave it is asked about in its next turn, which is reason enough for a summary, and again when
// that turn was not given (v1.0.80 src/sync/hub.cpp:6259-6266).
void test_a_declaration_past_its_time_is_asked_about() {
    std::printf("-- a_declaration_past_its_time_is_asked_about\n");
    MemoryStoreBackend store;
    ManualClock clock(1'796'000'000'000ull);
    BuiltinSecretScanner scanner;
    TestWakeSink sink;
    BusEngine bus(store, clock, scanner, sink);
    check(bus.init_home("0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a6").ok && bus.add_ai("emma").ok && bus.add_ai("rowan").ok, "home");
    std::uint64_t e1 = 0, r1 = 0;
    check(bus.open_session("emma", e1, {}, "local", true).ok && bus.open_session("rowan", r1, {}, "local", true).ok, "open");
    std::vector<std::string> due;
    bus.set_due_declarations_fn([&](const std::string& ai) { return ai == "rowan" ? due : std::vector<std::string>{}; },
                                [&](const std::string&, const std::vector<std::string>& lines) {
                                    if (std::find(lines.begin(), lines.end(), "own-1 (a run) is past.") != lines.end()) due.clear();
                                });
    const auto give = [&](const char* subject) {
        check(bus.send(SendRequest{e1, {}, "rowan", subject, "x", {}, {}}).status.ok, "send");
        (void)bus.dispatch_session(r1);
    };
    const auto has = [&](const char* part) { return !sink.delivered.empty() && sink.delivered.back().prompt.find(part) != std::string::npos; };
    give("first");
    bus.on_driver_state(r1, DriverSessionState{true, false, 0, clock.now_ms(), false, false});
    give("second");
    check(!has("What changed while you were away"), "nothing to say");
    due = {"own-1 (a run) is past."};
    sink.next_kind = WakeDeliveryOutcome::Kind::BusyRetryLater;
    give("third");
    check(!due.empty(), "a turn that was not given asked nothing");
    clock.advance(120000);
    sink.next_kind = WakeDeliveryOutcome::Kind::AcceptedInTurn;
    (void)bus.dispatch_session(r1);
    check(has("[nexus: since you were last here]\nWhat changed while you were away:\n- own-1 (a run) is past.") && due.empty(), "asked");
    give("fourth");
    check(!has("is past."), "once");
    // The person's own prompt asks it too, and has asked once its turn was given the summary.
    due = {"own-1 (a run) is past."};
    const std::string summary = bus.return_summary(r1);
    check(summary.find("- own-1 (a run) is past.") != std::string::npos && !due.empty(), "in the summary of the person's prompt");
    check(bus.return_summary_given(r1, "").ok && !due.empty(), "a prompt without it has not asked");
    check(bus.return_summary_given(r1, summary).ok && due.empty(), "given with it, it has");
}

// The return summary's words and when it comes (v1 src/sync/hub.cpp:6235-6298): the account, an until time once, a collaborator
// away once the driver restarted; mail that waits besides what the turn gives; and what it sent, the newest three.
void test_return_summary_as_v1() {
    std::printf("-- return_summary_as_v1\n");
    MemoryStoreBackend store;
    ManualClock clock(1'796'000'000'000ull);
    BuiltinSecretScanner scanner;
    TestWakeSink sink;
    BusEngine bus(store, clock, scanner, sink);
    check(bus.init_home("0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a5").ok, "init_home");
    check(bus.add_ai("emma").ok && bus.add_ai("rowan").ok, "add AIs");
    std::uint64_t e1 = 0, r1 = 0;
    check(bus.open_session("emma", e1, {}, "local", true).ok && bus.open_session("rowan", r1, {}, "local", true).ok, "open");
    std::string account = "north";
    std::vector<std::string> due;
    bus.set_return_facts_fn([&](const std::string&, std::uint64_t, ReturnFacts& facts) { facts.account = account; });
    bus.set_due_declarations_fn([&](const std::string&) { return due; }, [&](const std::string&, const std::vector<std::string>&) { due.clear(); });
    const auto drive = [&](bool replied, bool restarted, bool started) {
        DriverSessionState st;
        st.driver_running = true;
        st.last_turn_at_ms = clock.now_ms();
        st.replied = replied;
        st.restarted_since_last_turn = restarted;
        st.server_started = started;
        bus.on_driver_state(r1, st);
    };
    const std::string head = "[nexus: since you were last here]\nWhat changed while you were away:\n- ";
    drive(false, true, true);
    check(bus.return_summary(r1).empty(), "a conversation it has not answered in gets none");
    check(bus.return_summary_given(r1, "").ok, "its turn opened");
    drive(true, false, false);
    check(bus.return_summary(r1).empty(), "nothing changed");
    account = "south";
    std::string text = bus.return_summary(r1);
    check(text == head + "Your account changed from north to south.\nNothing is in flight.\nYour presence: on duty.\n\n", "the account");
    check(bus.return_summary(r1) == text, "owed until a turn has it");
    check(bus.return_summary_given(r1, text).ok && bus.return_summary(r1).empty(), "and said once");
    due = {"own-3 (a run) is past its until time, 2026-12-01T18:00:00Z: release it."};
    const std::vector<std::string> running = {"own-3: a run"};
    bus.set_left_running_fn([&](const std::string&) { return running; });
    text = bus.return_summary(r1);
    check(text == head + "own-3 (a run) is past its until time, 2026-12-01T18:00:00Z: release it." "\nWhat you left running:\n- own-3: a run\nYour presence: on duty.\n\n", "an until time that passed");
    check(bus.return_summary_given(r1, text).ok && bus.return_summary(r1).empty(), "asked of it once");
    // What waits behind the prompt that had it opens its turn before the driver is polled again: the gap is said once.
    clock.advance(5 * 3600 * 1000);
    text = bus.return_summary(r1);
    check(text == head + "It has been 5 hours since your last turn here.\nWhat you left running:\n- and 1 more you declared, named in "
                         "an earlier summary and unchanged since; nexus_own list names every one\nYour presence: on duty.\n\n", "a gap");
    check(bus.return_summary_given(r1, text).ok && bus.return_summary(r1).empty(), "said once");
    // What changed changes back while the prompt that has the summary waits: what it named stays named.
    bus.set_left_running_fn([](const std::string&) { return std::vector<std::string>{"own-3: a run", "own-9: a long one"}; });
    account = "east";
    text = bus.return_summary(r1);
    check(text.find("\n- own-9: a long one\n- and 1 more you declared") != std::string::npos, "the new one is named");
    account = "south";
    check(bus.return_summary(r1).empty() && bus.return_summary_given(r1, text).ok, "nothing to say any more, but it was said");
    account = "east";
    text = bus.return_summary(r1);
    check(text.find("own-9") == std::string::npos && text.find("\n- and 2 more you declared") != std::string::npos, "named once");
    account = "south";
    check(bus.return_summary_given(r1, text).ok, "given");
    bus.set_left_running_fn([&](const std::string&) { return running; });
    // The prompt has the summary with its secrets out, and has asked and named all the same.
    bus.set_redactor([](std::string_view in) {
        std::string out(in);
        if (const auto at = out.find("hush"); at != std::string::npos) out.replace(at, 4, "[REDACTED]");
        return out;
    });
    due = {"own-4 (a hush run) is past its until time."};
    text = bus.return_summary(r1);
    text.replace(text.find("hush"), 4, "[REDACTED]");
    check(bus.return_summary_given(r1, text).ok && due.empty(), "asked in the words the AI was given");
    bus.set_redactor({});
    bus.set_left_running_fn({});
    drive(true, true, false);
    check(bus.return_summary(r1).empty(), "a driver that restarted is nothing by itself");
    FriendStatus ef;
    ef.name = "emma"; ef.state = "down";
    FriendStatus rf;
    rf.name = "rowan"; rf.state = "idle";
    bus.update_friends({ef, rf});
    text = bus.return_summary(r1);
    check(text.rfind(head + "Your driver restarted; current collaborator availability was restored below.\n"
                            "Collaborator availability:\n- Emma offline (driver down); ", 0) == 0, "with one away it is told");
    check(bus.return_summary_given(r1, text).ok && bus.return_summary(r1).empty(), "once");
    drive(true, false, true);
    for (const char* subject : {"s1", "s2", "s3", "s4"}) {
        clock.advance(1000);
        check(bus.send(SendRequest{r1, {}, "emma", subject, "x", {}, {}}).status.ok, "send");
    }
    check(bus.send(SendRequest{e1, {}, "rowan", "the one given", "x", {}, {}}).status.ok, "send");
    (void)bus.dispatch_session(r1);
    const std::string given = sink.delivered.empty() ? std::string() : sink.delivered.back().prompt;
    check(given.rfind(head + "The nexus server started again at ", 0) == 0, "a message's turn opens with it too");
    check(given.find("\"the one given\"") == std::string::npos && given.find("Waiting for you") == std::string::npos,
          "what the turn gives waits no more");
    check(given.find("\nYou sent 4 messages not yet given to their recipients; the newest 3 named here, every one in nexus_own list, ") !=
              std::string::npos && given.find("\"s1\"") == std::string::npos && given.find("\"s4\" (id ") != std::string::npos,
          "the newest three it sent");
}

// Mail held for one AI brings every session to each pass: no summary is built for a turn that does not open.
void test_a_pass_builds_no_summary_for_nothing() {
    std::printf("-- a_pass_builds_no_summary_for_nothing\n");
    MemoryStoreBackend store;
    ManualClock clock(1'796'000'000'000ull);
    BuiltinSecretScanner scanner;
    TestWakeSink sink;
    BusEngine bus(store, clock, scanner, sink);
    check(bus.init_home("0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a5").ok && bus.add_ai("emma").ok && bus.add_ai("rowan").ok, "home");
    std::uint64_t e1 = 0, r1 = 0;
    check(bus.open_session("emma", e1, {}, "local", true).ok && bus.open_session("rowan", r1, {}, "local", true).ok, "open");
    int built = 0;
    bus.set_return_facts_fn([&](const std::string&, std::uint64_t, ReturnFacts&) { ++built; });
    bus.set_summary_waits_fn([](const std::string&, std::uint64_t) { return false; });
    check(bus.set_duty("rowan", Duty::Off, "+2h", "away", r1).ok, "off duty");
    check(bus.send(SendRequest{e1, {}, "rowan", "held", "x", {}, {}}).status.ok, "held mail");
    check(bus.dispatch_all() == 0 && built == 0, "a pass over held mail asks for nothing");
    check(bus.set_duty("rowan", Duty::On, {}, {}, r1).ok, "back");
    check(bus.dispatch_all() == 1 && built > 0, "the turn that opens does");
}

void test_duty_availability_and_friend_notes() {
    std::printf("-- duty_availability_and_friend_notes\n");
    MemoryStoreBackend store;
    ManualClock clock(1'796'000'000'000ull);
    BuiltinSecretScanner scanner;
    TestWakeSink sink;
    BusEngine bus(store, clock, scanner, sink);
    check(bus.init_home("0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a4").ok, "init_home");
    check(bus.add_ai("emma").ok, "add emma");
    check(bus.add_ai("rowan").ok, "add rowan");
    std::uint64_t e1 = 0, r1 = 0;
    check(bus.open_session("emma", e1, {}, "local", true).ok, "open e1");
    check(bus.open_session("rowan", r1, {}, "local", true).ok, "open r1");

    // Off-duty holds peer mail and informs sender, never dispatches while off
    check(bus.set_duty("rowan", Duty::Off, "+2h", "reading design doc", r1).ok, "rowan sets off duty");
    const SendReceipt held_rc = bus.send(SendRequest{e1, {}, "rowan", "review", "please check PR", {}, {}});
    check(held_rc.status.ok && held_rc.stage == MessageStage::Held &&
          held_rc.status_line.find("off duty") != std::string::npos,
          "peer mail held with off-duty presence reason");
    check(bus.dispatch_session(r1).attempted_messages == 0, "dispatch while off duty delivers 0 peer msgs");

    // Fresh session gets zero return summary; replied session receives full return summary
    std::string fresh_summary;
    check(bus.set_duty("rowan", Duty::On, {}, {}, r1, &fresh_summary).ok, "set duty On");
    check(fresh_summary.empty(), "fresh un-replied session suppressed return summary");
    check(bus.dispatch_session(r1).status.ok, "dispatch r1"); // delivers held_rc & marks r1 replied
    check(bus.delivery_status("emma", held_rc.message_id).rfind("DELIVERED", 0) == 0, "held message delivered after On duty");

    // Put rowan off duty again, seed Collaborator availability, send 2 msgs, resume -> ReturnSummary!
    bus.set_availability("emma", RuntimeAvailability{false, true, 1'796'003'600, 0, false, {}, false, 0, bit(NoteKind::Stopped)});
    FriendStatus ef;
    ef.name = "emma";
    ef.state = "idle";
    ef.out_of_credits = true;
    ef.least_left = 0;
    ef.reset_at = 1'796'003'600;
    ef.children = {"child-1"};
    FriendStatus rf;
    rf.name = "rowan";
    rf.state = "idle";
    rf.off_duty = true;
    bus.update_friends({ef, rf});

    check(bus.set_duty("rowan", Duty::Off, "+1h", "focus", r1).ok, "set duty Off");
    const SendReceipt m1 = bus.send(SendRequest{e1, {}, "rowan", "first", "msg 1", {}, {}});
    clock.advance(5000);
    const SendReceipt m2 = bus.send(SendRequest{e1, {}, "rowan", "second", "msg 2", {}, {}});
    check(m1.status.ok && m2.status.ok, "both queued while off duty");

    // Available prevents mid-turn delivery while turn_open = true!
    std::string resume_summary;
    check(bus.set_duty("rowan", Duty::Available, {}, {}, r1, &resume_summary).ok, "set duty Available");
    check(resume_summary.find("[nexus: since you were last here]") != std::string::npos &&
          resume_summary.find("Collaborator availability:") != std::string::npos &&
          resume_summary.find("Emma offline for credits; 1 child running") != std::string::npos &&
          resume_summary.find("follows emma's message") != std::string::npos,
          "return summary lists availability, waiting mail chain, and presence");

    bus.on_driver_state(r1, DriverSessionState{true, true, 0, clock.now_ms(), false, true}); // human turn open
    check(bus.dispatch_session(r1).attempted_messages == 0, "available duty never injects mid-turn");
    bus.on_driver_state(r1, DriverSessionState{true, false, 0, clock.now_ms(), false, false}); // turn closed
    check(bus.dispatch_session(r1).delivered_messages == 2, "available duty delivers batch when idle");

    // FriendNotes v1.0.35 parity: immediate 0ms bypass, 0% credit, reliesOn override, stuck & landed
    FriendNotes fn;
    FriendStatus a1;
    a1.name = "stella"; a1.state = "working"; a1.least_left = 50;
    FriendStatus a2;
    a2.name = "emma"; a2.state = "idle"; a2.least_left = 50;
    fn.observe(1000, {a1, a2}, {}, [](const std::string&) { return bit(NoteKind::Stopped); }, {},
               [](const std::string& to, const std::string& about) { return to == "emma" && about == "stella"; });
    // Even with NoteKind::Stopped muted, reliesOn override delivers Stella blocked/driver-down immediately (0ms)!
    a1.state = "down";
    a1.offline = "driver down: crash";
    a1.children = {"worker-1", "worker-2"};
    fn.observe(1001, {a1, a2}, {Undelivered{"nx-1", "emma", "stella"}},
               [](const std::string&) { return bit(NoteKind::Stopped); }, {},
               [](const std::string& to, const std::string& about) { return to == "emma" && about == "stella"; });
    const auto notes_now = fn.ready("emma", 1001); // 0 ms elapsed since observe!
    check(!notes_now.empty() && notes_now[0].find("2 children running") != std::string::npos,
          "FriendNotes immediate 0ms bypass + reliesOn mute override + child count verified");
    fn.given("emma", 1001);
}

void test_delayed_friend_note_uses_current_child_count() {
    FriendNotes notes;
    FriendStatus emma;
    emma.name = "emma";
    emma.state = "working";
    emma.account = "a@example.com";
    emma.children.assign(48, "worker");
    FriendStatus stella;
    stella.name = "stella";
    stella.state = "idle";

    constexpr std::uint64_t credits_at = 7'001'000;
    notes.observe(credits_at - 1000, {emma, stella}, {}, {});
    emma.out_of_credits = true;
    notes.observe(credits_at, {emma, stella}, {}, {});
    const auto immediate = notes.ready("stella", credits_at);
    check(immediate.size() == 1 &&
          immediate[0].find("Emma offline for credits; 48 children running, on a@example.com") != std::string::npos,
          "credit notice reports the original count while those children still run");

    constexpr std::uint64_t delivery_at = credits_at + 4 * 60'000;
    emma.children.clear();
    emma.state = "idle";
    notes.observe(delivery_at, {emma, stella}, {}, {});
    const auto delayed = notes.ready("stella", delivery_at);
    check(delayed.size() == 1 &&
          delayed[0].find("Emma offline for credits; zero children running now (48 children running at "
                          "1970-01-01T01:56:41Z), on a@example.com") != std::string::npos,
          "delayed credit notice reports the current count and timestamps the original count");
}

// Stella's peer case (app/tests/days/tool_day.py): what an AI reads of a message to its tab, in v1.0.80's words.
void test_a_message_to_a_tab_has_a_reply_address() {
    std::printf("-- a_message_to_a_tab_has_a_reply_address\n");
    MemoryStoreBackend store;
    ManualClock clock(1'796'000'000'000ull);
    BuiltinSecretScanner scanner;
    TestWakeSink sink;
    BusEngine bus(store, clock, scanner, sink);
    check(bus.init_home("0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a7").ok && bus.add_ai("ai-codex").ok && bus.add_ai("ai-claude").ok, "home");
    std::uint64_t from = 0, first = 0, to = 0;
    check(bus.open_session("ai-codex", first).ok && bus.open_session("ai-codex", from).ok && bus.open_session("ai-claude", to).ok, "open");
    const auto given = [&](const std::string& address) {
        const auto sent = bus.send(SendRequest{from, {}, address, "Tool day", "DAY_PEER", {}, {}});
        check(sent.status.ok && bus.dispatch_session(to).delivered_messages == 1, "given");
        const std::string& text = sink.delivered.back().prompt;
        check(text.find("Nexus message from ai-codex (id " + sent.message_id + ")\nSent: ") != std::string::npos, "the sender, once");
        check(text.find("What ai-codex wrote is between the two lines") != std::string::npos && text.find("DAY_PEER") != std::string::npos,
              "whose words they are");
        return text;
    };
    const std::string reply = "\nReply address: nexus-ai-codex-" + std::to_string(from) + "\n";
    check(given("nexus-ai-claude-" + std::to_string(to)).find(reply) != std::string::npos, "a tab is told the tab that wrote");
    check(given("ai-claude").find("Reply address: ") == std::string::npos, "an AI by its name is not, as in v1");
}

void test_ack_identity_after_commit_retry() {
    for (bool legacy : {false, true}) {
        MemoryStoreBackend store;
        store.set_legacy_mode(legacy);
        ManualClock clock(1000);
        BuiltinSecretScanner scanner;
        TestWakeSink sink;
        BusEngine bus(store, clock, scanner, sink);
        check(bus.init_home("0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a4").ok, "init ack fixture");
        check(bus.add_ai("alpha").ok && bus.add_ai("beta").ok, "register ack peers");
        std::uint64_t from = 0, to = 0;
        check(bus.open_session("alpha", from).ok && bus.open_session("beta", to).ok, "open ack peers");
        const auto a = bus.send(SendRequest{from, {}, "beta", "a", "one", {}, {}});
        const auto b = bus.send(SendRequest{from, {}, "beta", "b", "two", {}, {}});
        check(a.status.ok && b.status.ok && a.message_id != b.message_id, "distinct message receipts");
        sink.conflict_on_finish = &store;
        const auto report = bus.dispatch_session(to);
        check(report.status.ok && report.attempted_messages == 2 && report.delivered_messages == 2,
              "a retried acknowledgement counts only committed messages");
        check(sink.delivered.size() == 1, "one sink call across the acknowledgement retry");
        if (sink.delivered.empty()) continue;
        const auto& req = sink.delivered.front();
        check(req.message_ids == std::vector<std::string>{a.message_id, b.message_id}, "ordered batch identities");
        // v1's heading over several, and each one's place (src/server/supervisor.cpp:2470-2479).
        const auto first = req.prompt.find("\n\n[1 of 2]\nNexus message from alpha"), second = req.prompt.find("\n\n[2 of 2]\nNexus message from alpha");
        check(req.prompt.rfind("2 messages from other AIs waited for you. They are given here together, oldest first, each with the "
                               "time it was sent. nexus does not decide whether a later one replaces an earlier one: each stands as "
                               "written, unless its own words say otherwise.", 0) == 0 &&
                  first != std::string::npos && second != std::string::npos && first < second,
              "several messages come under one heading, each numbered");
        BusEngine reopened(store, clock, scanner, sink);
        const auto msgs = reopened.messages_for_session(to);
        check(msgs.size() == 2, "both receipts survived reopening");
        std::set<std::string> ids;
        for (const auto& m : msgs) {
            ids.insert(m.id);
            check(m.origin_session == to && m.attempt == req.expected_attempt &&
                  m.vendor_turn == "vt-" + std::to_string(req.expected_attempt) &&
                  m.stage == MessageStage::Delivered, "persisted matching turn acknowledgement");
        }
        check(ids == std::set<std::string>{a.message_id, b.message_id}, "exact persisted identities");
        check(reopened.dispatch_session(to).attempted_messages == 0, "no accepted message replayed");
        clock.advance(1000);
        check(reopened.send(SendRequest{from, {}, "beta", "c", "three", {}, {}}).status.ok && reopened.dispatch_session(to).delivered_messages == 1 &&
                  sink.delivered.back().prompt.find(" of ") == std::string::npos,
              "one alone has none");
    }
}

void test_cut_replay_keeps_warning_while_a_later_driver_holds_it() {
    MemoryStoreBackend store;
    ManualClock clock(1000);
    BuiltinSecretScanner scanner;
    TestWakeSink sink;
    BusEngine bus(store, clock, scanner, sink);
    check(bus.init_home("0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a4").ok, "init repeat cut fixture");
    check(bus.add_ai("alpha").ok && bus.add_ai("beta").ok, "register repeat cut peers");
    std::uint64_t from = 0, to = 0;
    check(bus.open_session("alpha", from).ok && bus.open_session("beta", to).ok, "open repeat cut peers");
    const auto sent = bus.send(SendRequest{from, {}, "beta", "cut", "mail may already have been read", {}, {}});
    check(sent.status.ok, "queue original mail");
    check(bus.dispatch_session(to).delivered_messages == 1, "give original mail once");
    if (sink.delivered.size() != 1) return;
    const auto original_attempt = sink.delivered.back().expected_attempt;
    check(bus.give_cut_turn_again({}, {original_attempt}).ok, "replay mail that the first driver could read");
    check(bus.dispatch_session(to).delivered_messages == 1, "the second driver accepts the replay");
    if (sink.delivered.size() != 2) return;
    const auto held_attempt = sink.delivered.back().expected_attempt;
    BusEngine reopened(store, clock, scanner, sink);
    const auto saved = reopened.messages_for_session(to);
    check(saved.size() == 1 && saved.front().given_again &&
          saved.front().vendor_turn == "vt-" + std::to_string(held_attempt), "persist warning and vendor turn together");
    check(reopened.give_cut_turn_again({held_attempt}, {}).ok, "restart before the second driver writes the replay");
    check(reopened.dispatch_session(to).delivered_messages == 1, "give mail to the third driver once");
    check(sink.delivered.size() == 3 && sink.delivered.back().message_ids == std::vector<std::string>{sent.message_id} &&
          sink.delivered.back().prompt.find("this message is given to you again") != std::string::npos,
          "the warning survives because the first driver may have read it");
}

struct CutMailOrderRig {
    MemoryStoreBackend store;
    ManualClock clock{1000};
    BuiltinSecretScanner scanner;
    TestWakeSink sink;
    BusEngine bus{store, clock, scanner, sink};
    std::uint64_t from = 0;
    std::uint64_t main = 0;
    std::uint64_t side = 0;

    bool open() {
        return bus.init_home("0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a4").ok &&
               bus.add_ai("alpha").ok && bus.add_ai("beta").ok &&
               bus.open_session("alpha", from).ok &&
               bus.open_session("beta", main, "main", "local", true).ok &&
               bus.open_session("beta", side, "side", "local", true).ok;
    }

    SendReceipt send(std::uint64_t to, const char* body) {
        return bus.send(SendRequest{from, {}, "beta." + std::to_string(to), "cut order", body, {}, {}});
    }
};

std::vector<std::string> cut_mail_delivery_ids(const TestWakeSink& sink, std::size_t from) {
    std::vector<std::string> ids;
    for (std::size_t i = from; i < sink.delivered.size(); ++i) {
        const auto& batch = sink.delivered[i].message_ids;
        ids.insert(ids.end(), batch.begin(), batch.end());
    }
    return ids;
}

void check_cut_mail_prompt(const WakeDeliveryRequest& request, const std::vector<const char*>& bodies,
                           std::size_t replay_count) {
    constexpr auto warning = "this message is given to you again";
    for (std::size_t i = 0; i < bodies.size(); ++i) {
        const auto at = request.prompt.find(bodies[i]);
        const auto next = i + 1 < bodies.size() ? request.prompt.find(bodies[i + 1]) : std::string::npos;
        check(at != std::string::npos && at < next, "rendered mail follows the delivery ID order");
        if (at == std::string::npos) continue;
        const auto mark = request.prompt.find(warning, at);
        check((mark != std::string::npos && mark < next) == (i < replay_count),
              "only mail from the cut turn carries the resend warning");
    }
}

// Closing the side tab moves its existing inbox into the main tab. Its mail predates the cut mail,
// but the cut group belongs at the front of the main tab's waiting work (v1 Hub::putBack).
void test_cut_mail_precedes_older_waiting_mail() {
    CutMailOrderRig rig;
    const bool opened = rig.open();
    check(opened, "cut ordering: set up a continuing tab and a side tab");
    if (!opened) return;

    const auto older = rig.send(rig.side, "OLDER-WAITING");
    const auto cut = rig.send(rig.main, "CUT-IN-MAIN");
    check(older.status.ok && cut.status.ok, "cut ordering: queue both envelopes");
    check(rig.bus.dispatch_session(rig.main).delivered_messages == 1, "give the main tab its own mail");
    if (rig.sink.delivered.size() != 1) return;
    check(rig.sink.delivered.back().message_ids == std::vector<std::string>{cut.message_id},
          "only main-tab mail reached the interrupted turn");
    const auto attempt = rig.sink.delivered.back().expected_attempt;
    check(rig.bus.archive_session(rig.side).ok, "move the side tab's older waiting mail to main");
    check(rig.bus.give_cut_turn_again({}, {attempt}).ok, "return the cut mail ahead of the inbox");
    const auto newer = rig.send(rig.main, "NEWER-WAITING");
    check(newer.status.ok, "queue a later ordinary envelope");

    check(rig.bus.set_duty("beta", Duty::On).ok, "ordinary peer mail may steer an open turn");
    const ScheduleRequest timer{rig.from, "alpha", "beta", "timer", "TIMER-WAITS-FOR-IDLE", "", "1m", "", ""};
    check(rig.bus.schedule(timer).status.ok, "queue a timer that becomes due at the replay");
    rig.clock.advance(60'000);
    (void)rig.bus.tick();

    check(rig.bus.dispatch_session(rig.main).delivered_messages == 1, "first dispatch is the cut mail alone");
    if (rig.sink.delivered.size() != 2) return;
    check(rig.sink.delivered[1].message_ids == std::vector<std::string>{cut.message_id},
          "the first dispatch preserves the original cut ID with no fresh work");
    check_cut_mail_prompt(rig.sink.delivered[1], {"CUT-IN-MAIN"}, 1);
    check(rig.sink.delivered[1].prompt.find("TIMER-WAITS-FOR-IDLE") == std::string::npos,
          "the due timer cannot join the replay batch");

    rig.bus.on_driver_state(rig.main, DriverSessionState{true, true, 0, rig.clock.now_ms(), false, true});
    check(rig.bus.dispatch_session(rig.main).delivered_messages == 2, "ordinary mail follows the replay in its own batch");
    check(cut_mail_delivery_ids(rig.sink, 1) == std::vector<std::string>{cut.message_id, older.message_id, newer.message_id},
          "the original cut ID precedes both ordinary waiting IDs");
    if (rig.sink.delivered.size() != 3) return;
    check_cut_mail_prompt(rig.sink.delivered[2], {"OLDER-WAITING", "NEWER-WAITING"}, 0);
    check(rig.sink.delivered[2].prompt.find("TIMER-WAITS-FOR-IDLE") == std::string::npos &&
              rig.bus.dispatch_session(rig.main).attempted_messages == 0,
          "the due timer stays out of the open turn");

    rig.bus.on_driver_state(rig.main, DriverSessionState{true, false, 0, rig.clock.now_ms(), false, false});
    check(rig.bus.dispatch_session(rig.main).delivered_messages == 1 &&
              rig.sink.delivered.back().prompt.find("TIMER-WAITS-FOR-IDLE") != std::string::npos,
          "the due timer goes once the driver is idle");
}

void test_second_cut_mail_precedes_older_waiting_mail() {
    CutMailOrderRig rig;
    const bool opened = rig.open();
    check(opened, "second cut ordering: set up a continuing tab and a side tab");
    if (!opened) return;

    const auto older = rig.send(rig.side, "WAITING-THROUGH-BOTH-CUTS");
    const auto original = rig.send(rig.main, "MAIL-FROM-FIRST-CUT");
    check(older.status.ok && original.status.ok, "second cut ordering: queue both envelopes");
    check(rig.bus.dispatch_session(rig.main).delivered_messages == 1, "give the first turn its mail");
    if (rig.sink.delivered.size() != 1) return;
    const auto first_attempt = rig.sink.delivered.back().expected_attempt;
    check(rig.bus.give_cut_turn_again({}, {first_attempt}).ok, "return the first cut mail");
    const auto joined = rig.send(rig.main, "MAIL-JOINING-THE-REPLAY");
    check(joined.status.ok, "queue ordinary mail before the first replay");
    check(rig.bus.dispatch_session(rig.main).delivered_messages == 1, "give the first replay on its own");
    if (rig.sink.delivered.size() < 2) return;
    check(rig.sink.delivered[1].message_ids == std::vector<std::string>{original.message_id},
          "the first replay retains its own original ID");
    check_cut_mail_prompt(rig.sink.delivered[1], {"MAIL-FROM-FIRST-CUT"}, 1);
    const auto replay_attempt = rig.sink.delivered[1].expected_attempt;

    check(rig.bus.set_duty("beta", Duty::On).ok, "ordinary peer mail may join the open replay turn");
    rig.bus.on_driver_state(rig.main, DriverSessionState{true, true, 0, rig.clock.now_ms(), false, true});
    check(rig.bus.dispatch_session(rig.main).delivered_messages == 1, "give the fresh mail in a separate attempt");
    check(cut_mail_delivery_ids(rig.sink, 1) == std::vector<std::string>{original.message_id, joined.message_id},
          "the original replay precedes the mail that just joined");
    std::vector<std::uint64_t> second_cut{replay_attempt};
    if (rig.sink.delivered.size() == 3) {
        check(rig.sink.delivered[2].is_turn_open_steer, "the fresh mail joins the same open turn");
        check_cut_mail_prompt(rig.sink.delivered[2], {"MAIL-JOINING-THE-REPLAY"}, 0);
        second_cut.push_back(rig.sink.delivered[2].expected_attempt);
    }
    const auto first_replay_end = rig.sink.delivered.size();

    check(rig.bus.archive_session(rig.side).ok, "move older waiting mail into main after the first replay");
    check(rig.bus.give_cut_turn_again({}, second_cut).ok, "cut the replay turn before it completes");
    BusEngine reopened(rig.store, rig.clock, rig.scanner, rig.sink);
    check(reopened.give_cut_turn_again({}, second_cut).ok, "a reopen may repeat the second cut receipt");
    check(reopened.dispatch_session(rig.main).delivered_messages == 2, "send both cut attempts without the waiting mail");
    if (rig.sink.delivered.size() <= first_replay_end) return;
    check(rig.sink.delivered[first_replay_end].message_ids == std::vector<std::string>{original.message_id, joined.message_id},
          "the second replay keeps both original IDs in the order written");
    check_cut_mail_prompt(rig.sink.delivered[first_replay_end], {"MAIL-FROM-FIRST-CUT", "MAIL-JOINING-THE-REPLAY"}, 2);
    check(reopened.dispatch_session(rig.main).delivered_messages == 1, "ordinary mail follows the second replay");
    check(cut_mail_delivery_ids(rig.sink, first_replay_end) ==
              std::vector<std::string>{original.message_id, joined.message_id, older.message_id},
          "the cut attempts precede the older waiting message across both dispatches");
    if (rig.sink.delivered.size() == first_replay_end + 2) {
        check_cut_mail_prompt(rig.sink.delivered.back(), {"WAITING-THROUGH-BOTH-CUTS"}, 0);
    }
    check(reopened.dispatch_session(rig.main).attempted_messages == 0, "repeating the cut receipt creates no extra copy");
}

void test_archive_during_delivery() {
    struct ArchivingSink final : WakeSink {
        BusEngine* bus = nullptr;
        Status archived;
        unsigned calls = 0;
        WakeDeliveryOutcome deliver(const WakeDeliveryRequest& req) override {
            if (++calls == 1) archived = bus->archive_session(req.session_id);
            return {WakeDeliveryOutcome::Kind::AcceptedInTurn, "accepted-after-archive", {}};
        }
        ReconcileProbe probe_attempt(std::uint64_t, std::uint64_t, const std::string&) override {
            return ReconcileProbe::ConfirmedNotAccepted;
        }
    } sink;
    MemoryStoreBackend store;
    ManualClock clock(1000);
    BuiltinSecretScanner scanner;
    BusEngine bus(store, clock, scanner, sink);
    sink.bus = &bus;
    check(bus.init_home("0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a4").ok, "archive race init");
    check(bus.add_ai("sender").ok && bus.add_ai("recipient").ok, "archive race roster");
    std::uint64_t sender = 0, first = 0, second = 0;
    check(bus.open_session("sender", sender).ok, "archive race sender");
    check(bus.open_session("recipient", first, "one", "local", true).ok, "archive race target");
    check(bus.open_session("recipient", second, "two", "local", true).ok, "archive race successor");
    const auto sent = bus.send(SendRequest{sender, {}, "recipient." + std::to_string(first),
                                           "archive race", "accept once", {}, {}});
    check(sent.status.ok, "archive race enqueue");
    const auto result = bus.dispatch_session(first);
    check(sink.archived.code == "delivery_in_progress", "archive deferred during wake callback");
    check(result.status.ok && result.delivered_messages == 1, "late acceptance belongs to original attempt");
    check(bus.archive_session(first).ok, "archive succeeds once delivery finishes");
    check(bus.dispatch_session(second).attempted_messages == 0 && sink.calls == 1,
          "successor never replays an accepted message");
    check(bus.delivery_status("sender", sent.message_id).rfind("DELIVERED", 0) == 0,
          "original sender sees delivery");
}

// A tab closed while it takes a peer's message, whose driver cannot say whether it had it: the session that goes on is
// told so once, and the message is never given to it as new.
void test_archive_tells_of_unknown_mail() {
    struct Sink final : WakeSink {
        bool tells = false;
        std::vector<std::pair<std::uint64_t, std::string>> told;
        std::vector<WakeDeliveryRequest> given;
        WakeDeliveryOutcome deliver(const WakeDeliveryRequest& req) override {
            given.push_back(req);
            return {WakeDeliveryOutcome::Kind::DispatchedPendingConfirm, {}, {}};
        }
        ReconcileProbe probe_attempt(std::uint64_t, std::uint64_t, const std::string&) override {
            return ReconcileProbe::MayHaveAccepted;
        }
        bool tell(std::uint64_t session, const std::string&, const std::string& notice) override {
            if (tells) told.emplace_back(session, notice);
            return tells;
        }
    };
    for (const bool live : {true, false}) {     // the session that goes on has a driver to tell, or its next mail starts one
        Sink sink;
        MemoryStoreBackend store;
        ManualClock clock(1000);
        BuiltinSecretScanner scanner;
        BusEngine bus(store, clock, scanner, sink);
        check(bus.init_home("0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a4").ok && bus.add_ai("emma").ok && bus.add_ai("rowan").ok,
              "archive unknown: init");
        std::uint64_t from = 0, first = 0, second = 0;
        check(bus.open_session("emma", from).ok && bus.open_session("rowan", first, "one", "local", true).ok &&
              bus.open_session("rowan", second, "two", "local", true).ok, "archive unknown: sessions");
        const auto sent = bus.send(SendRequest{from, {}, "rowan." + std::to_string(first), "plan", "the plan's words", {}, {}});
        check(sent.status.ok && bus.dispatch_session(first).attempted_messages == 1, "archive unknown: taken");
        check(bus.archive_session(first).ok, "archive unknown: closed mid-turn");
        const auto moved = bus.messages_for_session(second);
        check(moved.size() == 1 && moved[0].id == sent.message_id && moved[0].stage == MessageStage::Unknown,
              "archive unknown: the session that goes on has it, still unknown");
        check(bus.delivery_status("emma", sent.message_id).rfind("UNKNOWN:", 0) == 0, "archive unknown: its sender reads so");
        sink.tells = live;
        check(bus.dispatch_all() == 0 && sink.given.size() == 1, "archive unknown: it is no new mail");
        if (live) {
            check(sink.told.size() == 1 && sink.told[0].first == second &&
                  sink.told[0].second.find(sent.message_id) != std::string::npos, "archive unknown: told where the AI goes on");
        }
        const auto next = bus.send(SendRequest{from, {}, "rowan", "next", "after it", {}, {}});
        check(next.status.ok && bus.dispatch_all() == 1 && sink.given.size() == 2 && sink.given[1].session_id == second,
              "archive unknown: the next mail goes on");
        const bool beside = sink.given.back().prompt.find("may have been accepted before driver exit") != std::string::npos;
        check(beside == !live, "archive unknown: said beside the next mail, once in all");
        (void)bus.dispatch_all();
        check(sink.told.size() == (live ? 1u : 0u), "archive unknown: not told twice");
    }
}

// An AI that was removed (or that an import found v1's sessions of, and not in the roster) and is put back is the same AI:
// its session is open again under its own number, its mail waits in it, and it can be written to and set timers.
void test_ai_put_back() {
    TestWakeSink sink;
    MemoryStoreBackend store;
    ManualClock clock(1000);
    BuiltinSecretScanner scanner;
    BusEngine bus(store, clock, scanner, sink);
    check(bus.init_home("0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a4").ok && bus.add_ai("emma").ok && bus.add_ai("rowan").ok,
          "put back: init");
    std::uint64_t from = 0, own = 0;
    check(bus.open_session("emma", from).ok && bus.open_session("rowan", own, "main", "local", true).ok, "put back: sessions");
    const auto uid = find_ai(bus.snapshot(), "rowan")->ai_uid;
    check(bus.remove_ai("rowan").ok, "put back: removed");
    check(!bus.send(SendRequest{from, {}, "rowan", "s", "b", {}, {}}).status.ok, "put back: no mail while it is gone");
    for (int start = 0; start < 2; ++start) {   // the server adds every AI of the roster at each start
        check(bus.add_ai("rowan").ok, "put back: added");
        const BusState st = bus.snapshot();
        const auto* ai = find_ai(st, "rowan");
        check(ai != nullptr && !ai->removed && ai->ai_uid == uid, "put back: the same AI, no longer removed");
        check(std::count_if(st.ais.begin(), st.ais.end(), [](const AiEndpoint& a) { return a.name == "rowan"; }) == 1,
              "put back: one entry");
    }
    const auto sent = bus.send(SendRequest{from, {}, "rowan", "s", "b", {}, {}});
    check(sent.status.ok && sent.target_session == own, "put back: written to in the session it had");
    check(bus.schedule(ScheduleRequest{own, {}, "rowan", "own", "wake", "", "5m", "", ""}).status.ok, "put back: sets a timer");
    std::uint64_t second = 0;
    check(bus.open_session("rowan", second).ok && second != own, "put back: opens another session");

    // It goes on where it did: not in its lowest session but in the one that had its mail before. If that one has been
    // archived since, in one that is open.
    {
        check(bus.archive_session(own).ok && bus.restore_session(own, "rowan").ok, "put back: the older tab is closed and loaded");
        const auto goes_on = [&](const char* when) {
            const auto rc = bus.send(SendRequest{from, {}, "rowan", "s", "b", {}, {}});
            check(rc.status.ok, when);
            return rc.target_session;
        };
        check(goes_on("put back: before") == second, "put back: the younger tab goes on");
        check(bus.remove_ai("rowan").ok, "put back: removed again");
        BusEngine started(store, clock, scanner, sink);
        check(started.simulate_restart_recovery().ok && started.add_ai("rowan").ok, "put back: at a later start");
        check(goes_on("put back: after") == second, "put back: the younger tab still goes on");
        check(bus.remove_ai("rowan").ok && bus.archive_session(second).ok && bus.add_ai("rowan").ok, "put back: without that tab");
        check(goes_on("put back: the other") == own, "put back: the tab that is left goes on");
    }

    // A store that already holds both entries: the live one is the AI, whichever comes first.
    BusState both;
    for (const bool removed : {true, false}) {
        AiEndpoint ai;
        ai.ai_uid = removed ? 1 : 2;
        ai.name = "rowan";
        ai.removed = removed;
        both.ais.push_back(ai);
    }
    check(find_ai(both, "ROWAN")->ai_uid == 2 && find_ai_mut(both, "rowan")->ai_uid == 2, "put back: the live entry is found");
}

void test_copied_bus_restart() {
    MemoryStoreBackend source;
    ManualClock clock(10000);
    BuiltinSecretScanner scanner;
    TestWakeSink sink;
    BusEngine bus(source, clock, scanner, sink);
    check(bus.init_home("0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a4").ok, "copy: init");
    check(bus.add_ai("alpha").ok && bus.add_ai("beta").ok, "copy: add AIs");
    std::uint64_t from = 0, to = 0;
    check(bus.open_session("alpha", from).ok && bus.open_session("beta", to).ok, "copy: open sessions");
    const auto first = bus.send(SendRequest{from, {}, "beta", "first", "accepted", {}, {}});
    check(first.status.ok && bus.dispatch_session(to).delivered_messages == 1, "copy: first delivered");
    bus.on_driver_state(to, DriverSessionState{});
    sink.next_kind = WakeDeliveryOutcome::Kind::DispatchedPendingConfirm;
    const auto second = bus.send(SendRequest{from, {}, "beta", "second", "waiting", {}, {}});
    check(second.status.ok && bus.dispatch_session(to).attempted_messages == 1, "copy: second pending");
    const BusState live = bus.snapshot();
    check(live.messages.size() == 2, "copy: two messages");
    if (live.messages.size() != 2) return;
    check(live.messages[0].stage == MessageStage::Delivered &&
          live.messages[1].stage == MessageStage::TakenPending, "copy: mixed delivery stages");

    // Copy the exact same contents to an inactive replica and an active replacement.
    for (bool inactive : {true, false}) {
        auto copy = live;
        copy.read_only = inactive;
        MemoryStoreBackend replica;
        replica.seed_legacy_blob(encode_state(copy));
        TestWakeSink replacement;
        BusEngine restored(replica, clock, scanner, replacement);
        check(restored.migrate_legacy().ok, "copy: restore keyed records");
        const auto commits = replica.commit_count();
        const auto result = restored.simulate_restart_recovery();
        if (inactive) {
            check(result.code == "read_only", "copy: recovery refuses inactive home");
            check(replica.commit_count() == commits, "copy: no recovery commit on inactive home");
            check(encode_state(restored.snapshot()) == encode_state(copy), "copy: inactive stages unchanged");
        } else {
            check(result.ok, "copy: active recovery succeeds");
            const auto recovered = restored.snapshot();
            check(recovered.messages.size() == 2 && recovered.messages[0] == live.messages[0] &&
                  recovered.messages[1].id == second.message_id &&
                  recovered.messages[1].attempt == live.messages[1].attempt &&
                  recovered.messages[1].stage == MessageStage::Unknown,
                  "copy: preserve acceptance and mark only uncertain non-authoritative attempt unknown");
            check(restored.dispatch_session(to).attempted_messages == 0 && replacement.delivered.empty(),
                  "copy: neither message automatically replayed");
        }
    }
}

void test_concurrent_queued_fifo() {
    MemoryStoreBackend store;
    ManualClock clock; // intentionally identical timestamps for all three messages
    BuiltinSecretScanner scanner;
    TestWakeSink sink;
    BusEngine bus(store, clock, scanner, sink);
    check(bus.init_home("0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a4").ok, "FIFO init");
    check(bus.add_ai("emma").ok && bus.add_ai("rowan").ok, "FIFO roster");
    std::uint64_t from = 0, to = 0;
    check(bus.open_session("emma", from).ok && bus.open_session("rowan", to).ok, "FIFO sessions");
    const auto send = [&](const char* body) {
        return bus.send(SendRequest{from, {}, "rowan." + std::to_string(to), "fifo", body, {}, {}});
    };
    check(send("first").status.ok, "FIFO first queued");
    sink.next_kind = WakeDeliveryOutcome::Kind::DispatchedPendingConfirm;
    check(bus.dispatch_session(to).attempted_messages == 1, "FIFO first awaiting confirmation");
    if (sink.delivered.empty()) return;
    const auto attempt = sink.delivered.front().expected_attempt;

    SendReceipt left, right;
    std::thread sender([&] { left = send("left"); });
    right = send("right");
    sender.join();
    check(left.status.ok && right.status.ok && left.seq != right.seq, "FIFO distinct receipts");
    if (left.seq > right.seq) std::swap(left, right);
    sink.next_kind = WakeDeliveryOutcome::Kind::AcceptedInTurn;
    check(bus.dispatch_session(to).attempted_messages == 0 && sink.delivered.size() == 1,
          "FIFO newer batch waits behind pending delivery");
    check(bus.confirm_vendor_turn(to, attempt, "vt-first").ok, "FIFO first confirmed");
    check(bus.dispatch_session(to).delivered_messages == 2, "FIFO next batch released");
    const std::vector<std::string> expected{left.message_id, right.message_id};
    check(sink.delivered.size() == 2 && sink.delivered.back().message_ids == expected,
          "FIFO same timestamp ordered by committed sequence");
}

// Negative control for "FIFO newer batch waits behind pending delivery" (AppBus.tla Mode "dispatchbehind"): with
// the guard off, the same steps take a second batch while the first is unconfirmed, so the FIFO check above is not
// vacuous.
void test_fifo_dispatch_behind_fault() {
    std::printf("-- fifo_dispatch_behind_fault\n");
    MemoryStoreBackend store;
    ManualClock clock;
    BuiltinSecretScanner scanner;
    TestWakeSink sink;
    BusEngine bus(store, clock, scanner, sink);
    bus.set_fault_for_test(BusFault::DispatchBehind);
    check(bus.init_home("0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a4").ok, "FIFO fault init");
    check(bus.add_ai("emma").ok && bus.add_ai("rowan").ok, "FIFO fault roster");
    std::uint64_t from = 0, to = 0;
    check(bus.open_session("emma", from).ok && bus.open_session("rowan", to).ok, "FIFO fault sessions");
    const auto send = [&](const char* body) {
        return bus.send(SendRequest{from, {}, "rowan." + std::to_string(to), "fifo", body, {}, {}});
    };
    check(send("first").status.ok, "FIFO fault first queued");
    sink.next_kind = WakeDeliveryOutcome::Kind::DispatchedPendingConfirm;
    check(bus.dispatch_session(to).attempted_messages == 1, "FIFO fault first awaiting confirmation");
    check(send("second").status.ok, "FIFO fault second queued");
    check(bus.dispatch_session(to).attempted_messages == 1 && sink.delivered.size() == 2,
          "fault witness: without the guard, a second batch is taken behind the unconfirmed one");
}

// A message set aside while taken and unconfirmed comes back pending: it stays set aside while its session holds an
// unconfirmed batch, and rejoins at a load after that batch is confirmed (AppBus Revive, OneUnconfirmedBatch; Mode
// "revivebehind" is the model's reversed witness). The hazard: a rollback build sets aside a taken batch and
// dispatches new mail, and the newer build then revives the old batch beside the new one.
void test_revive_waits_behind_unconfirmed() {
    std::printf("-- revive_waits_behind_unconfirmed\n");
    MemoryStoreBackend store;
    ManualClock clock(1'796'000'000'000ull);
    BuiltinSecretScanner scanner;
    TestWakeSink sink;
    BusOptions lax_opts;
    lax_opts.strict_quarantine = false;
    BusEngine bus(store, clock, scanner, sink, lax_opts);
    check(bus.init_home("0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a4").ok, "revive wait: init home");
    check(bus.add_ai("emma").ok && bus.add_ai("rowan").ok, "revive wait: roster");
    std::uint64_t from = 0, to = 0;
    check(bus.open_session("emma", from).ok && bus.open_session("rowan", to).ok, "revive wait: sessions");
    check(bus.send(SendRequest{from, {}, "rowan." + std::to_string(to), "fifo", "new mail", {}, {}}).status.ok,
          "revive wait: new mail queued");
    sink.next_kind = WakeDeliveryOutcome::Kind::DispatchedPendingConfirm;
    check(bus.dispatch_session(to).attempted_messages == 1 && !sink.delivered.empty(),
          "revive wait: new mail taken, awaiting confirmation");
    if (sink.delivered.empty()) return;
    const std::uint64_t attempt = sink.delivered.front().expected_attempt;

    // The old batch's record, set aside while it was taken and unconfirmed, readable again by this build.
    BusMessage old;
    old.seq = 50;
    old.id = "old-batch";
    old.from_ai = "emma";
    old.to_ai = "rowan";
    old.subject = "old";
    old.body = "taken before the rollback";
    old.to_session = to;
    old.origin_session = to;
    old.stage = MessageStage::TakenPending;
    old.attempt = attempt + 100;
    plant_record(store, "quarantine", "msg/old-batch", encode_message(old));
    const auto has = [](const BusState& st, const char* id) {
        return std::any_of(st.messages.begin(), st.messages.end(), [&](const BusMessage& m) { return m.id == id; });
    };
    {
        BusEngine reload(store, clock, scanner, sink, lax_opts);
        const BusState st = reload.snapshot();
        check(!has(st, "old-batch") && st.quarantined.size() == 1 && st.quarantined.front().key == "old-batch",
              "revive wait: the old taken batch stays set aside behind the session's unconfirmed batch");
    }
    check(bus.confirm_vendor_turn(to, attempt, "vt-new").ok, "revive wait: new mail confirmed");
    {
        BusEngine reload(store, clock, scanner, sink, lax_opts);
        const BusState st = reload.snapshot();
        check(has(st, "old-batch") && st.quarantined.empty(),
              "revive wait: once the session's batch is confirmed, the old batch rejoins");
    }
}

void test_reconcile_and_wake_failures() {
    std::printf("-- reconcile_and_wake_failures\n");
    MemoryStoreBackend store;
    ManualClock clock;
    BuiltinSecretScanner scanner;
    TestWakeSink sink;
    BusEngine bus(store, clock, scanner, sink);
    check(bus.init_home("0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a4").ok, "init_home");
    check(bus.add_ai("emma").ok, "add emma");
    check(bus.add_ai("rowan").ok, "add rowan");
    std::uint64_t e1 = 0, r1 = 0, r2 = 0, auth_s = 0, unauth_s = 0;
    check(bus.open_session("emma", e1).ok, "open e1");
    check(bus.open_session("rowan", r1, "one", "local", true).ok, "open r1");
    auth_s = r1;
    check(bus.open_session("rowan", r2, "two", "local", false).ok, "open r2");
    unauth_s = r2;

    // WakeFailed preserves message and retries cleanly
    const SendReceipt m1 = bus.send(SendRequest{e1, {}, "rowan." + std::to_string(r1), "retry", "will fail first", {}, {}});
    sink.next_kind = WakeDeliveryOutcome::Kind::FailedStart;
    const DispatchReport rep1 = bus.dispatch_session(auth_s);
    check(rep1.wake_failed_messages == 1 &&
          bus.delivery_status("emma", m1.message_id).rfind("QUEUED ", 0) == 0 &&
          bus.delivery_status("emma", m1.message_id).find(" WAKE FAILED ") != std::string::npos &&
          bus.delivery_status("emma", m1.message_id).find("mock driver launch failed") != std::string::npos,
          "wake_failed preserved with detail");

    sink.next_kind = WakeDeliveryOutcome::Kind::DispatchedPendingConfirm;
    check(bus.dispatch_session(auth_s).attempted_messages == 1, "wake_failed message retried into TakenPending");
    check(bus.delivery_status("emma", m1.message_id).find("awaiting confirmation") != std::string::npos,
          "TakenPending reports awaiting confirmation");

    // Capable archive + Reconcile Negative moves message to continuing session (r2)!
    sink.probe_result = WakeSink::ReconcileProbe::ConfirmedNotAccepted;
    check(bus.archive_session(auth_s).ok, "archive r1 runs reconcile first");
    const auto r2_msgs = bus.messages_for_session(unauth_s);
    check(r2_msgs.size() == 1 && r2_msgs[0].id == m1.message_id && r2_msgs[0].stage == MessageStage::Queued,
          "reconciled-negative after archive moved message to continuing r2");

    // Non-authoritative session exit transitions TakenPending -> Unknown and emits one-time warning!
    sink.next_kind = WakeDeliveryOutcome::Kind::DispatchedPendingConfirm;
    check(bus.dispatch_session(unauth_s).status.ok, "dispatch unauth_s pending");
    check(bus.on_driver_exit(unauth_s).ok, "on_driver_exit unauth_s");
    check(bus.delivery_status("emma", m1.message_id).rfind("UNKNOWN:", 0) == 0,
          "non-authoritative driver exit marks TakenPending as Unknown (never retried)");

    // A self-wake can wait for a model change. Attaching a peer's body to it would
    // turn it into peer mail, so that a stop kept it and cold recovery lost it.
    const auto own = bus.schedule(ScheduleRequest{unauth_s, {}, "rowan", "own", "wake alone", "", "1m", "", ""});
    check(own.status.ok, "schedule a self-wake with an unknown peer notice pending");
    clock.advance(60'000);
    check(bus.tick() == 1, "self-wake becomes due");
    sink.next_kind = WakeDeliveryOutcome::Kind::AcceptedInTurn;
    check(bus.dispatch_session(unauth_s).delivered_messages == 1 &&
          sink.delivered.back().includes_self_wake && !sink.delivered.back().peer_mail &&
          !sink.delivered.back().includes_unknown_peer &&
          sink.delivered.back().prompt.find(m1.message_id) == std::string::npos,
          "a self-wake cannot take the outstanding peer notice");

    // The next ordinary dispatch on unauth_s still includes the one-time Unknown explanation.
    const SendReceipt m2 = bus.send(SendRequest{e1, {}, "rowan", "next", "after unknown", {}, {}});
    bus.on_driver_state(unauth_s, DriverSessionState{true, true, 0, clock.now_ms(), false, true});
    sink.next_kind = WakeDeliveryOutcome::Kind::BusyRetryLater;
    const auto busy = bus.dispatch_session(unauth_s);
    check(busy.status.ok && busy.attempted_messages == 1 && busy.delivered_messages == 0 &&
          !sink.delivered.empty() && sink.delivered.back().is_turn_open_steer,
          "busy open-turn steer is attempted but not delivered");
    const auto queued = bus.messages_for_session(unauth_s);
    const auto retry = std::find_if(queued.begin(), queued.end(), [&](const auto& m) { return m.id == m2.message_id; });
    check(retry != queued.end() && retry->stage == MessageStage::Queued && retry->attempt == 0 &&
          retry->given_at_ms == 0, "busy steer retains its message and releases the attempt");
    bus.on_driver_state(unauth_s, DriverSessionState{true, false, 0, clock.now_ms(), false, false});
    sink.next_kind = WakeDeliveryOutcome::Kind::AcceptedInTurn;
    check(bus.dispatch_session(unauth_s).delivered_messages == 1, "retry delivers only the new message");
    check(sink.delivered.back().message_ids == std::vector<std::string>{m2.message_id} &&
          !sink.delivered.back().is_turn_open_steer, "idle retry preserves identity without replaying unknown mail");
    check(sink.delivered.back().prompt.find("unknown status and may have been accepted") != std::string::npos,
          "one-time unknown notice surfaced on next turn");
    check(bus.dispatch_session(unauth_s).attempted_messages == 0, "idle dispatch cannot repeat accepted mail");
}

void test_scheduled_list_by_due_time() {
    BusState state;
    ScheduledWake later;
    later.id = "nw-1";
    later.author_ai = later.target_ai = "emma";
    later.author_session = 9;
    later.due_at_ms = 1'796'003'600'000ull;
    later.every_ms = 600'000;
    later.key = "review";
    later.subject = "check";
    state.wakes.push_back(later);
    ScheduledWake first;
    first.id = "nw-2";
    first.author_ai = "emma";
    first.target_ai = "rowan";
    first.due_at_ms = later.due_at_ms - 60'000;
    first.subject = std::string(96, 'a') + "\xc3\xa9" + "more";
    state.wakes.push_back(first);
    ScheduledWake tie = first;
    tie.id = "nw-3";
    tie.subject = "same deadline";
    state.wakes.push_back(tie);

    const auto mine = format_scheduled_list(state, "emma", 8);
    check(mine.rfind("Pending 3\nnw-2  ", 0) == 0 &&
          mine.find("\nnw-3  ") < mine.find("\nnw-1  ") && mine.find("\nnw-1  ") != std::string::npos,
          "scheduled list shows earliest first, preserving equal deadlines");
    check(mine.find("  to yourself  every 10m  key review  set in another session  check") != std::string::npos,
          "repeating timer keeps cadence, key and session warning");
    check(mine.find("  to rowan  " + std::string(96, 'a') + "\xc3\xa9...\n") != std::string::npos,
          "one-shot preview ends at a character boundary");
    const auto theirs = format_scheduled_list(state, "rowan");
    check(theirs.rfind("Pending 2\n", 0) == 0 && theirs.find("  from emma  ") != std::string::npos &&
          theirs.find("every ") == std::string::npos && theirs.find("nw-1") == std::string::npos,
          "recipient sees only their one-shots without repeat metadata");
    check(format_scheduled_list(state, "other") == "No timed messages pending.", "empty scheduled list");
}

void test_wake_schedule_bounds() {
    WakeScheduleSpec spec;
    constexpr std::uint64_t now = 1'704'067'200'000ull; // 2024-01-01T00:00:00Z
    check(!parse_wake_schedule("", "", "4m59s", "tick", now, spec).ok, "repeat below 5m refused");
    check(parse_wake_schedule("", "", "5m", "tick", now, spec).ok &&
          spec.due_at_ms == now + 300'000 && spec.every_ms == 300'000, "5m repeat inclusive");
    check(parse_wake_schedule("", "1s", "30d", "tick", now, spec).ok &&
          spec.due_at_ms == now + 1'000 && spec.every_ms == 2'592'000'000ull,
          "30d repeat inclusive with independently chosen first wake");
    check(!parse_wake_schedule("", "", "30d1s", "tick", now, spec).ok, "repeat above 30d refused");
    check(parse_wake_schedule("2024-01-31T00:00Z", "", "", "", now, spec).ok &&
          spec.due_at_ms == now + 2'592'000'000ull, "UTC wake at 30 days accepted");
    check(!parse_wake_schedule("2024-01-31T00:00:01Z", "", "", "", now, spec).ok,
          "UTC wake one second beyond 30 days refused");
    check(parse_utc("2024-02-29T00:00Z").has_value() && !parse_utc("2100-02-29T00:00Z"),
          "Gregorian leap year rule");
    check(!parse_duration("18446744073709551s1s"), "compound millisecond overflow refused");
    constexpr auto last = std::numeric_limits<std::uint64_t>::max();
    check(parse_wake_schedule("", "1s", "", "", last - 1000, spec).ok && spec.due_at_ms == last,
          "representable delay accepted even when the 30-day upper bound would overflow");
    check(!parse_wake_schedule("", "", "5m", "tick", last - 299'999, spec).ok,
          "first recurring wake must never wrap into the past");
}

void test_one_shot_restart() {
    for (const bool legacy : {false, true}) {
        MemoryStoreBackend store;
        store.set_legacy_mode(legacy);
        ManualClock clock(1'796'000'000'000ull);
        BuiltinSecretScanner scanner;
        TestWakeSink sink;
        std::uint64_t sid = 0;
        std::string occurrence;
        {
            BusEngine bus(store, clock, scanner, sink);
            check(bus.init_home("0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a4").ok, "timer: init");
            check(bus.add_ai("emma").ok, "timer: add AI");
            check(bus.open_session("emma", sid, {}, "local", true).ok, "timer: open");
            const auto wake = bus.schedule(ScheduleRequest{sid, "emma", "emma", "reminder", "once", "", "5m", "", ""});
            check(wake.status.ok, "timer: schedule one-shot");
            occurrence = wake.id + "@" + std::to_string(wake.due_at_ms);
        }
        clock.advance(6 * 60'000);
        {
            BusEngine bus(store, clock, scanner, sink);
            check(bus.simulate_restart_recovery().ok, "timer: resume past deadline");
            check(bus.snapshot().wakes.size() == 1, "timer: pending across restart");
            store.inject_conflict_once();
            check(bus.tick() == 1, "timer: count only the committed firing after CAS retry");
            const auto state = bus.snapshot();
            check(state.wakes.size() == 1 && state.fired_occurrences.count(occurrence) == 1,
                  "timer: schedule remains cancellable until delivery and occurrence is recorded");
            check(state.messages.size() == 1 && state.messages.front().id == occurrence &&
                  state.messages.front().from_timer, "timer: occurrence queued exactly once");
        }
        {
            BusEngine bus(store, clock, scanner, sink);
            check(bus.simulate_restart_recovery().ok, "timer: reopen before dispatch");
            check(bus.tick() == 0, "timer: no duplicate after enqueue");
            check(bus.dispatch_session(sid).delivered_messages == 1, "timer: deliver queued occurrence");
        }
        {
            BusEngine bus(store, clock, scanner, sink);
            check(bus.simulate_restart_recovery().ok, "timer: reopen after dispatch");
            check(bus.tick() == 0 && bus.dispatch_session(sid).attempted_messages == 0,
                  "timer: delivered one-shot stays consumed");
            check(sink.delivered.size() == 1 && sink.delivered.front().message_ids == std::vector<std::string>{occurrence},
                  "timer: sink saw exactly one stable occurrence");
        }
    }
}

void test_lone_overdue_wake() {
    auto check_wake = [](std::uint64_t delay, bool repeating, bool tick_late, bool expect_overdue) {
        MemoryStoreBackend store;
        ManualClock clock(1'796'000'000'997ull);
        BuiltinSecretScanner scanner;
        TestWakeSink sink;
        BusEngine bus(store, clock, scanner, sink);
        check(bus.init_home("0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a4").ok, "init overdue home");
        check(bus.add_ai("emma").ok, "add overdue author");
        std::uint64_t sid = 0;
        check(bus.open_session("emma", sid, {}, "local", true).ok, "open overdue session");
        const auto posted = clock.now_ms();
        const auto rc = bus.schedule(ScheduleRequest{sid, "emma", "emma", "subject", "original body", "", "5m",
                                                     repeating ? "5m" : "", repeating ? "repeat" : ""});
        check(rc.status.ok, "schedule timed note");
        clock.advance(300'000 + (tick_late ? delay : 0));
        check(bus.tick() == 1, "fire once");
        if (!tick_late) clock.advance(delay);
        check(bus.dispatch_session(sid).attempted_messages == 1, "dispatch lone wake");
        check(sink.delivered.size() == 1, "one driver invocation");
        if (sink.delivered.size() != 1) return;
        const auto& prompt = sink.delivered.front().prompt;
        check((prompt.find("OVERDUE:") != std::string::npos) == expect_overdue, "overdue threshold and cadence");
        if (expect_overdue) {
            check(prompt.find("OVERDUE: due " + utc_time(rc.due_at_ms) + " (1m ago; set " + utc_time(posted) + ")") !=
                      std::string::npos,
                  "exact due time, lateness in minutes, and set time (#1316)");
            check(prompt.find("A timed message came due while you were away or busy") != std::string::npos &&
                      prompt.find("[1 of 1]") == std::string::npos,
                  "lone overdue wake carries the singular head, no batch numbering");
        }
        check(prompt.find(std::string(repeating ? "set " : "posted ") + utc_time(posted)) != std::string::npos &&
              prompt.find("original body") != std::string::npos, "preserve timestamp and original envelope");
    };
    check_wake(59'999, false, false, false);
    check_wake(60'000, false, true, true);
    check_wake(119'999, false, false, true);
    check_wake(120'000, true, true, false);
    {
        // 90m30s late reads "1h30m ago": seconds are cut, never rounded up (#1316).
        MemoryStoreBackend store;
        ManualClock clock(1'796'000'000'997ull);
        BuiltinSecretScanner scanner;
        TestWakeSink sink;
        BusEngine bus(store, clock, scanner, sink);
        check(bus.init_home("0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a4").ok, "overdue 90m: init");
        check(bus.add_ai("emma").ok, "overdue 90m: ai");
        std::uint64_t sid = 0;
        check(bus.open_session("emma", sid, {}, "local", true).ok, "overdue 90m: session");
        const auto rc = bus.schedule(ScheduleRequest{sid, "emma", "emma", "s", "b", "", "5m", "", ""});
        check(rc.status.ok, "overdue 90m: schedule");
        clock.advance(300'000);
        check(bus.tick() == 1, "overdue 90m: fire");
        clock.advance(5'430'000);
        check(bus.dispatch_session(sid).attempted_messages == 1, "overdue 90m: dispatch");
        check(sink.delivered.size() == 1 &&
                  sink.delivered.front().prompt.find("(1h30m ago; set ") != std::string::npos,
              "overdue 90m30s: lateness cut to minutes");
    }
}

void test_timer_notice_waits_for_idle() {
    MemoryStoreBackend store;
    ManualClock clock(1'796'000'000'000ull);
    BuiltinSecretScanner scanner;
    TestWakeSink sink;
    BusEngine bus(store, clock, scanner, sink);
    check(bus.init_home("0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a4").ok, "wake notice home");
    check(bus.add_ai("emma").ok && bus.add_ai("rowan").ok, "wake notice participants");
    std::uint64_t src = 0, dst = 0;
    check(bus.open_session("emma", src).ok && bus.open_session("rowan", dst).ok, "wake notice sessions");
    const ScheduleRequest timer{src, "emma", "rowan", "timer", "delayed payload", "", "1m", "", ""};
    check(bus.schedule(timer).status.ok, "wake notice scheduled");
    bus.on_driver_state(dst, DriverSessionState{true, true, 0, clock.now_ms(), false, true});
    clock.advance(60'000);
    (void)bus.tick();
    check(bus.dispatch_session(dst).attempted_messages == 0 && sink.delivered.empty(),
          "a due wake never steers an open turn even on duty");
    bus.on_driver_state(dst, DriverSessionState{true, false, 0, clock.now_ms(), false, false});
    sink.next_kind = WakeDeliveryOutcome::Kind::DispatchedPendingConfirm;
    check(bus.dispatch_session(dst).attempted_messages == 1, "idle wake awaits confirmation");
    check(bus.on_driver_exit(dst).ok, "lost confirmation makes timer acceptance uncertain");

    sink.next_kind = WakeDeliveryOutcome::Kind::AcceptedInTurn;
    bus.on_driver_state(dst, DriverSessionState{true, true, 0, clock.now_ms(), false, true});
    check(bus.send(SendRequest{src, {}, "rowan", "ordinary", "steer", {}, {}}).status.ok, "queue steer");
    check(bus.dispatch_session(dst).delivered_messages == 1, "ordinary mail can steer");
    check(!sink.delivered.empty() && sink.delivered.back().is_turn_open_steer &&
          sink.delivered.back().prompt.find("delayed payload") == std::string::npos,
          "an uncertain wake must not leak into the ordinary steer");
    bus.on_driver_state(dst, DriverSessionState{true, false, 0, clock.now_ms(), false, false});
    check(bus.send(SendRequest{src, {}, "rowan", "ordinary", "next", {}, {}}).status.ok, "queue next turn");
    check(bus.dispatch_session(dst).delivered_messages == 1, "new turn takes ordinary mail alone");
    check(!sink.delivered.empty() && !sink.delivered.back().is_turn_open_steer &&
          sink.delivered.back().prompt.find("delayed payload") != std::string::npos &&
          sink.delivered.back().message_ids.size() == 1,
          "idle turn receives the deferred warning without retrying the timer");
}

void test_scheduled_and_repeating() {
    std::printf("-- scheduled_and_repeating\n");
    // A keyed reload must preserve the same deadline tie-break as the legacy blob.
    for (const bool legacy : {false, true}) {
        MemoryStoreBackend timings;
        timings.set_legacy_mode(legacy);
        ManualClock fixed(1'796'000'000'000ull);
        BuiltinSecretScanner filters;
        TestWakeSink observer;
        BusEngine author(timings, fixed, filters, observer);
        check(author.init_home("0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a4").ok, "timer order: home");
        check(author.add_ai("emma").ok, "timer order: AI");
        std::uint64_t sid = 0;
        check(author.open_session("emma", sid, {}, "local", true).ok, "timer order: session");
        std::vector<std::string> expected;
        for (int i = 1; i <= 12; ++i) {
            const auto set = author.schedule(ScheduleRequest{sid, "emma", "emma", "timer", std::to_string(i),
                                                             "", "1m", "", ""});
            check(set.status.ok, "timer order: scheduled");
            expected.push_back(set.id + "@" + std::to_string(set.due_at_ms));
        }
        BusEngine reopened(timings, fixed, filters, observer);
        fixed.advance(60'000);
        check(reopened.tick() == expected.size(), "timer order: all due");
        std::vector<std::string> actual;
        for (const auto& m : reopened.messages_for_session(sid)) {
            if (m.from_timer) actual.push_back(m.id);
        }
        check(actual == expected, "same millisecond timers fire in posting order across the 9/10 boundary");
    }
    MemoryStoreBackend store;
    ManualClock clock(1'796'000'000'000ull);
    BuiltinSecretScanner scanner;
    TestWakeSink sink;
    BusEngine bus(store, clock, scanner, sink);
    check(bus.init_home("0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a4").ok, "init_home");
    check(bus.add_ai("emma").ok, "add emma");
    check(bus.add_ai("rowan").ok, "add rowan");
    std::uint64_t e1 = 0, r1 = 0, r2 = 0;
    check(bus.open_session("emma", e1, {}, "local", true).ok, "open e1");
    check(bus.open_session("rowan", r1, "first", "local", true).ok, "open r1");
    check(bus.open_session("rowan", r2, "second", "local", true).ok, "open r2");

    // Parameter validation
    check(!bus.schedule(ScheduleRequest{e1, "emma", "emma", "s", "b", "", "1m", "2m", "k"}).status.ok,
          "every < 5m refused");
    check(!bus.schedule(ScheduleRequest{e1, "emma", "emma", "s", "b", "", "", "10m", ""}).status.ok,
          "every without key refused");
    check(!bus.schedule(ScheduleRequest{e1, "emma", "emma", "s", "b", "2020-01-01T00:00:00Z", "", "", ""}).status.ok,
          "past UTC time refused");

    // Self-wakes are scoped to their return tab. Peer wakes share the author's key across tabs.
    const auto first = bus.schedule(ScheduleRequest{r1, "rowan", "rowan", "first", "a", "", "1m", "", "watch"});
    const auto second = bus.schedule(ScheduleRequest{r2, "rowan", "rowan", "second", "b", "", "1m", "", "watch"});
    const auto newer = bus.schedule(ScheduleRequest{r2, "rowan", "rowan", "newer", "c", "", "1m", "", "watch"});
    const auto peer = bus.schedule(ScheduleRequest{r1, "rowan", "emma", "peer", "d", "", "1m", "", "watch"});
    const auto update = bus.schedule(ScheduleRequest{r2, "rowan", "emma", "update", "e", "", "1m", "", "watch"});
    const auto other = bus.schedule(ScheduleRequest{e1, "emma", "rowan", "other", "f", "", "1m", "", "watch"});
    check(first.status.ok && second.status.ok && second.replaced_id.empty(), "two self timers coexist across tabs");
    check(newer.status.ok && newer.replaced_id == second.id, "replacement changes only the second tab");
    check(peer.status.ok && peer.replaced_id.empty() && update.status.ok && update.replaced_id == peer.id,
          "peer timer key belongs to author across tabs");
    check(other.status.ok && other.replaced_id.empty() && bus.snapshot().wakes.size() == 4,
          "another author has an independent key");
    check(bus.cancel_wake("emma", other.id).ok && bus.cancel_wake("rowan", update.id).ok,
          "clean up peer timers");
    clock.advance(60'000);
    check(bus.tick() == 2, "only two self timers fire");
    const auto first_tab = bus.messages_for_session(r1);
    const auto second_tab = bus.messages_for_session(r2);
    check(first_tab.size() == 1 && first_tab.front().subject == "first", "first tab receives original self wake");
    check(second_tab.size() == 1 && second_tab.front().subject == "newer", "second tab receives replacement");

    check(bus.dispatch_session(r1).delivered_messages == 1, "deliver the first tab wake");
    check(bus.dispatch_session(r2).delivered_messages == 1, "deliver the second tab wake");
    check(bus.tick() == 0, "remove delivered one-shot schedules");

    // Key replacement rather than stacking
    const ScheduleReceipt k1 = bus.schedule(ScheduleRequest{e1, "emma", "emma", "v1", "one", "", "10m", "10m", "ci-watch"});
    const ScheduleReceipt k2 = bus.schedule(ScheduleRequest{e1, "emma", "emma", "v2", "two", "", "10m", "10m", "ci-watch"});
    check(k1.status.ok && k2.status.ok && k2.replaced_id == k1.id && bus.snapshot().wakes.size() == 1,
          "same (sender, key) replaces existing timer instead of stacking");

    // Collapse missed cadence ticks while busy/down into ONE single delivery!
    clock.advance(45ull * 60'000); // 45m forward (4.5 intervals of 10m!)
    check(bus.tick() == 1, "missed cadence ticks collapse into single delivery");
    check(bus.tick() == 0, "immediate second tick does not double fire");
    const auto wakes = bus.snapshot().wakes;
    check(wakes.size() == 1 && wakes[0].due_at_ms == k2.due_at_ms + 40ull * 60'000,
          "missed intervals preserve the original 10-minute cadence");

    // Bare target resolves at fire time vs fixed short address resolved at set time
    const ScheduleReceipt bare = bus.schedule(ScheduleRequest{e1, "emma", "rowan", "bare", "fire time", "", "5m", "", ""});
    check(bare.status.ok, "bare wake scheduled");
    check(bus.archive_session(r1).ok, "archive r1"); // rowan continuing switches to r2!
    clock.advance(5ull * 60'000);
    // The first repeat is still pending (auto_dispatch is off). Only the
    // independent one-shot should fire at this original cadence boundary.
    check(bus.tick() == 1, "bare wake fired without stacking a second undelivered repeat");
    clock.advance(10ull * 60'000);
    check(bus.tick() == 0, "another busy interval leaves one outstanding wake");
    const auto pending = bus.snapshot();
    check(pending.wakes.size() == 2 && pending.wakes.front().due_at_ms == k2.due_at_ms + 60ull * 60'000,
          "coalescing a pending timer keeps its first-due phase");
    std::size_t repeats = 0;
    for (const auto& m : pending.messages) {
        if (m.from_timer && m.subject == "v2") ++repeats;
    }
    check(repeats == 1, "one pending repeat across multiple scheduler ticks");
    bool hit_r2 = false;
    for (const auto& m : bus.messages_for_session(r2)) {
        if (m.subject == "bare") hit_r2 = true;
    }
    check(hit_r2, "bare target resolved at fire time to current continuing r2");

    // A later holder of the same short name must not inherit a named timer.
    std::uint64_t original = 0, replacement = 0;
    check(bus.open_session("rowan", original, "pinned", "local", true).ok, "open named timer target");
    const auto pinned = bus.schedule(ScheduleRequest{e1, "emma", "rowan-pinned", "named", "fixed", "", "1m", "", ""});
    check(pinned.status.ok, "schedule named peer timer");
    check(bus.archive_session(original).ok, "archive named target before delivery");
    check(bus.open_session("rowan", replacement, "pinned", "local", true).ok, "reuse archived short name");
    clock.advance(60'000);
    check(bus.tick() == 1, "only the named occurrence fires");
    check(bus.messages_for_session(replacement).empty(), "replacement tab does not inherit timer");
    bool moved = false, notified = false;
    for (const auto& m : bus.messages_for_session(r2)) {
        if (m.subject == "named" && m.from_timer && m.moved_to == r2 &&
            m.moved_at_ms == clock.now_ms()) moved = true;
    }
    for (const auto& m : bus.messages_for_session(e1)) {
        if (m.from_ai == "nexus" && m.body.find(pinned.id) != std::string::npos &&
            m.body.find(session_identity(bus.snapshot(), original)) != std::string::npos &&
            m.body.find(session_identity(bus.snapshot(), r2)) != std::string::npos) notified = true;
    }
    check(moved, "named timer records archive forwarding to continuing tab");
    check(notified, "timer author receives original and destination identities");

    // Self one-shot wake updates waitingUntil while repeating timer does not; cancel works
    const ScheduleReceipt self_wake = bus.schedule(ScheduleRequest{e1, "emma", "emma", "ping", "self wake", "", "20m", "", ""});
    check(self_wake.status.ok && bus.who().find("waiting until") != std::string::npos, "one-shot self wake lights waiting");
    check(bus.cancel_wake("rowan", self_wake.id).code == "forbidden", "third party cancel refused");
    check(bus.cancel_wake("emma", self_wake.id).ok, "author cancel succeeds");
    check(bus.cancel_wake("emma", self_wake.id).code == "not_found", "second cancel finds no pending wake");
    check(bus.who().find("waiting until") == std::string::npos, "cancel clears self-wake waiting state");

    check(bus.dispatch_session(r2).delivered_messages == 2, "deliver pending peer one-shots");
    check(bus.dispatch_session(e1).delivered_messages >= 1, "deliver the current repeat before cancellation");
    const auto prior = bus.messages_for_session(e1).size();
    check(bus.cancel_wake("emma", k2.id).ok, "cancel repeating timer after it fired");
    check(prior > 0 && bus.messages_for_session(e1).size() == prior, "cancel preserves earlier occurrences");
    clock.advance(30ull * 60'000);
    check(bus.tick() == 0 && bus.snapshot().wakes.empty(), "cancelled timers do not fire");

    const auto once = bus.schedule(ScheduleRequest{e1, "emma", "rowan", "once", "body", "", "5m", "", ""});
    check(once.status.ok, "one-shot scheduled");
    clock.advance(5ull * 60'000);
    store.inject_conflict_once();
    check(bus.tick() == 1, "store retry counts the committed one-shot only once");
    check(bus.cancel_wake("emma", once.id).ok, "fired one-shot remains cancellable until delivery");
    check(bus.dispatch_session(r2).delivered_messages == 0, "cancelled occurrence never reaches recipient");
    check(bus.cancel_wake("rowan", once.id).code == "not_found", "cancelled one-shot cannot be cancelled twice");
    const auto later = bus.schedule(ScheduleRequest{e1, "emma", "rowan", "later", "body", "", "5m", "", ""});
    check(later.status.ok && bus.cancel_wake("rowan", later.id).ok, "recipient cancels pending timer");
    clock.advance(5ull * 60'000);
    check(bus.tick() == 0, "recipient cancellation prevents delivery");
}

void test_newest_open_notes() {
    for (const bool legacy : {false, true}) {
        MemoryStoreBackend store;
        store.set_legacy_mode(legacy);
        ManualClock clock; // Notes 9 and 10 have the same timestamp.
        BuiltinSecretScanner scanner;
        TestWakeSink sink;
        BusEngine bus(store, clock, scanner, sink);
        check(bus.init_home("0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a4").ok, "board order: init");
        check(bus.add_ai("emma").ok && bus.add_ai("rowan").ok, "board order: add AIs");
        for (int i = 1; i <= 20; ++i) {
            check(bus.board_post({"emma", {}, "shared-" + std::to_string(i) + ".", {}}).status.ok, "shared post");
        }
        check(bus.board_post({"rowan", "emma", "new direct", {}}).status.ok, "direct post");
        check(bus.board_post({"emma", "emma", "new private", {}}).status.ok, "private post");
        check(bus.board_post({"emma", "rowan", "new outgoing", {}}).status.ok, "outgoing post");
        const auto claimed = bus.board_post({"emma", {}, "claimed", {}});
        check(claimed.status.ok && bus.board_take("rowan", claimed.id).status.ok, "take shared note");
        check(bus.board_post({"rowan", "rowan", "invisible", {}}).status.ok, "other private");
        const auto open = bus.board("emma");
        check(open.find("new direct") != std::string::npos && open.find("new private") != std::string::npos &&
              open.find("new outgoing") != std::string::npos, "newest notes selected across sections");
        check(open.find("shared-4.") != std::string::npos && open.find("shared-3.") == std::string::npos &&
              open.find("3 more open notes") != std::string::npos, "single twenty-note limit");
        check(open.find("claimed") == std::string::npos && open.find("invisible") == std::string::npos,
              "taken and invisible notes excluded");
        const auto all = bus.board("emma", true);
        check(all.find("shared-1.") != std::string::npos && all.find("claimed") != std::string::npos &&
              all.find("[taken by rowan at ") != std::string::npos && all.find("invisible") == std::string::npos,
              "board all includes taken notes with metadata and filters by viewer");
        check(all.find("shared-10.") < all.find("shared-9.") && all.find("shared-9.") != std::string::npos,
              "equal-time notes in newest-first posting order");
    }
}

void test_board_cas_and_concurrency(bool legacy) {
    std::printf("-- board_cas_and_concurrency\n");
    MemoryStoreBackend store;
    store.set_legacy_mode(legacy);
    ManualClock clock;
    BuiltinSecretScanner scanner;
    TestWakeSink sink;
    BusEngine bus(store, clock, scanner, sink);
    check(bus.init_home("0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a4").ok, "init_home");
    check(bus.add_ai("emma").ok, "add emma");
    check(bus.add_ai("rowan").ok, "add rowan");
    check(bus.add_ai("stella").ok, "add stella");

    // Shared, ForYou, Private visibility
    const BoardPostReceipt sh = bus.board_post(BoardPostRequest{"emma", {}, "shared task", {NoteAttachment{"patch.diff", "cid-1", 1024, "abcd"}}});
    const BoardPostReceipt fy = bus.board_post(BoardPostRequest{"emma", "rowan", "for rowan only", {}});
    const BoardPostReceipt pr = bus.board_post(BoardPostRequest{"emma", "emma", "emma private", {}});
    check(sh.status.ok && fy.status.ok && pr.status.ok, "shared, directed, private notes posted");

    // Attachments validation
    check(!bus.board_post(BoardPostRequest{"emma", {}, "bad path", {NoteAttachment{"../etc/passwd", "x", 10, "a"}}}).status.ok,
          "attachment traversal rejected");
    check(!bus.board_post(BoardPostRequest{"emma", {}, "too big", {NoteAttachment{"huge.bin", "x", kMaxFileBytes + 1, "a"}}}).status.ok,
          "attachment > 10 MiB rejected");

    // Exact byte and file-count limits apply independently. Metadata must round-trip.
    BoardPostRequest at_limit{"emma", {}, "attachment limits", {}};
    for (std::size_t i = 0; i < kMaxFilesPerNote; ++i) {
        at_limit.files.push_back(NoteAttachment{"part-" + std::to_string(i), "cid-" + std::to_string(i),
                                                 i < 5 ? kMaxFileBytes : 0, "abcd"});
    }
    const auto full = bus.board_post(at_limit);
    check(full.status.ok, "20 files totaling exactly 50 MiB accepted");
    BoardNote stored;
    std::string listing;
    check(bus.board_read("rowan", full.id, stored, listing).ok && stored.files == at_limit.files,
          "attachment order, names, content IDs, sizes and digests round-trip");
    check(listing.find("part-0 (10485760 bytes)") != std::string::npos &&
          listing.find("part-19 (0 bytes)") != std::string::npos, "read includes file names and byte sizes");
    const auto summary = bus.board("rowan");
    check(summary.find("[1 file]") != std::string::npos && summary.find("[20 files]") != std::string::npos,
          "board summary distinguishes singular and plural file counts");
    at_limit.files.back().size_bytes = 1;
    check(bus.board_post(at_limit).status.code == "attachments_too_large", "50 MiB plus one byte refused");
    at_limit.files.back().size_bytes = 0;
    at_limit.files.push_back(NoteAttachment{"extra", "cid-extra", 0, "abcd"});
    check(bus.board_post(at_limit).status.code == "too_many_files", "21st file refused even when empty");

    // Visibility checks
    BoardNote tmp;
    std::string fmt;
    check(bus.board_read("stella", sh.id, tmp, fmt).ok, "stella reads shared note");
    check(!bus.board_read("stella", fy.id, tmp, fmt).ok, "stella cannot read emma->rowan note");
    check(!bus.board_read("rowan", pr.id, tmp, fmt).ok, "rowan cannot read emma private note");
    check(bus.board("stella").find("shared task") != std::string::npos &&
          bus.board("rowan").find("For you:") != std::string::npos &&
          bus.board("emma").find("Private:") != std::string::npos,
          "board sections filter accurately per viewer");

    // Concurrent multi-engine CAS take race across 8 threads -> EXACTLY ONE WINNER!
    const auto before_take = store.commit_count();
    store.inject_conflict_once(); // Exercise retry even if threads happen to run serially.
    BoardTakeReceipt receipts[8];
    std::atomic<int> wins{0};
    std::atomic<int> already_taken{0};
    std::vector<std::thread> threads;
    const char* takers[8] = {"emma", "rowan", "stella", "emma", "rowan", "stella", "emma", "rowan"};
    for (int i = 0; i < 8; ++i) {
        threads.emplace_back([&, i]() {
            TestWakeSink local_sink;
            BusEngine peer(store, clock, scanner, local_sink);
            receipts[i] = peer.board_take(takers[i], sh.id);
            const auto& tr = receipts[i];
            if (tr.status.ok) {
                wins.fetch_add(1, std::memory_order_relaxed);
            } else if (tr.status.code == "already_taken") {
                already_taken.fetch_add(1, std::memory_order_relaxed);
            }
        });
    }
    for (auto& t : threads) t.join();
    check(wins.load() == 1 && already_taken.load() == 7, "atomic CAS guarantees single board_take winner");
    check(store.commit_count() == before_take + 1, "only one take committed");
    BusEngine reopened(store, clock, scanner, sink);
    BoardNote durable;
    check(reopened.board_read("emma", sh.id, durable, fmt).ok, "read winner after reopening");
    check(durable.taken_at_ms == clock.now_ms(), "persisted claim time");
    for (int i = 0; i < 8; ++i) {
        const auto& tr = receipts[i];
        if (tr.status.ok) {
            check(tr.note.id == sh.id && tr.note.taken_by == takers[i] &&
                      tr.note.taken_by == durable.taken_by && tr.note.taken_at_ms == durable.taken_at_ms,
                  "winning receipt matches durable claim");
        } else {
            check(tr.already_taken_by == durable.taken_by && tr.already_taken_at_ms == durable.taken_at_ms,
                  "each losing receipt identifies the persisted winner and time");
        }
    }
    check(bus.board("emma", false).find(sh.id) == std::string::npos, "taken note hidden from open board");
    check(bus.board("emma", true).find("[taken by ") != std::string::npos, "taken note visible in board all");
}


// The way back from off duty names at most 20 waiting and 20 sent messages, and says how many more there are (v1:
// src/sync/ledger.cpp:258-259 "- and N more"); it never cuts a list silently.
void test_return_summary_says_how_many_more() {
    std::printf("-- return_summary_says_how_many_more\n");
    MemoryStoreBackend store;
    ManualClock clock(1'796'000'000'000ull);
    BuiltinSecretScanner scanner;
    TestWakeSink sink;
    BusEngine bus(store, clock, scanner, sink);
    check(bus.init_home("0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a4").ok, "more: init_home");
    check(bus.add_ai("emma").ok && bus.add_ai("rowan").ok, "more: add AIs");
    std::uint64_t e1 = 0, r1 = 0;
    check(bus.open_session("emma", e1, {}, "local", true).ok && bus.open_session("rowan", r1, {}, "local", true).ok,
          "more: open sessions");
    // rowan replies once, so its later return summary is not suppressed as a fresh session's.
    check(bus.send(SendRequest{e1, {}, "rowan", "hello", "hi", {}, {}}).status.ok, "more: first mail");
    check(bus.dispatch_session(r1).delivered_messages == 1, "more: first mail delivered");

    check(bus.set_duty("rowan", Duty::Off, "+2h", "away", r1).ok, "more: rowan off duty");
    check(bus.set_duty("emma", Duty::Off, "+2h", "away", e1).ok, "more: emma off duty");
    for (int i = 0; i < 25; ++i) {
        clock.advance(1000);
        check(bus.send(SendRequest{e1, {}, "rowan", "to-rowan-" + std::to_string(i), "body", {}, {}}).status.ok,
              "more: emma's mail held");
        check(bus.send(SendRequest{r1, {}, "emma", "to-emma-" + std::to_string(i), "body", {}, {}}).status.ok,
              "more: rowan's mail held");
    }
    std::string summary;
    check(bus.set_duty("rowan", Duty::Available, {}, {}, r1, &summary).ok, "more: rowan back");
    const auto count = [&](const std::string& needle) {
        std::size_t n = 0;
        for (std::size_t at = summary.find(needle); at != std::string::npos; at = summary.find(needle, at + 1)) ++n;
        return n;
    };
    check(count("- and 5 more") == 1, "more: the waiting list says 5 more");
    check(count("\nYou sent 25 messages not yet given to their recipients; the newest 20 named here, ") == 1, "more: the sent list counts them all");
    check(count("\"to-rowan-") == 20 && count("\"to-emma-") == 20, "more: 20 named in each list");
    check(summary.find("\"to-emma-24\"") != std::string::npos && summary.find("\"to-emma-4\"") == std::string::npos &&
              summary.find("\"to-emma-5\"") != std::string::npos,
          "more: the sent list names the newest 20, as v1 names the newest");
}

// A message is bounded as v1.0.80 bounds it (drivers/rpc/nexus_rpc/bus_tool.py:253): subject at most 4096
// characters (not bytes), body at most 1 MiB of UTF-8, and an empty body is a message.
void test_send_bounds_are_v1s() {
    std::printf("-- send_bounds_are_v1s\n");
    MemoryStoreBackend store;
    ManualClock clock(1'796'000'000'000ull);
    BuiltinSecretScanner scanner;
    TestWakeSink sink;
    BusEngine bus(store, clock, scanner, sink);
    check(bus.init_home("0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a4").ok, "bounds: init_home");
    check(bus.add_ai("emma").ok && bus.add_ai("rowan").ok, "bounds: add AIs");
    std::uint64_t e1 = 0;
    check(bus.open_session("emma", e1).ok, "bounds: open session");
    std::string e4096;
    for (int i = 0; i < 4096; ++i) e4096 += "\xc3\xa9";  // 4096 characters, 8192 bytes
    check(bus.send(SendRequest{e1, {}, "rowan", e4096, "b", {}, {}}).status.ok, "bounds: 4096-character subject sent");
    check(bus.send(SendRequest{e1, {}, "rowan", e4096 + "a", "b", {}, {}}).status.code == "bad_subject",
          "bounds: 4097-character subject refused");
    check(bus.send(SendRequest{e1, {}, "rowan", "s", std::string(1048576, 'b'), {}, {}}).status.ok,
          "bounds: 1 MiB body sent");
    check(bus.send(SendRequest{e1, {}, "rowan", "s", std::string(1048575, 'b') + "\xc3\xa9", {}, {}}).status.code ==
              "body_too_long",
          "bounds: 1 MiB plus one byte refused, counted in bytes");
    check(bus.send(SendRequest{e1, {}, "rowan", "s", "", {}, {}}).status.ok, "bounds: empty body sent");
}

// Row 3.9: the only count limit in nexus is 1,024 child agents. One AI keeps any number of open board notes and
// pending one-shot wakes; v1.0.80 refused the 51st of each (src/sync/notes.cpp kMaxOpenPerAuthor), v1 main removed it.
void test_no_per_ai_note_or_wake_cap() {
    std::printf("-- no_per_ai_note_or_wake_cap\n");
    MemoryStoreBackend store;
    ManualClock clock(1'796'000'000'000ull);
    BuiltinSecretScanner scanner;
    TestWakeSink sink;
    BusEngine bus(store, clock, scanner, sink);
    check(bus.init_home("0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a4").ok, "no cap: init_home");
    check(bus.add_ai("emma").ok && bus.add_ai("rowan").ok, "no cap: add AIs");
    std::uint64_t emma = 0;
    check(bus.open_session("emma", emma).ok, "no cap: open emma's session");

    constexpr int kNotes = 500;   // ten times v1.0.80's old 50
    int posted = 0;
    for (int i = 0; i < kNotes; ++i) {
        const auto to = i % 3 == 0 ? std::string{} : i % 3 == 1 ? std::string{"rowan"} : std::string{"emma"};
        const auto rc = bus.board_post(BoardPostRequest{"emma", to, "note " + std::to_string(i), {}});
        if (rc.status.ok) ++posted;
        else std::printf("note %d refused: %s %s\n", i, rc.status.code.c_str(), rc.status.message.c_str());
    }
    check(posted == kNotes, "no cap: 500 open board notes from one AI all accepted");
    std::size_t open = 0;
    for (const auto& n : bus.snapshot().board) open += n.taken_by.empty() && n.author_ai == "emma";
    check(open == kNotes, "no cap: all 500 stay open on the board");

    constexpr int kWakes = 500;
    int scheduled = 0;
    for (int i = 0; i < kWakes; ++i) {
        const auto rc = bus.schedule(ScheduleRequest{emma, "emma", i % 2 ? "rowan" : "emma", "w" + std::to_string(i),
                                                     "body", "", std::to_string(10 + i) + "m", "", ""});
        if (rc.status.ok) ++scheduled;
        else std::printf("wake %d refused: %s %s\n", i, rc.status.code.c_str(), rc.status.message.c_str());
    }
    check(scheduled == kWakes, "no cap: 500 pending one-shot wakes from one AI all accepted");
    check(bus.snapshot().wakes.size() == static_cast<std::size_t>(kWakes), "no cap: all 500 wakes pending");
}

void test_store_refusals_cas_and_corruption() {
    std::printf("-- store_refusals_cas_and_corruption\n");
    MemoryStoreBackend store;
    ManualClock clock;
    BuiltinSecretScanner scanner;
    TestWakeSink sink;
    BusEngine bus(store, clock, scanner, sink);
    const std::string guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a4";
    check(bus.init_home(guid).ok, "init_home ok");
    check(bus.add_ai("emma").ok, "add emma ok");
    check(bus.add_ai("rowan").ok, "add rowan ok");
    std::uint64_t e1 = 0, r1 = 0;
    check(bus.open_session("emma", e1).ok, "open e1");
    check(bus.open_session("rowan", r1).ok, "open r1");

    store.inject_conflict_once();
    const SendReceipt cas_ok = bus.send(SendRequest{e1, {}, "rowan", "cas", "retries cleanly", {}, {}});
    check(cas_ok.status.ok, "send recovers transparently across single CAS conflict");

    check(bus.set_read_only(true).ok, "set_read_only succeeds");
    check(bus.send(SendRequest{e1, {}, "rowan", "ro", "blocked", {}, {}}).status.code == "read_only",
          "read_only refuses send");
    check(bus.retire_home().ok, "retire_home marks retired & read-only");

    const std::string encoded = encode_state(bus.snapshot());
    check(!encoded.empty(), "encoded state non-empty");
    BusState decoded;
    check(decode_state(encoded, decoded).ok, "valid store decodes cleanly");
    check(decode_state("BADHDR\t2\n", decoded).code == "corrupt_store", "bad header refused");
    check(decode_state(encoded.substr(0, encoded.size() / 2), decoded).code == "corrupt_store",
          "truncated store refused");
    check(decode_state(encoded + "GARBAGE", decoded).code == "corrupt_store",
          "trailing bytes refused");
}


void test_a9_bus_hardening_scanner_cas_relay_confirm_corrupt_fifo_lease_and_sender() {
    std::printf("-- a9_bus_hardening\n");

    // 1. Scanner: NXKEY-SECRET-V2-, access_token, client_secret, oauth-token, refresh_token, and UNCLOSED PEM body!
    BuiltinSecretScanner scanner;
    for (const char* sample : {
             "key NXKEY-SECRET-V2-ABCDEFGHIJKLMNOPQRSTUVWXYZ1234567890+/==",
             "access_token=tok_live_1234567890abcdef",
             "client_secret: cs_prod_9876543210abcdef",
             "oauth-token=oa_secret_1122334455667788",
             "refresh_token: rf_secret_9988776655443322",
         }) {
        const ScanResult sr = scanner.scan(sample, SecretPolicy::Redact);
        check(!sr.clean, "new secret pattern flagged");
        check(sr.redacted_text.find("1234567890") == std::string::npos &&
              sr.redacted_text.find("9876543210") == std::string::npos &&
              sr.redacted_text.find("1122334455") == std::string::npos &&
              sr.redacted_text.find("9988776655") == std::string::npos,
              "new secret pattern redacted cleanly");
    }
    const std::string unclosed_pem = "header\n-----BEGIN PRIVATE KEY-----\nMIIEvgIBADANBgkqhkiG9w0BAQEFAASCBKgwggSk\nUNCLOSED_BODY_SECRET_LINE";
    const ScanResult pem_sr = scanner.scan(unclosed_pem, SecretPolicy::Redact);
    check(!pem_sr.clean && pem_sr.redacted_text.find("MIIEvgIBAD") == std::string::npos &&
          pem_sr.redacted_text.find("UNCLOSED_BODY_SECRET_LINE") == std::string::npos,
          "unclosed PEM private key body is completely redacted");

    // 2. CAS conflict on OutsideBridge send NEVER double-invokes outside_relay_fn_!
    MemoryStoreBackend store;
    ManualClock clock(1'796'000'000'000ull);
    TestWakeSink sink;
    BusOptions opts;
    opts.pending_lease_ms = 5000;
    BusEngine bus(store, clock, scanner, sink, opts);
    check(bus.init_home("0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a4").ok, "init_home");
    check(bus.add_ai("emma", "studio", {"emma-code"}).ok, "add emma");
    check(bus.add_ai("rowan", "studio", {"rowan-code"}).ok, "add rowan");
    std::uint64_t e1 = 0, r1 = 0, r2 = 0;
    check(bus.open_session("emma", e1, "main", "studio", true).ok, "open e1");
    check(bus.open_session("rowan", r1, "s1", "studio", true).ok, "open r1");
    check(bus.open_session("rowan", r2, "s2", "studio", true).ok, "open r2");

    int relay_calls = 0;
    bus.set_outside_relay_fn([&](const std::string&, const SendRequest&) {
        ++relay_calls;
        return Status::Ok();
    });
    store.inject_conflict_once();
    const SendReceipt brc = bus.send(SendRequest{e1, {}, "rowan-code", "outside", "single send only", {}, {}});
    check(brc.status.ok && brc.outside_bridge && relay_calls == 1,
          "outside_relay_fn invoked strictly ONCE even across CAS retry");

    // 3. Validate from_ai against from_session on send() and schedule()!
    const SendReceipt spoof_from = bus.send(SendRequest{e1, "rowan", "rowan", "spoof", "mismatch", {}, {}});
    check(!spoof_from.status.ok && spoof_from.status.code == "sender_mismatch",
          "mismatched from_ai vs from_session refused");

    check(bus.schedule(ScheduleRequest{e1, "rowan", "emma", "s", "b", "", "10m", "", ""}).status.code == "sender_mismatch",
          "mismatched author_ai vs from_session refused in schedule");

    // 4. Reject unrelated attempts, but keep the original attempt confirmable across slow turns.
    check(bus.confirm_vendor_turn(r1, 99999, "vt-none").code == "unknown_attempt",
          "confirm_vendor_turn with 0 matching messages returns unknown_attempt error");

    sink.next_kind = WakeDeliveryOutcome::Kind::DispatchedPendingConfirm;
    check(bus.send(SendRequest{e1, "emma", "rowan.2", "lease-test", "pending msg", {}, {}}).status.ok, "send to r1");
    const DispatchReport dr1 = bus.dispatch_session(r1);
    check(dr1.status.ok && dr1.attempted_messages == 1 && sink.delivered.size() == 1, "dispatched into TakenPending");
    const std::uint64_t first_attempt = sink.delivered.back().expected_attempt;

    // Exercise dispatch alone at the configured boundary and tick past ten minutes.
    clock.advance(opts.pending_lease_ms);
    sink.next_kind = WakeDeliveryOutcome::Kind::AcceptedInTurn;
    const DispatchReport dr2 = bus.dispatch_session(r1);
    check(dr2.status.ok && dr2.attempted_messages == 0 && sink.delivered.size() == 1,
          "lease boundary does not repeat a pending prompt");
    clock.advance(600'001);
    (void)bus.tick();
    const DispatchReport dr3 = bus.dispatch_session(r1);
    check(dr3.status.ok && dr3.attempted_messages == 0 && sink.delivered.size() == 1,
          "scheduler tick after ten minutes does not repeat a pending prompt");
    check(bus.confirm_vendor_turn(r1, first_attempt, "late-vt").ok,
          "late confirmation matches original attempt");
    check(bus.confirm_vendor_turn(r1, first_attempt, "late-vt").code == "unknown_attempt",
          "already confirmed attempt cannot be confirmed again");

    // 5. FIFO timestamp ordering preserved when releasing held / moved messages!
    sink.delivered.clear();
    check(bus.set_duty("rowan", Duty::Off).ok, "rowan off duty");
    check(bus.send(SendRequest{e1, {}, "rowan." + std::to_string(r2), "first-ts", "OLDER_MSG_100", {}, {}}).status.ok,
          "send older to r2");
    clock.advance(2000);
    check(bus.send(SendRequest{e1, {}, "rowan." + std::to_string(r1), "second-ts", "NEWER_MSG_200", {}, {}}).status.ok,
          "send newer to r1");
    // Archive r2 so OLDER_MSG_100 moves onto continuing session r1 AFTER NEWER_MSG_200 in vector position!
    check(bus.archive_session(r2).ok, "archive r2 moves older message onto r1");
    check(bus.set_duty("rowan", Duty::On).ok, "rowan back on duty");
    const DispatchReport dr_fifo = bus.dispatch_session(r1);
    check(dr_fifo.status.ok && dr_fifo.delivered_messages == 2 && !sink.delivered.empty(), "both messages delivered");
    const std::string& combined = sink.delivered.back().prompt;
    check(combined.find("OLDER_MSG_100") < combined.find("NEWER_MSG_200"),
          "FIFO timestamp ordering preserved across held release and session move");

    // 6. corrupt_store surfaced on decode failure across read/bridge/snapshot_checked!
    StoredState corrupt;
    corrupt.version = 0;
    corrupt.encoded_bytes = "CORRUPT_GARBAGE_BYTES";
    MemoryStoreBackend cstore;
    (void)cstore.commit(0, corrupt);
    BusEngine cbus(cstore, clock, scanner, sink);
    BusState out_st;
    check(cbus.snapshot_checked(out_st).code == "corrupt_store", "snapshot_checked surfaces corrupt_store");
    BoardNote bnote;
    std::string bfmt;
    check(cbus.board_read("emma", "n-1", bnote, bfmt).code == "corrupt_store", "board_read surfaces corrupt_store");
    check(cbus.receive_bridge(BridgeReceiveRequest{"nexus/emma.1", "rowan", "s", "b", {}, "up-1"}).status.code == "corrupt_store",
          "receive_bridge surfaces corrupt_store");
    check(cbus.who().find("corrupt_store") != std::string::npos, "who() surfaces corrupt_store");
}

} // namespace

// Closing a tab archives its session, and archiving is one way: no archive (of any session, in any
// order, through restarts and AI removal) ever sets another session's archived back to false, and
// the open set after a close is a subset of the open set before it. (v1 brought archived sessions
// back when an AI's tabs were closed; AppBus.tla ArchivedStaysArchived is this rule's model.)
void test_archive_is_one_way() {
    std::printf("-- archive_is_one_way\n");
    MemoryStoreBackend store;
    ManualClock clock(1'796'000'000'000ull);
    BuiltinSecretScanner scanner;
    TestWakeSink sink;
    sink.next_kind = WakeDeliveryOutcome::Kind::DispatchedPendingConfirm;
    auto bus = std::make_unique<BusEngine>(store, clock, scanner, sink);
    check(bus->init_home("0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a4", "0000000000000001").ok, "one-way: init");
    check(bus->add_ai("rowan").ok && bus->add_ai("emma").ok && bus->add_ai("johnny").ok, "one-way: add ais");

    std::vector<std::uint64_t> ids;
    const char* owners[] = {"rowan", "rowan", "emma", "rowan", "emma", "rowan", "johnny", "emma"};
    for (std::size_t i = 0; i < sizeof(owners) / sizeof(owners[0]); ++i) {
        std::uint64_t sid = 0;
        check(bus->open_session(owners[i], sid, i % 2 == 0 ? std::string{} : "tab" + std::to_string(i), "local", i == 0).ok,
              "one-way: open session");
        ids.push_back(sid);
    }
    // Mail in flight to every AI, so archive moves and holds messages as it goes.
    for (std::size_t i = 0; i < ids.size(); ++i) {
        clock.advance(1000);
        std::size_t j = (i + 1) % ids.size();
        while (std::string(owners[j]) == owners[i]) j = (j + 1) % ids.size();
        const SendReceipt rc = bus->send(SendRequest{ids[i], {}, owners[j], "s", "hi", {}, {}});
        check(rc.status.ok, "one-way: send");
    }
    (void)bus->dispatch_session(ids[1]);

    auto archived_of = [&](const BusState& st) {
        std::map<std::uint64_t, bool> out;
        for (const auto& s : st.sessions) out[s.id] = s.archived;
        return out;
    };
    auto open_of = [](const std::map<std::uint64_t, bool>& a) {
        std::set<std::uint64_t> out;
        for (const auto& [id, arch] : a) {
            if (!arch) out.insert(id);
        }
        return out;
    };
    auto close_and_check = [&](std::uint64_t target, const char* what) {
        const auto before = archived_of(bus->snapshot());
        clock.advance(1000);
        check(bus->archive_session(target).ok, what);
        const auto after = archived_of(bus->snapshot());
        bool none_unarchived = true;
        for (const auto& [id, arch] : before) {
            if (arch && !after.at(id)) none_unarchived = false;
            if (id != target && after.at(id) != arch) none_unarchived = false;
        }
        check(none_unarchived, "one-way: closing a session never un-archives or changes another session");
        check(after.at(target), "one-way: the closed session is archived");
        const auto ob = open_of(before);
        const auto oa = open_of(after);
        check(std::includes(ob.begin(), ob.end(), oa.begin(), oa.end()), "one-way: open set after a close is a subset of before");
        check(oa.count(target) == 0, "one-way: the closed session left the open set");
    };

    // Close in an order that hits the continuing session, a slugged tab, then a second close of the same
    // tab (a no-op that must stay archived), then every remaining tab of an AI, until none is open.
    const std::size_t order[] = {0, 3, 3, 2, 6, 1, 4, 5, 7, 0};
    for (std::size_t k = 0; k < sizeof(order) / sizeof(order[0]); ++k) {
        close_and_check(ids[order[k]], "one-way: archive");
        if (k == 4) {
            // A restart between closes must load every archived session still archived.
            const auto before = archived_of(bus->snapshot());
            bus = std::make_unique<BusEngine>(store, clock, scanner, sink);
            check(bus->simulate_restart_recovery().ok, "one-way: restart");
            check(archived_of(bus->snapshot()) == before, "one-way: restart keeps every archived flag");
        }
    }
    const auto end = archived_of(bus->snapshot());
    check(open_of(end).empty(), "one-way: every session closed stays closed");

    // Opening a new session never revives an archived one, and removing an AI leaves archived flags alone.
    std::uint64_t fresh = 0;
    check(bus->open_session("rowan", fresh).ok, "one-way: open a fresh rowan session");
    auto now = archived_of(bus->snapshot());
    for (const auto& [id, arch] : end) check(now.at(id) == arch, "one-way: opening a session leaves archived sessions archived");
    check(!now.at(fresh), "one-way: the fresh session is open");
    check(bus->remove_ai("emma").ok, "one-way: remove emma");
    now = archived_of(bus->snapshot());
    for (const auto& [id, arch] : end) check(!arch || now.at(id), "one-way: removing an AI un-archives nothing");
}


void test_dynamic_redactor_hook_refuses_send_wake_board() {
    std::printf("-- dynamic_redactor_hook_refuses_send_wake_board\n");
    const std::string secret = "fictional-bus-secret-99887766";
    auto fake_vault_scrub = [&](std::string_view in) -> std::string {
        std::string out(in);
        std::size_t pos = 0;
        while ((pos = out.find(secret, pos)) != std::string::npos) {
            out.replace(pos, secret.size(), "<FICTIONAL_SECRET>");
            pos += 18;
        }
        return out;
    };

    // Default SecretPolicy::Refuse: dynamic secret registered in vault redactor MUST be refused
    // across send (subject & body), schedule, and board_post before touching BusState.
    {
        MemoryStoreBackend store;
        ManualClock clock;
        BuiltinSecretScanner scanner;
        TestWakeSink sink;
        BusEngine bus(store, clock, scanner, sink);
        check(bus.init_home("0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a4").ok, "dyn: init_home");
        check(bus.add_ai("emma").ok, "dyn: add emma");
        check(bus.add_ai("rowan").ok, "dyn: add rowan");
        std::uint64_t e1 = 0, r1 = 0;
        check(bus.open_session("emma", e1).ok, "dyn: open e1");
        check(bus.open_session("rowan", r1).ok, "dyn: open r1");

        bus.set_redactor(fake_vault_scrub);

        const SendReceipt rc_body = bus.send(SendRequest{e1, {}, "rowan", "hello", "val=" + secret, {}, {}});
        check(!rc_body.status.ok && rc_body.status.code == "secret_detected", "dyn: send body refused");
        check(rc_body.status.message.find(secret) == std::string::npos, "dyn: send refusal never echoes secret");

        const SendReceipt rc_subj = bus.send(SendRequest{e1, {}, "rowan", "subj " + secret, "clean body", {}, {}});
        check(!rc_subj.status.ok && rc_subj.status.code == "secret_detected", "dyn: send subject refused");
        check(rc_subj.status.message.find(secret) == std::string::npos, "dyn: subject refusal never echoes secret");

        const ScheduleReceipt rc_wake =
            bus.schedule(ScheduleRequest{e1, "emma", "rowan", "wake", "body " + secret, "", "10m", "", ""});
        check(!rc_wake.status.ok && rc_wake.status.code == "secret_detected", "dyn: schedule refused");

        const BoardPostReceipt rc_board =
            bus.board_post(BoardPostRequest{"emma", {}, "note with " + secret, {}});
        check(!rc_board.status.ok && rc_board.status.code == "secret_detected", "dyn: board_post refused");

        const BusState snap = bus.snapshot();
        check(snap.messages.empty(), "dyn: no refused messages stored");
        check(snap.wakes.empty(), "dyn: no refused wakes stored");
        check(snap.board.empty(), "dyn: no refused board notes stored");

        // Clean message still succeeds.
        const SendReceipt rc_ok = bus.send(SendRequest{e1, {}, "rowan", "clean", "ordinary text", {}, {}});
        check(rc_ok.status.ok, "dyn: clean send still succeeds");
    }

    // SecretPolicy::Redact mode: dynamic secret is scrubbed cleanly before persisting.
    {
        MemoryStoreBackend store;
        ManualClock clock;
        BuiltinSecretScanner scanner;
        TestWakeSink sink;
        BusOptions opts;
        opts.secret_policy = SecretPolicy::Redact;
        BusEngine bus(store, clock, scanner, sink, opts);
        check(bus.init_home("0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a4").ok, "dyn-redact: init_home");
        check(bus.add_ai("emma").ok, "dyn-redact: add emma");
        check(bus.add_ai("rowan").ok, "dyn-redact: add rowan");
        std::uint64_t e1 = 0, r1 = 0;
        check(bus.open_session("emma", e1).ok, "dyn-redact: open e1");
        check(bus.open_session("rowan", r1).ok, "dyn-redact: open r1");

        bus.set_redactor(fake_vault_scrub);

        check(bus.send(SendRequest{e1, {}, "rowan", "hello", "val=" + secret, {}, {}}).status.ok, "dyn-redact: send ok");
        check(bus.board_post(BoardPostRequest{"emma", {}, "note " + secret, {}}).status.ok, "dyn-redact: board ok");
        const BusState snap = bus.snapshot();
        check(snap.messages.size() == 1 && snap.messages[0].body.find(secret) == std::string::npos,
              "dyn-redact: stored message body scrubbed");
        check(snap.board.size() == 1 && snap.board[0].text.find(secret) == std::string::npos,
              "dyn-redact: stored board note scrubbed");
    }
}


void test_bus_read_delivery_and_attachment_redaction() {
    const std::string pre_secret = "mk_pre_hook_secret_334455";
    auto scrub_pre = [pre_secret](std::string_view in) -> std::string {
        std::string out(in);
        std::size_t pos = 0;
        while ((pos = out.find(pre_secret, pos)) != std::string::npos) {
            out.replace(pos, pre_secret.size(), "<PRE_SECRET>");
            pos += 12;
        }
        return out;
    };

    // 1. Store message, board note (with attachment name & content_id), and wake while redactor_ is NULL,
    //    then attach redactor_ and verify read + delivery paths scrub them!
    {
        MemoryStoreBackend store;
        ManualClock clock;
        BuiltinSecretScanner scanner;
        TestWakeSink sink;
        BusOptions opts;
        opts.auto_dispatch = false;
        BusEngine bus(store, clock, scanner, sink, opts);
        check(bus.init_home("0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a4").ok, "prehook: init_home");
        check(bus.add_ai("emma").ok, "prehook: add emma");
        check(bus.add_ai("rowan").ok, "prehook: add rowan");
        std::uint64_t e1 = 0, r1 = 0;
        check(bus.open_session("emma", e1).ok, "prehook: open e1");
        check(bus.open_session("rowan", r1).ok, "prehook: open r1");

        // Write while redactor_ is null.
        check(bus.send(SendRequest{e1, {}, "rowan", "subj " + pre_secret, "body " + pre_secret, {}, {}}).status.ok,
              "prehook: send stored before hook");
        const BoardPostReceipt bp = bus.board_post(BoardPostRequest{
            "emma", "rowan", "board " + pre_secret,
            {NoteAttachment{"file-" + pre_secret + ".txt", "cid-" + pre_secret, 12, "abcd"}}});
        check(bp.status.ok, "prehook: board_post stored before hook");
        check(bus.schedule(ScheduleRequest{e1, "emma", "rowan", "wake " + pre_secret, "wbody " + pre_secret,
                                           "", "1m", "", ""}).status.ok,
              "prehook: wake stored before hook");

        // Now install redactor_.
        bus.set_redactor(scrub_pre);

        // Read messages_for_session -> scrubbed
        const auto msgs = bus.messages_for_session(r1);
        check(msgs.size() == 1, "prehook: 1 message for r1");
        if (!msgs.empty()) {
            check(msgs[0].subject.find(pre_secret) == std::string::npos, "prehook: msg subject scrubbed on read");
            check(msgs[0].body.find(pre_secret) == std::string::npos, "prehook: msg body scrubbed on read");
            check(msgs[0].prompt.find(pre_secret) == std::string::npos, "prehook: msg prompt scrubbed on read");
        }

        // Read scheduled() listing -> scrubbed
        const std::string sched_txt = bus.scheduled("emma", e1);
        check(sched_txt.find(pre_secret) == std::string::npos, "prehook: scheduled() scrubbed on read");

        // Read board() listing -> scrubbed
        const std::string board_txt = bus.board("rowan", true);
        check(board_txt.find(pre_secret) == std::string::npos, "prehook: board() scrubbed on read");

        // Read board_read() -> note text, attachment name/content_id, formatted_out scrubbed
        BoardNote bn;
        std::string fmt;
        check(bus.board_read("rowan", bp.id, bn, fmt).ok, "prehook: board_read ok");
        check(bn.text.find(pre_secret) == std::string::npos, "prehook: board_read text scrubbed");
        check(!bn.files.empty() && bn.files[0].name.find(pre_secret) == std::string::npos,
              "prehook: board_read attachment name scrubbed");
        check(!bn.files.empty() && bn.files[0].content_id.find(pre_secret) == std::string::npos,
              "prehook: board_read attachment content_id scrubbed");
        check(fmt.find(pre_secret) == std::string::npos, "prehook: board_read formatted scrubbed");

        // board_take() -> returned note scrubbed
        const BoardTakeReceipt bt = bus.board_take("rowan", bp.id);
        check(bt.status.ok, "prehook: board_take ok");
        check(bt.note.text.find(pre_secret) == std::string::npos, "prehook: board_take text scrubbed");
        check(!bt.note.files.empty() && bt.note.files[0].name.find(pre_secret) == std::string::npos,
              "prehook: board_take attachment name scrubbed");

        // Advance clock & tick() -> due wake delivery & delivered prompt scrubbed
        clock.advance(65000);
        check(bus.tick() == 1, "prehook: tick fired 1 wake");
        (void)bus.dispatch_all();
        check(!sink.delivered.empty(), "prehook: sink received deliveries");
        for (const auto& d : sink.delivered) {
            check(d.prompt.find(pre_secret) == std::string::npos, "prehook: delivered wake prompt scrubbed");
        }
        const auto after_msgs = bus.messages_for_session(r1);
        for (const auto& m : after_msgs) {
            check(m.subject.find(pre_secret) == std::string::npos, "prehook: tick msg subject scrubbed");
            check(m.body.find(pre_secret) == std::string::npos, "prehook: tick msg body scrubbed");
            check(m.prompt.find(pre_secret) == std::string::npos, "prehook: tick msg prompt scrubbed");
        }
    }

    // 2. Write-time scan on board_post attachment name and content_id (Refuse policy).
    {
        MemoryStoreBackend store;
        ManualClock clock;
        BuiltinSecretScanner scanner;
        TestWakeSink sink;
        BusEngine bus(store, clock, scanner, sink);
        check(bus.init_home("0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a4").ok, "att-scan: init_home");
        check(bus.add_ai("emma").ok, "att-scan: add emma");
        bus.set_redactor(scrub_pre);

        const BoardPostReceipt bad_name = bus.board_post(BoardPostRequest{
            "emma", {}, "clean text", {NoteAttachment{"leak-" + pre_secret + ".bin", "cid-ok", 4, "abcd"}}});
        check(!bad_name.status.ok && bad_name.status.code == "secret_detected",
              "att-scan: attachment name secret refused");

        const BoardPostReceipt bad_cid = bus.board_post(BoardPostRequest{
            "emma", {}, "clean text", {NoteAttachment{"clean.bin", "cid-" + pre_secret, 4, "abcd"}}});
        check(!bad_cid.status.ok && bad_cid.status.code == "secret_detected",
              "att-scan: attachment content_id secret refused");

        check(bus.snapshot().board.empty(), "att-scan: no refused board notes stored");
    }
}

void test_refused_stored_ai_names_are_reported() {
    std::printf("-- refused_stored_ai_names_are_reported\n");
    // A name stored before the AI name rule refused it survives a load (stored state is not re-validated); the startup
    // report names it and why, while add_ai still refuses it. A removed AI and a valid one are not reported.
    MemoryStoreBackend seed_store;
    ManualClock clock(1'796'000'000'000ull);
    BuiltinSecretScanner scanner;
    NullWakeSink sink;
    BusEngine seed(seed_store, clock, scanner, sink);
    check(seed.init_home("0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a4").ok, "refused-stored: init_home");
    check(seed.add_ai("emma").ok, "refused-stored: add emma");
    BusState st = seed.snapshot();
    check(refused_stored_ai_names(st).empty(), "refused-stored: nothing to report for valid names");
    AiEndpoint con;
    con.ai_uid = st.next_ai_uid++;
    con.name = "con";
    st.ais.push_back(con);
    AiEndpoint gone;
    gone.ai_uid = st.next_ai_uid++;
    gone.name = "emma~1";
    gone.removed = true;
    st.ais.push_back(gone);

    MemoryStoreBackend store;
    store.seed_legacy_blob(encode_state(st));
    BusEngine bus(store, clock, scanner, sink);
    check(bus.migrate_legacy().ok, "refused-stored: load the stored state");
    const std::vector<std::string> lines = refused_stored_ai_names(bus.snapshot());
    check(lines.size() == 1, "refused-stored: exactly one line, for the one live refused name");
    check(!lines.empty() && lines[0].find("'con'") != std::string::npos, "refused-stored: the line names the AI");
    check(!lines.empty() && lines[0].find("Windows device name") != std::string::npos,
          "refused-stored: the line says why");
    check(!bus.add_ai("con").ok, "refused-stored: add_ai still refuses the stored name");
}

// #1919 + #1313: who says each tab's pip (colour, since, why), a timed-out health check never turns
// a tab red, and an unlabelled background shell says what it is, never "unlabelled".
void test_who_pip_and_child_labels() {
    std::printf("-- who_pip_and_child_labels\n");
    MemoryStoreBackend store;
    ManualClock clock(1'796'000'000'000ull);
    BuiltinSecretScanner scanner;
    NullWakeSink sink;
    BusEngine bus(store, clock, scanner, sink);
    check(bus.init_home("0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a4").ok, "who pip: init_home");
    check(bus.add_ai("emma").ok, "who pip: add emma");
    std::uint64_t e1 = 0;
    check(bus.open_session("emma", e1).ok, "who pip: open session");

    FriendStatus emma;
    emma.name = "emma";
    emma.state = "working";
    emma.children = {"", "review the diff"};
    bus.update_friends({emma});

    check(program_label("cd /srv/app && FOO=1 /usr/bin/python3 -m pytest") == "background program: python3",
          "program_label: program only, past cd/VAR/path");
    check(program_label("cat ~/.ssh/config") == "background program: cat", "program_label: never arguments");
    check(program_label("") == "background program", "program_label: no name readable");
    check(program_label("FOO=bar") == "background program", "program_label: assignments only");

    std::string who = bus.who();
    check(who.find("emma\tchild\tbackground program") != std::string::npos, "who: unlabelled child named");
    check(who.find("emma\tchild\treview the diff") != std::string::npos, "who: labelled child kept");
    check(who.find("unlabelled") == std::string::npos, "who: never says unlabelled");
    check(who.find("pip grey") != std::string::npos, "who: idle tab grey");

    DriverSessionState busy;
    busy.driver_running = true;
    busy.turn_open = true;
    bus.on_driver_state(e1, busy);
    who = bus.who();
    check(who.find("pip blue") != std::string::npos && who.find("a turn or its harness's work runs") != std::string::npos,
          "who: busy tab blue with why");
    const std::size_t since1 = who.find(" since ");
    check(since1 != std::string::npos, "who: pip has since");
    clock.advance(60'000);
    who = bus.who();
    check(who.find(" since ") != std::string::npos, "who: since kept while colour unchanged");

    RuntimeAvailability down;
    down.driver_down_why = "supervisor: exited 1";
    bus.set_availability("emma", down);
    who = bus.who();
    check(who.find("pip red") != std::string::npos && who.find("its driver is down: supervisor: exited 1") != std::string::npos,
          "who: down tab red with reason");

    DriverSessionState idle;
    idle.driver_running = true;
    bus.on_driver_state(e1, idle);
    RuntimeAvailability unknown = down;
    unknown.health_unknown = true; // timed out: Unknown, never red (#1919)
    bus.set_availability("emma", unknown);
    who = bus.who();
    check(who.find("pip red") == std::string::npos, "who: health timeout never red");
    check(who.find("the health check timed out") != std::string::npos, "who: timeout why said");
}

// A running driver is not evidence of a handoff. Available mode keeps
// the message on the bus until the recipient can start another turn.
void test_stopped_before_driver_handoff() {
    MemoryStoreBackend store;
    ManualClock clock(1'796'000'000'000ull);
    BuiltinSecretScanner scanner;
    TestWakeSink sink;
    BusEngine bus(store, clock, scanner, sink);
    std::uint64_t sender = 0, recipient = 0;
    check(bus.init_home("0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a4").ok &&
          bus.add_ai("emma").ok && bus.add_ai("rowan").ok &&
          bus.open_session("emma", sender).ok && bus.open_session("rowan", recipient).ok &&
          bus.set_duty("rowan", Duty::Available).ok, "available stop: setup");
    bus.on_driver_state(recipient, DriverSessionState{true, true, 0, clock.now_ms(), false, true});
    const auto mail = bus.send(SendRequest{sender, {}, "rowan", "results", "next turn", {}, {}});
    check(mail.status.ok && mail.stage == MessageStage::Queued &&
          mail.status_line.find("waiting in inbox") != std::string::npos &&
          bus.dispatch_session(recipient).attempted_messages == 0 && sink.delivered.empty(),
          "available stop: no handoff during the open turn");
    clock.advance(7'000);
    check(bus.stop_by_person("rowan").ok, "available stop: person stops the turn");
    const auto messages = bus.messages_for_session(recipient);
    const auto status = bus.delivery_status("emma", mail.message_id);
    check(messages.size() == 1 && messages.front().stage == MessageStage::Held &&
          messages.front().given_at_ms == 0 && messages.front().attempt == 0 &&
          status.rfind("QUEUED since " + utc_time(mail.sent_at_ms) + ": nexus holds it. STOPPED:", 0) == 0 &&
          status.find("given to") == std::string::npos && sink.delivered.empty(),
          "available stop: held from send time, never reported as given to the driver");
}

// Stop and stay stopped (app/common/stop_rule.h; v1 #1272, #1295): the person's stop holds every other AI's message
// and wake, drops the AI's own wakes, survives a restart, and only the person's prompt ends it.
void test_stop_and_stay_stopped(bool fault) {
    std::printf("-- stop_and_stay_stopped%s\n", fault ? " (fault: stop not recorded)" : "");
    MemoryStoreBackend store;
    ManualClock clock(1'796'000'000'000ull);
    BuiltinSecretScanner scanner;
    TestWakeSink sink;
    std::unique_ptr<BusEngine> bus = std::make_unique<BusEngine>(store, clock, scanner, sink);
    if (fault) bus->set_fault_for_test(BusFault::StopNotRecorded);
    check(bus->init_home("0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a4").ok, "stop: init_home");
    check(bus->add_ai("emma").ok && bus->add_ai("rowan").ok, "stop: add emma, rowan");
    std::uint64_t e1 = 0, r1 = 0;
    check(bus->open_session("emma", e1, {}, "local", true).ok, "stop: open e1");
    check(bus->open_session("rowan", r1, {}, "local", true).ok, "stop: open r1");

    // Waiting before the stop: a peer message, rowan's own one-shot and repeating wakes, emma's wake for rowan.
    const SendReceipt before = bus->send(SendRequest{e1, {}, "rowan", "before", "waiting before the stop", {}, {}});
    const ScheduleReceipt own_once = bus->schedule(ScheduleRequest{r1, "rowan", "rowan", "own", "once", "", "5m", "", ""});
    const ScheduleReceipt own_every =
        bus->schedule(ScheduleRequest{r1, "rowan", "rowan", "own", "every", "", "5m", "10m", "ci-watch"});
    const ScheduleReceipt emma_wake = bus->schedule(ScheduleRequest{e1, "emma", "rowan", "peer", "wake", "", "5m", "", ""});
    const ScheduleReceipt rowan_for_emma =
        bus->schedule(ScheduleRequest{r1, "rowan", "emma", "for emma", "kept", "", "5m", "", ""});
    check(before.status.ok && own_once.status.ok && own_every.status.ok && emma_wake.status.ok &&
          rowan_for_emma.status.ok, "stop: seeded");

    BusBlankSlate slate;
    check(bus->stop_by_person("rowan", &slate).ok, "stop: stop_by_person ok");
    check(!bus->stop_by_person("nobody").ok, "stop: unknown AI refused");
    check(slate.self_wakes_cancelled == 2, "stop: both of rowan's own wakes (one-shot and timer) cancelled");
    check(slate.peer_messages_held == 1, "stop: emma's waiting message kept, held");
    if (!fault) {
        const auto late = bus->schedule(ScheduleRequest{r1, "rowan", "rowan", "late", "once", "", "5m", "", ""});
        check(!late.status.ok && late.status.code == "sender_stopped", "stop: interrupted turn cannot rearm its wake");
        const auto repeat = bus->schedule(ScheduleRequest{0, "Rowan", "rowan", "late", "repeat", "", "", "10m", "ci-watch"});
        check(!repeat.status.ok && repeat.status.code == "sender_stopped", "stop: seat-only timer stays cancelled");
    }
    std::size_t kept_wakes = 0;
    for (const auto& w : bus->snapshot().wakes) {
        if (w.id == emma_wake.id || w.id == rowan_for_emma.id) ++kept_wakes;
    }
    check(kept_wakes == 2 && bus->snapshot().wakes.size() == 2, "stop: emma's wake for rowan and rowan's for emma kept");

    // A restart finds rowan stopped (durable), then nothing but the person opens a turn of it.
    bus = std::make_unique<BusEngine>(store, clock, scanner, sink);
    if (fault) bus->set_fault_for_test(BusFault::StopNotRecorded);
    const bool stopped_after_restart = bus->stopped("rowan");
    const SendReceipt during = bus->send(SendRequest{e1, {}, "rowan", "during", "sent while stopped", {}, {}});
    clock.advance(6ull * 60'000);
    (void)bus->tick();
    const DispatchReport rep = bus->dispatch_session(r1);
    const std::string during_status = bus->delivery_status("emma", during.message_id);
    if (fault) {
        // Negative control: with the stop not recorded, the same steps give rowan's mail to its driver.
        check(!stopped_after_restart && rep.delivered_messages > 0,
              "fault witness: without the recorded stop, a stopped AI's mail is delivered");
        return;
    }
    check(stopped_after_restart, "stop: a restarted bus finds rowan stopped");
    check(bus->stopped("rowan") && !bus->stopped("emma"), "stop: only rowan stopped");
    check(during.status.ok && during.stage == MessageStage::Held &&
          during.status_line.find("STOPPED: the person stopped rowan") != std::string::npos,
          "stop: send receipt to a stopped AI says STOPPED");
    check(rep.attempted_messages == 0 && rep.delivered_messages == 0, "stop: dispatch gives a stopped AI nothing");
    check(during_status.rfind("QUEUED since", 0) == 0 && during_status.find("STOPPED") != std::string::npos,
          "stop: delivery status says QUEUED ... STOPPED");
    std::size_t held_for_rowan = 0;
    bool own_fired = false;
    for (const auto& m : bus->messages_for_session(r1)) {
        if (m.stage == MessageStage::Held && m.hold_reason.find("STOPPED") != std::string::npos) ++held_for_rowan;
        if (m.from_timer && m.from_ai == "rowan") own_fired = true;
    }
    check(held_for_rowan == 3, "stop: before, during, and emma's fired wake all held, none lost");
    check(!own_fired, "stop: rowan's own cancelled wakes never fire");
    check(bus->who().find("rowan\t") != std::string::npos &&
          bus->who().find("\tstopped\tnexus holds messages and wakes") != std::string::npos,
          "stop: who shows rowan stopped");
    check(bus->stop_by_person("rowan", &slate).ok && slate.was_stopped, "stop: a second stop is idempotent");

    // Off duty and back on does not end the stop: only the person does.
    check(bus->set_duty("rowan", Duty::On, {}, {}, r1).ok, "stop: duty On");
    check(bus->dispatch_session(r1).delivered_messages == 0, "stop: duty On does not lift the stop");

    // The person's prompt ends it; held mail goes, in order.
    check(bus->prompted_by_person("rowan").ok && !bus->stopped("rowan"), "stop: the person's prompt ends the stop");
    const DispatchReport after = bus->dispatch_session(r1);
    check(after.delivered_messages == 3, "stop: all held mail delivered after the person's prompt");
    check(bus->delivery_status("emma", before.message_id).rfind("DELIVERED", 0) == 0 &&
          bus->delivery_status("emma", during.message_id).rfind("DELIVERED", 0) == 0,
          "stop: emma's messages delivered");
    check(!sink.delivered.empty() && sink.delivered.back().prompt.find("waiting before the stop") <
                                         sink.delivered.back().prompt.find("sent while stopped"),
          "stop: held mail keeps its order");
}

int main() {
    test_cut_replay_keeps_warning_while_a_later_driver_holds_it();
    test_cut_mail_precedes_older_waiting_mail();
    test_second_cut_mail_precedes_older_waiting_mail();
    test_failed_start_finish_commit();
    test_left_running_is_told_when_it_is_given();
    test_a_declaration_past_its_time_is_asked_about();
    test_return_summary_as_v1();
    test_a_pass_builds_no_summary_for_nothing();
    test_accepted_finish_refused_is_recorded_later();
    test_kept_finish_recorded_on_driver_exit();
    test_bus_quarantine();
    test_peer_mail_passes_held_peer_timer();
    test_due_batch_preserves_order();
    test_stop_separates_self_wakes_from_external_work();
    test_split_owner_then_size_in_one_dispatch();
    test_idle_dispatch_loads();
    test_who_pip_and_child_labels();
    test_session_page_after_id();
    test_continuing_instance_order();
    test_addressing_and_sessions();
    test_secret_scanner_gate();
    test_dynamic_redactor_hook_refuses_send_wake_board();
    test_bus_read_delivery_and_attachment_redaction();
    test_duty_availability_and_friend_notes();
    test_delayed_friend_note_uses_current_child_count();
    test_a_message_to_a_tab_has_a_reply_address();
    test_ack_identity_after_commit_retry();
    test_archive_during_delivery();
    test_archive_tells_of_unknown_mail();
    test_ai_put_back();
    test_copied_bus_restart();
    test_concurrent_queued_fifo();
    test_fifo_dispatch_behind_fault();
    test_revive_waits_behind_unconfirmed();
    test_reconcile_and_wake_failures();
    test_scheduled_list_by_due_time();
    test_wake_schedule_bounds();
    test_one_shot_restart();
    test_timer_notice_waits_for_idle();
    test_lone_overdue_wake();
    test_scheduled_and_repeating();
    test_newest_open_notes();
    test_board_cas_and_concurrency(false);
    test_board_cas_and_concurrency(true);
    test_return_summary_says_how_many_more();
    test_send_bounds_are_v1s();
    test_no_per_ai_note_or_wake_cap();
    test_store_refusals_cas_and_corruption();
    test_a9_bus_hardening_scanner_cas_relay_confirm_corrupt_fifo_lease_and_sender();
    {
        MemoryStoreBackend store;
        ManualClock clock;
        BuiltinSecretScanner scanner;
        NullWakeSink sink;
        BusEngine bus(store, clock, scanner, sink);
        check(bus.init_home("0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a4").ok, "session allocation initializes home");
        check(bus.add_ai("alpha").ok, "session allocation adds AI");
        std::uint64_t sid = 42;
        const auto refused = bus.open_session("alpha", sid, {}, "local", true,
            [](std::uint64_t, const KeyedDelta&, std::uint64_t) {
                return Status::Refused("receipt_failed", "synthetic receipt failure", "retry");
            });
        check(!refused.ok && sid == 0, "failed commit exposes no allocated ID");
        check(bus.snapshot().sessions.empty(), "failed commit leaves no bus session");
        store.inject_conflict_once();
        unsigned attempts = 0;
        const auto created = bus.open_session("alpha", sid, {}, "local", true,
            [&](std::uint64_t version, const KeyedDelta& delta, std::uint64_t id) {
                ++attempts;
                check(id == 1 && sid == 0, "candidate ID is stable through CAS retry and hidden until commit");
                return store.commit_keyed(version, delta);
            });
        check(created.ok && sid == 1 && attempts == 2, "CAS retry commits one allocated ID");
        check(bus.snapshot().sessions.size() == 1, "CAS retry creates one bus session");
    }
    test_archive_is_one_way();
    test_refused_stored_ai_names_are_reported();
    test_stopped_before_driver_handoff();
    test_stop_and_stay_stopped(false);
    test_stop_and_stay_stopped(true);
    {
        // Per-record O(1) commit + one-time legacy single-blob migration.
        MemoryStoreBackend store;
        ManualClock clock(1'796'000'000'000ull);
        BuiltinSecretScanner scanner;
        NullWakeSink sink;
        BusEngine bus(store, clock, scanner, sink);
        check(bus.init_home("0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a4").ok, "per-record: init_home");
        check(bus.add_ai("emma").ok, "per-record: add emma");
        check(bus.add_ai("rowan").ok, "per-record: add rowan");
        std::uint64_t se = 0, sr = 0;
        check(bus.open_session("emma", se, {}, "local", true).ok, "per-record: open emma");
        check(bus.open_session("rowan", sr, {}, "local", true).ok, "per-record: open rowan");
        for (int i = 0; i < 200; ++i) {
            SendRequest req;
            req.from_ai = "emma";
            req.from_session = se;
            req.to = "rowan";
            req.subject = "s-" + std::to_string(i);
            req.body = "b-" + std::to_string(i);
            check(bus.send(req).status.ok, "per-record: seed send");
        }
        SendRequest one;
        one.from_ai = "emma";
        one.from_session = se;
        one.to = "rowan";
        one.subject = "extra";
        one.body = "extra body";
        check(bus.send(one).status.ok, "per-record: 201st send");
        check(store.last_commit_puts() == 1, "per-record: 201st send puts only 1 record");
        check(store.last_commit_dels() == 0, "per-record: 201st send deletes 0 records");

        // Legacy single-blob migration
        const BusState before_mig = bus.snapshot();
        MemoryStoreBackend mig_store;
        mig_store.seed_legacy_blob(encode_state(before_mig));
        check(mig_store.has_legacy_blob(), "per-record: legacy blob seeded");
        BusEngine mig_bus(mig_store, clock, scanner, sink);
        check(mig_bus.migrate_legacy().ok, "per-record: migrate_legacy ok");
        check(!mig_store.has_legacy_blob(), "per-record: legacy blob deleted");
        check(mig_bus.snapshot().messages.size() == 201, "per-record: all 201 messages preserved");
    }
    std::printf("app_bus_test: %d checks, %d failed\n", g_checks, g_failed);
    return g_failed == 0 ? 0 : 1;
}
