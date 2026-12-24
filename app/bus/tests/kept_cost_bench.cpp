// What a pass of the engine and a send cost with much mail waiting (land-wall's availability list, 24 December): ten AIs,
// one of them down with all the mail waiting for it. By hand and nightly:
//   app_bus_kept_cost_bench MESSAGES BODY_BYTES
// Prints the milliseconds of a pass (a poll of every driver, tick, dispatch) that finds nothing new and of a send to an
// AI that is up, the bytes each writes, and fails if a quiet pass writes anything.
#include "bus.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

namespace {

using namespace nexus::app::bus;

class CountingStore final : public StoreBackend {
public:
    MemoryStoreBackend inner;
    std::size_t bytes = 0;
    Status load(StoredState& out) override { return inner.load(out); }
    Status commit(std::uint64_t v, const StoredState& next) override { return inner.commit(v, next); }
    bool supports_keyed() const override { return true; }
    bool peek_keyed_version(std::uint64_t& out) const override { return inner.peek_keyed_version(out); }
    Status load_keyed(KeyedSnapshot& out) override { return inner.load_keyed(out); }
    Status commit_keyed(std::uint64_t v, const KeyedDelta& d) override {
        count(d);
        return inner.commit_keyed(v, d);
    }
    Status commit_keyed_versioned(std::uint64_t v, const KeyedDelta& d, std::uint64_t& out) override {
        count(d);
        return inner.commit_keyed_versioned(v, d, out);
    }

private:
    void count(const KeyedDelta& d) {
        bytes += d.meta_bytes.size();
        for (const auto& kv : d.msg_puts) bytes += kv.first.size() + kv.second.size();
    }
};

// One AI (session `down`) has no driver; the others take what they are given.
class Sink final : public WakeSink {
public:
    std::uint64_t down = 0;
    WakeDeliveryOutcome deliver(const WakeDeliveryRequest& req) override {
        if (req.session_id == down) return {WakeDeliveryOutcome::Kind::FailedStart, {}, "driver session offline"};
        return {WakeDeliveryOutcome::Kind::AcceptedInTurn, "vt", {}};
    }
#ifdef NEXUS_BUS_REFUSES_NOW
    std::optional<WakeDeliveryOutcome> refuses_now(std::uint64_t sid, const std::string&, bool) override {
        if (sid != down) return std::nullopt;
        return WakeDeliveryOutcome{WakeDeliveryOutcome::Kind::FailedStart, {}, "driver session offline"};
    }
#endif
    ReconcileProbe probe_attempt(std::uint64_t, std::uint64_t, const std::string&) override {
        return ReconcileProbe::ConfirmedNotAccepted;
    }
};

}  // namespace

int main(int argc, char** argv) {
    if (argc != 3) return 2;
    const int messages = std::atoi(argv[1]);
    const std::string body(static_cast<std::size_t>(std::atoll(argv[2])), 'b');
    CountingStore store;
    ManualClock clock(1'796'000'000'000ull);
    BuiltinSecretScanner scanner;
    Sink sink;
    BusEngine bus(store, clock, scanner, sink);
    if (!bus.init_home("0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a4").ok) return 1;
    std::vector<std::uint64_t> sessions(10, 0);
    for (std::size_t i = 0; i < sessions.size(); ++i) {
        const std::string name = "ai" + std::to_string(i);
        if (!bus.add_ai(name).ok || !bus.open_session(name, sessions[i], {}, "local", true).ok) return 1;
    }
    sink.down = sessions[9];
    // All of it written at once, as an earlier run of the server left it.
    {
        KeyedSnapshot snap;
        if (!store.load_keyed(snap).ok) return 1;
        BusState st = bus.snapshot();
        KeyedDelta d;
        for (int i = 0; i < messages; ++i) {
            BusMessage m;
            m.seq = st.next_seq++;
            m.id = "nx-1-" + std::to_string(i);
            m.sent_at_ms = 1'796'000'000'000ull;
            m.from_ai = "ai0";
            m.from_session = sessions[0];
            m.to_ai = m.to_address = "ai9";
            m.to_session = m.origin_session = sessions[9];
            m.subject = "Subject";
            m.body = body;
            m.stage = MessageStage::Queued;
            d.msg_puts[m.id] = encode_message(m);
        }
        d.meta_bytes = encode_meta(st);
        if (!store.commit_keyed(snap.meta_version, d).ok) return 1;
    }
    const auto pass = [&] {
        for (std::size_t i = 0; i < sessions.size(); ++i) {
            DriverSessionState st;
            st.driver_running = i != 9;
            bus.on_driver_poll(sessions[i], st);
            if (!st.driver_running) (void)bus.on_driver_exit(sessions[i]);
        }
        (void)bus.tick();
        (void)bus.dispatch_all();
    };
    const auto timed = [&](const char* what, int times, auto&& op) {
        store.bytes = 0;
        double worst = 0, total = 0;
        for (int i = 0; i < times; ++i) {
            clock.advance(5);
            const auto began = std::chrono::steady_clock::now();
            op();
            const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - began).count();
            total += ms;
            worst = std::max(worst, ms);
        }
        std::printf("%d waiting of %zu bytes: %s: %.3f ms (worst %.3f), %zu bytes written\n", messages, body.size(), what,
                    total / times, worst, store.bytes / static_cast<std::size_t>(times));
        (void)std::fflush(stdout);
        return store.bytes;
    };
    (void)timed("the first pass", 1, pass);
    const std::size_t quiet = timed("a quiet pass", 5, pass);
    (void)timed("a send between two that are up, with its pass", 5, [&] {
        SendRequest req;
        req.from_session = sessions[1];
        req.to = "ai2";
        req.subject = "Subject";
        req.body = "A few words.";
        if (!bus.send(req).status.ok) std::exit(1);
        pass();
    });
    (void)timed("a send to the one that is down, with its pass", 5, [&] {
        SendRequest req;
        req.from_session = sessions[1];
        req.to = "ai9";
        req.subject = "Subject";
        req.body = "A few words.";
        if (!bus.send(req).status.ok) std::exit(1);
        pass();
    });
    if (quiet != 0) {
        std::fprintf(stderr, "a quiet pass wrote %zu bytes\n", quiet);
        return 1;
    }
    return 0;
}
