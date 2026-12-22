// Swap row 3.1 (t-sp-bus-idle), part 1: the bus writes only when something changed.
//
// The engine ticks the bus on every heartbeat and every window message, and in SSP mode every few
// milliseconds (app/engine/engine.cpp tick_bus): for each session it reports the driver's poll, calls
// on_driver_exit for every driver that is down, then tick() and dispatch_all(). Before this row each of those
// calls committed the whole bus meta record, changed or not (audit 2026-12-22, 06 C1). Here a counting
// backend counts every commit and the bytes it carries across 1,000 idle ticks spread over one minute of
// time given as an argument (a ManualClock): with nothing to do the bus writes nothing.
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
constexpr int kIdleTicks = 1000;
constexpr std::uint64_t kIdleMinuteMs = 60000;

struct Fleet {
    std::vector<std::string> ais;
    std::vector<std::uint64_t> sessions;
};

Fleet make_fleet(BusEngine& bus) {
    Fleet f;
    check(bus.init_home("0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a4").ok, "idle: home");
    for (int i = 0; i < kAis; ++i) {
        const std::string name = "ai" + std::to_string(i);
        check(bus.add_ai(name).ok, "idle: add AI");
        std::uint64_t sid = 0;
        check(bus.open_session(name, sid, {}, "local", true).ok, "idle: open session");
        f.ais.push_back(name);
        f.sessions.push_back(sid);
    }
    return f;
}

// One engine tick as tick_bus makes it: a poll per session (every third driver is down, so it is told its
// driver exited, as the engine does on every poll of a down driver), then the timers, then dispatch.
void engine_tick(BusEngine& bus, const Fleet& f) {
    for (std::size_t i = 0; i < f.sessions.size(); ++i) {
        DriverSessionState st;
        st.driver_running = (i % 3) != 0;
        bus.on_driver_poll(f.sessions[i], st);
        if (!st.driver_running) (void)bus.on_driver_exit(f.sessions[i]);
    }
    (void)bus.tick();
    (void)bus.dispatch_all();
}

// Runs kIdleTicks engine ticks spread over one minute of the given clock; answers the writes they made.
std::size_t idle_minute(BusEngine& bus, ManualClock& clock, CountingStore& store, const Fleet& f,
                        const char* label) {
    store.reset();
    for (int t = 0; t < kIdleTicks; ++t) {
        clock.advance(kIdleMinuteMs / kIdleTicks);
        engine_tick(bus, f);
    }
    std::printf("%s: %d AIs, %d ticks in one minute: %zu store writes, %zu bytes\n", label, kAis, kIdleTicks,
                store.writes, store.bytes);
    return store.writes;
}

void test_idle_minute_writes_nothing(bool legacy) {
    CountingStore store;
    store.set_legacy_mode(legacy);
    ManualClock clock(1'796'000'000'000ull);
    BuiltinSecretScanner scanner;
    AcceptingSink sink;
    BusEngine bus(store, clock, scanner, sink);
    const Fleet f = make_fleet(bus);
    // A future timer each: it is stored, not yet due, and must not be rewritten while it waits.
    for (std::size_t i = 0; i < f.ais.size(); ++i) {
        ScheduleRequest req;
        req.from_session = f.sessions[i];
        req.author_ai = f.ais[i];
        req.to = f.ais[i];
        req.subject = "later";
        req.body = "a wake an hour out";
        req.in = "1h";
        check(bus.schedule(req).status.ok, "idle: future timer set");
    }
    engine_tick(bus, f);  // Settle: the first polls record each driver's state.

    const char* label = legacy ? "idle minute, single-record store" : "idle minute, keyed store";
    check(idle_minute(bus, clock, store, f, label) == 0, "idle: 1,000 idle ticks write nothing");

    // The counter is live: a real change writes.
    SendRequest req;
    req.from_session = f.sessions[1];
    req.to = f.ais[2];
    req.subject = "hello";
    req.body = "one message";
    store.reset();
    check(bus.send(req).status.ok, "idle: send after idle");
    check(store.writes > 0, "idle: a send writes");
    store.reset();
    engine_tick(bus, f);
    check(sink.delivered == 1, "idle: the message is delivered on the next tick");
    check(store.writes > 0, "idle: a delivery writes");
    // Delivered history does not make later idle ticks write.
    check(idle_minute(bus, clock, store, f, "idle minute after one delivery") == 0,
          "idle: delivered history writes nothing while idle");

    // The timers come due: firing writes, the idle ticks after it do not.
    clock.advance(60 * 60000);
    store.reset();
    engine_tick(bus, f);
    check(store.writes > 0, "idle: due timers write when they fire");
}

// Mail held for an off-duty AI is re-examined on every tick (release_held_if_ready, and dispatch leaves its
// fast path whenever anything is held). While nothing about the hold changes, that writes nothing either.
void test_held_mail_idle_writes_nothing() {
    CountingStore store;
    ManualClock clock(1'796'000'000'000ull);
    BuiltinSecretScanner scanner;
    AcceptingSink sink;
    BusEngine bus(store, clock, scanner, sink);
    const Fleet f = make_fleet(bus);
    check(bus.set_duty(f.ais[4], Duty::Off, {}, "away", f.sessions[4]).ok, "held: ai4 goes off duty");
    SendRequest req;
    req.from_session = f.sessions[1];
    req.to = f.ais[4];
    req.subject = "while you are off";
    req.body = "held until you are back";
    const SendReceipt rc = bus.send(req);
    check(rc.status.ok, "held: send to an off-duty AI");
    engine_tick(bus, f);
    check(sink.delivered == 0, "held: nothing is delivered while off duty");
    check(idle_minute(bus, clock, store, f, "idle minute, one message held off duty") == 0,
          "held: held mail writes nothing while its hold stands");
    check(bus.set_duty(f.ais[4], Duty::On, {}, {}, f.sessions[4]).ok, "held: ai4 back on duty");
    engine_tick(bus, f);
    check(sink.delivered == 1, "held: back on duty, the held message is delivered");
}

} // namespace

int main() {
    test_idle_minute_writes_nothing(false);
    test_idle_minute_writes_nothing(true);
    test_held_mail_idle_writes_nothing();
    std::printf("%d checks, %d failed\n", g_checks, g_failed);
    return g_failed == 0 ? 0 : 1;
}
