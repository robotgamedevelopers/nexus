// Delivery order is send order: the committed sequence, never the wall clock (audit 06 L3).
// v1 keeps held mail in the order it was sent (src/sync/hub.h:735, "oldest held message first"), a deque in
// arrival order. v2 sorted by sent_at_ms first, so a clock that stepped back put newer mail ahead of older.
// Time is an argument (ManualClock); no sockets, no real time.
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

class RecordingSink final : public WakeSink {
public:
    std::vector<WakeDeliveryRequest> delivered;
    WakeDeliveryOutcome deliver(const WakeDeliveryRequest& req) override {
        delivered.push_back(req);
        return WakeDeliveryOutcome{WakeDeliveryOutcome::Kind::AcceptedInTurn,
                                   "vt-" + std::to_string(req.expected_attempt), {}};
    }
    ReconcileProbe probe_attempt(std::uint64_t, std::uint64_t, const std::string&) override {
        return ReconcileProbe::ConfirmedAccepted;
    }
};

constexpr std::uint64_t kStart = 1'796'000'000'000ull;

// Two messages queued for one tab; the clock steps back a minute between them. The batch is in send order.
void test_queued_batch_in_send_order_when_clock_steps_back() {
    MemoryStoreBackend store;
    ManualClock clock(kStart);
    BuiltinSecretScanner scanner;
    RecordingSink sink;
    BusEngine bus(store, clock, scanner, sink);
    check(bus.init_home("0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a4").ok, "queued: home");
    check(bus.add_ai("emma").ok && bus.add_ai("rowan").ok, "queued: roster");
    std::uint64_t from = 0, to = 0;
    check(bus.open_session("emma", from).ok && bus.open_session("rowan", to).ok, "queued: sessions");
    const auto send = [&](const char* body) {
        return bus.send(SendRequest{from, {}, "rowan." + std::to_string(to), "order", body, {}, {}});
    };
    const auto first = send("first");
    clock.set(kStart - 60'000);
    const auto second = send("second");
    check(first.status.ok && second.status.ok && first.seq < second.seq, "queued: both sent, first committed first");
    const auto rep = bus.dispatch_session(to);
    check(rep.status.ok && rep.delivered_messages == 2 && sink.delivered.size() == 1, "queued: one batch of two");
    const std::vector<std::string> expected{first.message_id, second.message_id};
    check(!sink.delivered.empty() && sink.delivered.front().message_ids == expected,
          "queued: the older message goes first though the clock stepped back");
}

// The same across a hold: the recipient is off duty, both are held, then it comes back on.
void test_held_mail_released_in_send_order_when_clock_steps_back() {
    MemoryStoreBackend store;
    ManualClock clock(kStart);
    BuiltinSecretScanner scanner;
    RecordingSink sink;
    BusEngine bus(store, clock, scanner, sink);
    check(bus.init_home("0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a4").ok, "held: home");
    check(bus.add_ai("emma").ok && bus.add_ai("rowan").ok, "held: roster");
    std::uint64_t from = 0, to = 0;
    check(bus.open_session("emma", from).ok && bus.open_session("rowan", to).ok, "held: sessions");
    check(bus.set_duty("rowan", Duty::Off).ok, "held: recipient off duty");
    const auto send = [&](const char* body) {
        return bus.send(SendRequest{from, {}, "rowan." + std::to_string(to), "order", body, {}, {}});
    };
    const auto first = send("first");
    clock.set(kStart - 60'000);
    const auto second = send("second");
    check(first.status.ok && second.status.ok && first.stage == MessageStage::Held &&
              second.stage == MessageStage::Held,
          "held: both held while off duty");
    check(bus.set_duty("rowan", Duty::On).ok, "held: recipient back on");
    const auto rep = bus.dispatch_session(to);
    check(rep.status.ok && rep.delivered_messages == 2 && sink.delivered.size() == 1, "held: one batch of two");
    const std::vector<std::string> expected{first.message_id, second.message_id};
    check(!sink.delivered.empty() && sink.delivered.front().message_ids == expected,
          "held: released mail keeps send order though the clock stepped back");
}

} // namespace

int main() {
    test_queued_batch_in_send_order_when_clock_steps_back();
    test_held_mail_released_in_send_order_when_clock_steps_back();
    std::printf("app_bus_order_test: %d checks, %d failed\n", g_checks, g_failed);
    return g_failed == 0 ? 0 : 1;
}
