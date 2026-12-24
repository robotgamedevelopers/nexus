// Swap row 3.1, part 3: what the bus forgets (app/bus/prune.h), checked case by case. The model and its walk are
// app/bus/models/AppBusPrune.tla and prune_walk.cpp; these are the cases a walk reaches only by chance.
#include "bus.h"
#include "prune.h"

#include <cstdio>
#include <map>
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

// Remembers every record the bus deletes.
class DeleteLog final : public StoreBackend {
public:
    MemoryStoreBackend inner;
    std::vector<std::string> msg_dels;
    Status load(StoredState& out) override { return inner.load(out); }
    Status commit(std::uint64_t v, const StoredState& next) override { return inner.commit(v, next); }
    bool supports_keyed() const override { return true; }
    bool peek_keyed_version(std::uint64_t& out) const override { return inner.peek_keyed_version(out); }
    Status load_keyed(KeyedSnapshot& out) override { return inner.load_keyed(out); }
    Status commit_keyed(std::uint64_t v, const KeyedDelta& d) override {
        msg_dels.insert(msg_dels.end(), d.msg_dels.begin(), d.msg_dels.end());
        return inner.commit_keyed(v, d);
    }
};

class Sink final : public WakeSink {
public:
    std::vector<WakeDeliveryRequest> taken;
    WakeDeliveryOutcome deliver(const WakeDeliveryRequest& req) override {
        taken.push_back(req);
        return WakeDeliveryOutcome{WakeDeliveryOutcome::Kind::DispatchedPendingConfirm, {}, {}};
    }
    ReconcileProbe probe_attempt(std::uint64_t, std::uint64_t, const std::string&) override {
        return ReconcileProbe::StillPending;
    }
};

bool stored(StoreBackend& store, const std::string& id) {
    KeyedSnapshot snap;
    return store.load_keyed(snap).ok && snap.messages.count(id) != 0;
}

// The rule on its own: only finished mail between archived sessions (or from none) goes.
void test_rule_by_stage() {
    BusState st;
    SessionEndpoint live, gone_to, gone_from;
    live.id = 1;
    gone_to.id = 2;
    gone_to.archived = true;
    gone_from.id = 3;
    gone_from.archived = true;
    st.sessions = {live, gone_to, gone_from};
    BusMessage m;
    m.to_session = 2;
    m.from_session = 3;
    const MessageStage kept[] = {MessageStage::Queued, MessageStage::Held, MessageStage::TakenPending,
                                 MessageStage::WakeFailed, MessageStage::Unknown, MessageStage::Returned};
    for (const MessageStage s : kept) {
        m.stage = s;
        check(!message_prunable(st, m), "rule: waiting, taken, failed, unknown and returned mail stays");
    }
    m.stage = MessageStage::Delivered;
    check(message_prunable(st, m), "rule: delivered mail between archived sessions goes");
    m.stage = MessageStage::Refused;
    check(message_prunable(st, m), "rule: refused mail between archived sessions goes");
    m.from_session = 0;
    check(message_prunable(st, m), "rule: finished mail from nexus to an archived session goes");
    m.from_session = 1;
    check(!message_prunable(st, m), "rule: a live sender keeps it");
    m.from_session = 3;
    m.to_session = 1;
    check(!message_prunable(st, m), "rule: a live recipient keeps it");
    m.to_session = 0;
    check(!message_prunable(st, m), "rule: mail with no session stays");
}

struct Home {
    std::uint64_t a1 = 0, a2 = 0, b1 = 0, b2 = 0;
};

Home make_home(BusEngine& bus) {
    Home h;
    check(bus.init_home("0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a4").ok, "home");
    check(bus.add_ai("a").ok && bus.add_ai("b").ok, "AIs");
    check(bus.open_session("a", h.a1, {}, "local", true).ok && bus.open_session("a", h.a2, {}, "local", true).ok &&
          bus.open_session("b", h.b1, {}, "local", true).ok && bus.open_session("b", h.b2, {}, "local", true).ok,
          "sessions");
    return h;
}

std::string send(BusEngine& bus, std::uint64_t from, const char* to) {
    SendRequest req;
    req.from_session = from;
    req.to = to;
    req.subject = "s";
    req.body = "b";
    const SendReceipt rc = bus.send(req);
    check(rc.status.ok, "send");
    return rc.message_id;
}

// Delivered mail of a closed conversation is forgotten, by name, once both its ends are closed; its delivery then
// reads as v1 reads mail of a closed conversation (Hub::busDelivery: "No message with that id").
void test_finished_mail_of_closed_conversations() {
    DeleteLog store;
    ManualClock clock;
    BuiltinSecretScanner scanner;
    Sink sink;
    BusEngine bus(store, clock, scanner, sink);
    const Home h = make_home(bus);
    const std::string id = send(bus, h.a1, "b");  // to b1, b's continuing session
    check(bus.dispatch_all() == 1, "taken");
    check(bus.confirm_vendor_turn(h.b1, sink.taken.front().expected_attempt, "vt").ok, "confirmed");
    check(bus.delivery_status("a", id).rfind("DELIVERED", 0) == 0, "delivered");
    (void)bus.tick();
    check(stored(store, id), "live sessions: delivered mail stays");
    check(bus.archive_session(h.b1).ok, "the recipient's session closed");
    (void)bus.tick();
    check(stored(store, id), "a live sender keeps delivered mail");
    check(bus.delivery_status("a", id).rfind("DELIVERED", 0) == 0, "and its delivery still answers");
    const std::string waiting = send(bus, h.a2, "b");  // to b2 now; it waits
    check(bus.archive_session(h.a1).ok, "the sender's session closed");
    store.msg_dels.clear();
    (void)bus.tick();
    check(!stored(store, id), "finished mail between closed sessions is pruned");
    check(store.msg_dels.size() == 1 && store.msg_dels.front() == id, "the prune deletes exactly the record it named");
    check(bus.delivery_status("a", id).empty(), "a pruned message answers as v1's closed conversation: no such message");
    check(stored(store, waiting), "mail still waiting is never pruned");
}

// Waiting mail of a closed session moves on and stays; taken mail of a closed session stays until confirmed.
void test_taken_mail_of_closed_session_stays() {
    DeleteLog store;
    ManualClock clock;
    BuiltinSecretScanner scanner;
    Sink sink;
    BusEngine bus(store, clock, scanner, sink);
    const Home h = make_home(bus);
    const std::string id = send(bus, h.a1, "b");
    check(bus.dispatch_all() == 1, "taken");
    check(bus.archive_session(h.b1).ok && bus.archive_session(h.a1).ok, "both ends closed while it is taken");
    for (int i = 0; i < 3; ++i) (void)bus.tick();
    check(stored(store, id), "taken mail of closed sessions is not pruned");
    check(bus.confirm_vendor_turn(h.b1, sink.taken.front().expected_attempt, "vt").ok, "confirmed after the close");
    (void)bus.tick();
    check(!stored(store, id), "once delivered, it is pruned");
}

// A one-shot wake keeps its fired mark while its occurrence waits, so it never fires twice; once given and swept,
// its mark goes. A repeating timer keeps only the mark of the occurrence it waits on.
void test_fired_marks() {
    MemoryStoreBackend store;
    ManualClock clock;
    BuiltinSecretScanner scanner;
    Sink sink;
    BusEngine bus(store, clock, scanner, sink);
    const Home h = make_home(bus);
    ScheduleRequest once;
    once.from_session = h.a1;
    once.author_ai = "a";
    once.to = "a";
    once.subject = "once";
    once.body = "b";
    once.in = "5m";
    const ScheduleReceipt w = bus.schedule(once);
    check(w.status.ok, "one-shot set");
    clock.advance(5 * 60000);
    check(bus.tick() == 1, "one-shot fires");
    for (int i = 0; i < 5; ++i) {
        clock.advance(5 * 60000);
        check(bus.tick() == 0, "a waiting one-shot never fires again");
    }
    check(bus.snapshot().fired_occurrences.size() == 1, "its mark stays while it waits");
    check(bus.dispatch_all() == 1, "the occurrence is taken");
    check(bus.confirm_vendor_turn(sink.taken.back().session_id, sink.taken.back().expected_attempt, "vt").ok,
          "and given");
    (void)bus.tick();
    const BusState st = bus.snapshot();
    check(st.wakes.empty() && st.fired_occurrences.empty(), "given and swept, its mark is forgotten");

    ScheduleRequest every = once;
    every.subject = "every";
    every.in.clear();
    every.every = "5m";
    every.key = "beat";
    const ScheduleReceipt timer = bus.schedule(every);
    check(timer.status.ok, "timer set");
    // Every occurrence id given to a turn, and how often: none may be given twice, though its mark is forgotten.
    std::map<std::string, int> given;
    std::size_t fired = 0;
    std::size_t taken_before = sink.taken.size();
    for (int i = 0; i < 24; ++i) {
        clock.advance(5 * 60000);
        fired += bus.tick();
        // Every third period the turn is slow: the occurrence waits across a tick, and the timer moves on.
        if (i % 3 == 2) continue;
        if (bus.dispatch_all() > 0) {
            const WakeDeliveryRequest& req = sink.taken.back();
            check(bus.confirm_vendor_turn(req.session_id, req.expected_attempt, "vt").ok, "timer occurrence given");
            for (const auto& id : req.message_ids) ++given[id];
        }
        const BusState now = bus.snapshot();
        check(now.fired_occurrences.size() <= 1, "a timer keeps at most the mark of its last occurrence");
        for (const auto& occ : now.fired_occurrences) {
            check(occ.rfind(timer.id + "@", 0) == 0, "the only mark left is the timer's");
        }
    }
    // The last occurrence may still wait: give it.
    if (bus.dispatch_all() > 0) {
        const WakeDeliveryRequest& req = sink.taken.back();
        check(bus.confirm_vendor_turn(req.session_id, req.expected_attempt, "vt").ok, "last occurrence given");
        for (const auto& id : req.message_ids) ++given[id];
    }
    check(sink.taken.size() > taken_before, "the timer's occurrences reach turns");
    std::size_t total = 0;
    for (const auto& [id, n] : given) {
        check(n == 1, "no occurrence id is given to a turn twice");
        check(id.rfind(timer.id + "@", 0) == 0, "only the timer's occurrences are given");
        total += static_cast<std::size_t>(n);
    }
    check(total == fired, "every occurrence fired is given exactly once");
    check(fired >= 12, "the timer keeps firing as its marks are forgotten");
}

// A record the bus cannot read is never pruned: a prune deletes only what it decoded and named (row 3.5 sets such
// records aside; whatever key it keeps them under, the bus's prune never names them).
void test_unreadable_record_survives() {
    DeleteLog store;
    ManualClock clock;
    BuiltinSecretScanner scanner;
    Sink sink;
    BusEngine bus(store, clock, scanner, sink);
    const Home h = make_home(bus);
    const std::string id = send(bus, h.a1, "b");
    check(bus.dispatch_all() == 1, "taken");
    check(bus.confirm_vendor_turn(h.b1, sink.taken.front().expected_attempt, "vt").ok, "delivered");
    check(bus.archive_session(h.b1).ok && bus.archive_session(h.a1).ok, "both ends closed");
    KeyedSnapshot snap;
    check(store.inner.load_keyed(snap).ok, "snapshot");
    KeyedDelta bad;
    bad.meta_bytes = snap.meta_bytes;
    bad.msg_puts["nx-9-set-aside"] = "not a bus record";
    check(store.inner.commit_keyed(snap.meta_version, bad).ok, "an unreadable record is stored");
    store.msg_dels.clear();
    (void)bus.tick();
    KeyedSnapshot after;
    check(store.inner.load_keyed(after).ok, "snapshot after");
    check(after.messages.count("nx-9-set-aside") == 1 && after.messages.at("nx-9-set-aside") == "not a bus record",
          "the unreadable record survives a prune, byte for byte");
    for (const auto& del : store.msg_dels) check(del != "nx-9-set-aside", "the prune never names it");
    (void)id;
}

// A set-aside record (#2193) that a later load revives, already finished between closed sessions, is pruned with
// its quarantine copy: the copy kept, every load would revive it and the prune take it again.
void test_revived_finished_record_goes_with_its_copy() {
    DeleteLog store;
    ManualClock clock;
    BuiltinSecretScanner scanner;
    Sink sink;
    BusEngine bus(store, clock, scanner, sink);
    const Home h = make_home(bus);
    const std::string id = send(bus, h.a1, "b");
    check(bus.dispatch_all() == 1, "revived: taken");
    check(bus.confirm_vendor_turn(h.b1, sink.taken.front().expected_attempt, "vt").ok, "revived: delivered");
    check(bus.archive_session(h.b1).ok && bus.archive_session(h.a1).ok, "revived: both ends closed");
    // Set it aside by hand, as an earlier build that could not read it would have.
    KeyedSnapshot snap;
    check(store.inner.load_keyed(snap).ok && snap.messages.count(id) == 1, "revived: the record is stored");
    KeyedDelta aside;
    aside.meta_bytes = snap.meta_bytes;
    aside.msg_dels.push_back(id);
    aside.quarantine_puts["msg/" + id] = snap.messages.at(id);
    aside.aside_owed_puts["msg/" + id] = "newer";
    check(store.inner.commit_keyed(snap.meta_version, aside).ok, "revived: moved into bus.quarantine");

    (void)bus.tick();
    KeyedSnapshot after;
    check(store.inner.load_keyed(after).ok, "revived: snapshot after the tick");
    check(after.messages.count(id) == 0, "revived: the revived, finished record is pruned");
    check(after.quarantine.count("msg/" + id) == 0, "revived: and its quarantine copy goes with it");
    check(after.aside_owed.count("msg/" + id) == 0, "revived: and no notice is owed for it");
    store.msg_dels.clear();
    (void)bus.tick();
    KeyedSnapshot again;
    check(store.inner.load_keyed(again).ok && again.messages.count(id) == 0 && again.quarantine.empty(),
          "revived: the next tick revives nothing");
    check(store.msg_dels.empty(), "revived: and prunes nothing again");
}

// A wake that fired and whose record is then set aside (a build that cannot read it, ticking meanwhile) does not fire
// again when a build that can read it brings it back: its mark was kept.
void test_wake_set_aside_keeps_its_mark() {
    DeleteLog store;
    ManualClock clock;
    BuiltinSecretScanner scanner;
    Sink sink;
    BusEngine bus(store, clock, scanner, sink);
    const Home h = make_home(bus);
    ScheduleRequest req;
    req.from_session = h.a1;
    req.author_ai = "a";
    req.to = "a";
    req.subject = "once";
    req.body = "self";
    req.in = "5m";
    const ScheduleReceipt rc = bus.schedule(req);
    check(rc.status.ok, "aside wake: set");
    clock.advance(5ull * 60 * 1000);
    check(bus.tick() == 1, "aside wake: it fires");

    KeyedSnapshot snap;
    check(store.inner.load_keyed(snap).ok && snap.wakes.count(rc.id) == 1, "aside wake: its record is stored");
    const std::string own = snap.wakes.at(rc.id);
    std::string newer = own;
    check(newer.rfind("NXBUS\t2\n", 0) == 0, "aside wake: this build's header");
    newer.replace(6, 1, "3");
    KeyedDelta plant;
    plant.meta_bytes = snap.meta_bytes;
    plant.wake_puts[rc.id] = newer;
    check(store.inner.commit_keyed(snap.meta_version, plant).ok, "aside wake: a newer build's record");
    check(bus.tick() == 0, "aside wake: set aside, it does not fire");
    check(bus.dispatch_all() == 1 && !sink.taken.empty(), "aside wake: its occurrence is taken");
    check(bus.confirm_vendor_turn(h.a1, sink.taken.back().expected_attempt, "vt").ok, "aside wake: and given");
    clock.advance(60 * 1000);
    check(bus.tick() == 0, "aside wake: nothing more fires");

    check(store.inner.load_keyed(snap).ok && snap.quarantine.count("wake/" + rc.id) == 1, "aside wake: in quarantine");
    KeyedDelta readable;
    readable.meta_bytes = snap.meta_bytes;
    readable.quarantine_puts["wake/" + rc.id] = own;
    check(store.inner.commit_keyed(snap.meta_version, readable).ok, "aside wake: readable again");
    check(bus.tick() == 0, "aside wake: back, it does not fire a second time");
    check(bus.dispatch_all() == 0, "aside wake: and nothing is given again");
    const BusState st = bus.snapshot();
    check(st.wakes.empty() && st.quarantined.empty(), "aside wake: spent, it is swept");
    (void)bus.tick();
    check(bus.snapshot().fired_occurrences.empty(), "aside wake: and then its mark goes");
}

} // namespace

int main() {
    test_rule_by_stage();
    test_finished_mail_of_closed_conversations();
    test_taken_mail_of_closed_session_stays();
    test_fired_marks();
    test_unreadable_record_survives();
    test_revived_finished_record_goes_with_its_copy();
    test_wake_set_aside_keeps_its_mark();
    std::printf("%d checks, %d failed\n", g_checks, g_failed);
    return g_failed == 0 ? 0 : 1;
}
