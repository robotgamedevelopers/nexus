// What one message costs the store does not grow with the messages before it (Stella's soak, 24 December: the whole
// metadata record is written at every commit). A counting backend counts the bytes of every commit while ten AIs get
// 1,000 messages from each other, 1,000 timed ones and 1,000 from the outside bus: the last hundred cost what the first
// hundred did. By hand with the number as its argument: 5000 takes minutes, as each commit still reads every message.
#include "bus.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <set>
#include <string>
#include <vector>

namespace {

using namespace nexus::app::bus;

int g_messages = 1000;
int g_checks = 0;
int g_failed = 0;

void check(bool cond, const char* msg) {
    ++g_checks;
    if (!cond) {
        ++g_failed;
        std::fprintf(stderr, "CHECK FAILED: %s\n", msg);
    }
}

// Every write the bus asks of its store, counted with the bytes it would put on disk.
class CountingStore final : public StoreBackend {
public:
    MemoryStoreBackend inner;
    std::size_t writes = 0;
    std::size_t bytes = 0;

    void reset() {
        writes = 0;
        bytes = 0;
    }
    void set_legacy_mode(bool on) { inner.set_legacy_mode(on); }

    Status load(StoredState& out) override { return inner.load(out); }
    Status commit(std::uint64_t v, const StoredState& next) override {
        ++writes;
        bytes += next.encoded_bytes.size();
        return inner.commit(v, next);
    }
    bool supports_keyed() const override { return inner.supports_keyed(); }
    bool peek_keyed_version(std::uint64_t& out) const override { return inner.peek_keyed_version(out); }
    Status load_keyed(KeyedSnapshot& out) override { return inner.load_keyed(out); }
    // The version each commit made, so that the bus keeps what it wrote decoded, as over the engine's store.
    Status commit_keyed_versioned(std::uint64_t v, const KeyedDelta& d, std::uint64_t& out) override {
        const Status st = commit_keyed(v, d);
        if (!st.ok || !inner.peek_keyed_version(out)) out = 0;
        return st;
    }
    Status commit_keyed(std::uint64_t v, const KeyedDelta& d) override {
        ++writes;
        bytes += d.meta_bytes.size();
        for (const auto& kv : d.msg_puts) bytes += kv.first.size() + kv.second.size();
        for (const auto& kv : d.wake_puts) bytes += kv.first.size() + kv.second.size();
        for (const auto& kv : d.board_puts) bytes += kv.first.size() + kv.second.size();
        for (const auto& id : d.seen_puts) bytes += id.size();
        for (const auto& id : d.msg_dels) bytes += id.size();
        for (const auto& id : d.wake_dels) bytes += id.size();
        for (const auto& id : d.board_dels) bytes += id.size();
        return inner.commit_keyed(v, d);
    }
};

class AcceptingSink final : public WakeSink {
public:
    std::size_t delivered = 0;
    WakeDeliveryOutcome deliver(const WakeDeliveryRequest& req) override {
        ++delivered;
        return WakeDeliveryOutcome{WakeDeliveryOutcome::Kind::AcceptedInTurn,
                                   "vt-" + std::to_string(req.expected_attempt), {}};
    }
    ReconcileProbe probe_attempt(std::uint64_t, std::uint64_t, const std::string&) override {
        return ReconcileProbe::ConfirmedAccepted;
    }
};

constexpr int kAis = 10;

struct Fleet {
    std::vector<std::string> ais;
    std::vector<std::uint64_t> sessions;
};

Fleet make_fleet(BusEngine& bus) {
    Fleet f;
    check(bus.init_home("0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a4").ok, "bytes: home");
    for (int i = 0; i < kAis; ++i) {
        const std::string name = "ai" + std::to_string(i);
        check(bus.add_ai(name).ok, "bytes: add AI");
        std::uint64_t sid = 0;
        check(bus.open_session(name, sid, {}, "local", true).ok, "bytes: open session");
        f.ais.push_back(name);
        f.sessions.push_back(sid);
    }
    return f;
}

template <class Send>
void cost(const char* what, CountingStore& store, BusEngine& bus, Send&& send) {
    constexpr int kSample = 100;
    std::size_t first = 0, last = 0;
    for (int i = 0; i < g_messages; ++i) {
        store.reset();
        send(i);
        (void)bus.tick();
        (void)bus.dispatch_all();
        if (i < kSample) first += store.bytes;
        if (i >= g_messages - kSample) last += store.bytes;
    }
    std::printf("%s: a message costs %zu bytes at first and %zu after %d\n", what, first / kSample, last / kSample, g_messages);
    (void)std::fflush(stdout);
    // Ids and counters grow by a digit or two; nothing else may.
    check(last < first + first / 4, what);
}

template <class Kind>
void on_a_new_bus(Kind&& kind) {
    CountingStore store;
    ManualClock clock(1'796'000'000'000ull);
    BuiltinSecretScanner scanner;
    AcceptingSink sink;
    BusEngine bus(store, clock, scanner, sink);
    const Fleet f = make_fleet(bus);
    kind(store, clock, bus, f);
}

void run() {
    on_a_new_bus([](CountingStore& store, ManualClock& clock, BusEngine& bus, const Fleet& f) {
    cost("between AIs", store, bus, [&](int i) {
        SendRequest req;
        req.from_session = f.sessions[static_cast<std::size_t>(i) % f.ais.size()];
        req.to = f.ais[static_cast<std::size_t>(i + 1) % f.ais.size()];
        req.subject = "Subject";
        req.body = "A body of some words.";
        check(bus.send(req).status.ok, "bytes: sent");
        clock.advance(1000);
    });
    });
    on_a_new_bus([](CountingStore& store, ManualClock& clock, BusEngine& bus, const Fleet& f) {
    cost("timed", store, bus, [&](int i) {
        ScheduleRequest req;
        req.from_session = f.sessions[static_cast<std::size_t>(i) % f.ais.size()];
        req.author_ai = f.ais[static_cast<std::size_t>(i) % f.ais.size()];
        req.to = req.author_ai;
        req.subject = "Subject";
        req.body = "A body of some words.";
        req.in = "1m";
        check(bus.schedule(req).status.ok, "bytes: scheduled");
        clock.advance(60000);
    });
    });
    on_a_new_bus([](CountingStore& store, ManualClock& clock, BusEngine& bus, const Fleet& f) {
    cost("from the outside bus", store, bus, [&](int i) {
        BridgeReceiveRequest req;
        req.stream_name = "nexus/" + f.ais[static_cast<std::size_t>(i) % f.ais.size()];
        req.upstream_id = std::to_string(1'796'000'000'000ull + static_cast<std::uint64_t>(i)) + "-0";
        req.sender_name = "outside";
        req.subject = "Subject";
        req.body = "A body of some words.";
        check(bus.receive_bridge(req).status.ok, "bytes: received");
        clock.advance(1000);
    });
    });
}

// A store from before bus.seen has the ids in its meta record. They are known at once, have records after the next
// commit, and are known still after it and after a restart.
void ids_in_an_older_meta_are_kept() {
    CountingStore store;
    ManualClock clock(1'796'000'000'000ull);
    BuiltinSecretScanner scanner;
    AcceptingSink sink;
    BridgeReceiveRequest req;
    req.sender_name = "outside";
    req.subject = "Subject";
    req.body = "Words.";
    const auto duplicate = [&](BusEngine& bus, const char* id) {
        req.upstream_id = id;
        const auto rc = bus.receive_bridge(req);
        return rc.status.ok && rc.status_line.rfind("DUPLICATE", 0) == 0;
    };
    {
        BusEngine bus(store, clock, scanner, sink);
        const Fleet f = make_fleet(bus);
        req.stream_name = "nexus/" + f.ais[0];
        BusState old = bus.snapshot();
        old.seen_upstream_ids = std::set<std::string>{"1-0", "2-0"};
        KeyedSnapshot snap;
        check(store.load_keyed(snap).ok, "older meta: read");
        KeyedDelta plant;
        plant.meta_bytes = encode_state(old);  // no messages: the meta as it was, SEEN and all
        check(old.messages.empty() && store.commit_keyed(snap.meta_version, plant).ok, "older meta: planted");
    }
    BusEngine bus(store, clock, scanner, sink);
    check(duplicate(bus, "1-0"), "older meta: its ids are known");
    check(!duplicate(bus, "3-0"), "older meta: a new id is taken");
    KeyedSnapshot snap;
    check(store.load_keyed(snap).ok && snap.seen == std::set<std::string>{"1-0", "2-0", "3-0"}, "older meta: each id has its record");
    check(!duplicate(bus, "4-0") && duplicate(bus, "2-0") && duplicate(bus, "3-0"), "older meta: known after two commits");
    BusEngine again(store, clock, scanner, sink);
    check(duplicate(again, "2-0") && duplicate(again, "4-0") && !duplicate(again, "5-0"), "older meta: known after a restart");
    // A commit that conflicts is made again from the store, and the id is recorded once.
    store.inner.inject_conflict_once();
    check(!duplicate(again, "6-0") && duplicate(again, "6-0"), "conflict: the id is recorded by the commit that lands");

    // A bus still in one record: its ids move with it.
    BusState legacy = again.snapshot();
    MemoryStoreBackend single;
    single.seed_legacy_blob(encode_state(legacy));
    BusEngine moved(single, clock, scanner, sink);
    check(moved.migrate_legacy().ok && single.load_keyed(snap).ok && snap.seen.count("1-0") == 1 && snap.seen.size() == 6,
          "one record: every id has its own after the move");
    check(duplicate(moved, "1-0") && duplicate(moved, "6-0") && !duplicate(moved, "7-0"), "one record: known after the move");
}

}  // namespace

int main(int argc, char** argv) {
    if (argc > 1) g_messages = std::max(200, std::atoi(argv[1]));
    ids_in_an_older_meta_are_kept();
    run();
    std::printf("app_bus_send_bytes_test: %d checks, %d failed\n", g_checks, g_failed);
    return g_failed == 0 ? 0 : 1;
}
