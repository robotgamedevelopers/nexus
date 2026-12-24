// What one message costs the store does not grow with the messages before it (Stella's soak, 24 December: the whole
// metadata record is written at every commit). A counting backend counts the bytes of every commit while ten AIs get
// 5,000 messages from each other, 5,000 timed ones and 5,000 from the outside bus: the last hundred cost what the first
// hundred did.
#include "bus.h"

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
    constexpr int kMessages = 5000, kSample = 100;
    std::size_t first = 0, last = 0;
    for (int i = 0; i < kMessages; ++i) {
        store.reset();
        send(i);
        (void)bus.tick();
        (void)bus.dispatch_all();
        if (i < kSample) first += store.bytes;
        if (i >= kMessages - kSample) last += store.bytes;
    }
    std::printf("%s: a message costs %zu bytes at first and %zu after %d\n", what, first / kSample, last / kSample, kMessages);
    (void)std::fflush(stdout);
    // Ids and counters grow by a digit or two; nothing else may.
    check(last < first + first / 4, what);
}

void run() {
    CountingStore store;
    ManualClock clock(1'796'000'000'000ull);
    BuiltinSecretScanner scanner;
    AcceptingSink sink;
    BusEngine bus(store, clock, scanner, sink);
    const Fleet f = make_fleet(bus);
    cost("between AIs", store, bus, [&](int i) {
        SendRequest req;
        req.from_session = f.sessions[static_cast<std::size_t>(i) % f.ais.size()];
        req.to = f.ais[static_cast<std::size_t>(i + 1) % f.ais.size()];
        req.subject = "Subject";
        req.body = "A body of some words.";
        check(bus.send(req).status.ok, "bytes: sent");
        clock.advance(1000);
    });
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
}

}  // namespace

int main() {
    run();
    std::printf("app_bus_send_bytes_test: %d checks, %d failed\n", g_checks, g_failed);
    return g_failed == 0 ? 0 : 1;
}
