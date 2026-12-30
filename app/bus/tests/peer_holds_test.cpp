// The bus's half of roadmap row 2.6 (t-sp-peer-start): its holds fed from driver state, and a next-attempt time.
//
//   * A sink that says when to try again (WakeDeliveryOutcome::retry_at_ms) is not called, and nothing is taken or
//     written, before that time; new mail for the session is tried at once whatever the sink said, and the batch says
//     it holds new mail (WakeDeliveryRequest::new_mail), which a WakeFailed retry alone does not.
//   * BusEngine::set_driver_holds: an AI's signed-out or out-of-credits hold holds its waiting mail with v1's words
//     (src/sync/hub.cpp:2091-2095, :2101-2103) and makes no attempt; the same holds again write nothing; the hold's
//     end gives the mail.
//
// No real time, no sockets: a ManualClock and the in-memory store.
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

class Sink final : public WakeSink {
public:
    WakeDeliveryOutcome::Kind kind = WakeDeliveryOutcome::Kind::AcceptedInTurn;
    std::uint64_t retry_at_ms = 0;
    std::vector<WakeDeliveryRequest> calls;

    WakeDeliveryOutcome deliver(const WakeDeliveryRequest& req) override {
        calls.push_back(req);
        WakeDeliveryOutcome out;
        out.kind = kind;
        out.retry_at_ms = retry_at_ms;
        if (kind == WakeDeliveryOutcome::Kind::AcceptedInTurn) out.vendor_turn_id = "vt-" + std::to_string(req.expected_attempt);
        if (kind == WakeDeliveryOutcome::Kind::FailedStart) out.detail = "ada's driver could not be started for it";
        return out;
    }
    ReconcileProbe probe_attempt(std::uint64_t, std::uint64_t, const std::string&) override {
        return ReconcileProbe::ConfirmedNotAccepted;
    }
};

struct Rig {
    MemoryStoreBackend store;
    ManualClock clock{1'796'140'800'000ULL};  // 2026-12-01T16:00:00Z, synthetic
    BuiltinSecretScanner scanner;
    Sink sink;
    BusEngine bus{store, clock, scanner, sink};
    std::uint64_t bo = 0, ada = 0;
    Rig() {
        check(bus.init_home("0193a6f2-4c1e-7d3b-9a52-00000000a2e7").ok, "rig: home");
        check(bus.add_ai("bo").ok && bus.add_ai("ada").ok, "rig: AIs");
        check(bus.open_session("bo", bo).ok && bus.open_session("ada", ada).ok, "rig: sessions");
    }
    std::string send(const std::string& body) {
        const SendReceipt rc = bus.send(SendRequest{bo, {}, "ada", "Results", body, {}, {}});
        check(rc.status.ok, "rig: send");
        return rc.message_id;
    }
    MessageStage stage(const std::string& id) {
        for (const auto& m : bus.messages_for_session(ada))
            if (m.id == id) return m.stage;
        return MessageStage::Refused;
    }
};

// A retry time: no call, no take and no write before it; the next pass after it tries again.
void retry_time_is_kept() {
    Rig g;
    g.sink.kind = WakeDeliveryOutcome::Kind::FailedStart;
    g.sink.retry_at_ms = g.clock.now_ms() + 60'000;
    const std::string id = g.send("first");
    (void)g.bus.dispatch_session(g.ada);
    check(g.sink.calls.size() == 1 && g.stage(id) == MessageStage::WakeFailed, "retry: the first attempt fails");
    const std::uint64_t attempts = g.bus.snapshot().next_attempt;
    const std::uint64_t commits = g.store.commit_count();
    for (int i = 0; i < 5; ++i) {
        g.clock.advance(10'000);
        (void)g.bus.dispatch_session(g.ada);
        (void)g.bus.dispatch_all();
    }
    check(g.sink.calls.size() == 1, "retry: no call before the retry time");
    check(g.bus.snapshot().next_attempt == attempts, "retry: no attempt taken before the retry time");
    check(g.store.commit_count() == commits, "retry: nothing written before the retry time");
    g.clock.advance(10'001);
    g.sink.kind = WakeDeliveryOutcome::Kind::AcceptedInTurn;
    g.sink.retry_at_ms = 0;
    (void)g.bus.dispatch_session(g.ada);
    check(g.sink.calls.size() == 2 && g.stage(id) == MessageStage::Delivered, "retry: tried again once the time passed");
    check(!g.sink.calls.back().new_mail, "retry: a WakeFailed retry alone is no new mail");
}

// Not until new mail: however long, nothing; new mail goes at once, with the old one first, as new mail.
void new_mail_tries_again() {
    Rig g;
    g.sink.kind = WakeDeliveryOutcome::Kind::FailedStart;
    g.sink.retry_at_ms = kRetryOnNewMail;
    const std::string first = g.send("first");
    (void)g.bus.dispatch_session(g.ada);
    check(g.sink.calls.size() == 1 && g.sink.calls[0].new_mail, "new mail: the first attempt is new mail");
    for (int i = 0; i < 6; ++i) {
        g.clock.advance(10ULL * 60'000);
        (void)g.bus.dispatch_all();
    }
    check(g.sink.calls.size() == 1, "new mail: nothing tried in an hour");
    g.sink.kind = WakeDeliveryOutcome::Kind::AcceptedInTurn;
    g.sink.retry_at_ms = 0;
    const std::string second = g.send("second");
    (void)g.bus.dispatch_session(g.ada);
    check(g.sink.calls.size() == 2 && g.sink.calls[1].new_mail, "new mail: the next message is tried at once");
    const auto& ids = g.sink.calls[1].message_ids;
    check(ids.size() == 2 && ids[0] == first && ids[1] == second, "new mail: both go, oldest first");
    check(g.stage(first) == MessageStage::Delivered && g.stage(second) == MessageStage::Delivered, "new mail: delivered");
}

// A timed message is new mail too, whoever set it: it goes at once, and the one whose wake failed goes with it.
void a_timed_message_tries_again() {
    for (const bool own : {false, true}) {
        Rig g;
        g.sink.kind = WakeDeliveryOutcome::Kind::FailedStart;
        g.sink.retry_at_ms = kRetryOnNewMail;
        const std::string first = g.send("first");
        (void)g.bus.dispatch_session(g.ada);
        check(g.sink.calls.size() == 1 && g.stage(first) == MessageStage::WakeFailed, "timed: the first attempt fails");
        check(g.bus.schedule(ScheduleRequest{own ? g.ada : g.bo, own ? "ada" : "bo", "ada", "Later", "look again", "", "10m", "", ""})
                  .status.ok,
              "timed: set");
        g.clock.advance(5ULL * 60'000);
        (void)g.bus.tick();
        (void)g.bus.dispatch_all();
        check(g.sink.calls.size() == 1, "timed: nothing is tried before it is due");
        g.sink.kind = WakeDeliveryOutcome::Kind::AcceptedInTurn;
        g.sink.retry_at_ms = 0;
        g.clock.advance(5ULL * 60'000);
        check(g.bus.tick() == 1, "timed: it fires");
        (void)g.bus.dispatch_session(g.ada);
        check(g.sink.calls.size() == 2 && g.sink.calls.back().new_mail, "timed: tried at once, as new mail");
        check(g.stage(first) == MessageStage::Delivered, "timed: the one that waited goes with it");
    }
}

// The driver-fed holds: held with v1's words, no attempt, no write when unchanged, given when the hold ends.
void driver_holds() {
    Rig g;
    g.sink.kind = WakeDeliveryOutcome::Kind::AcceptedInTurn;
    DriverHolds out;
    out.signed_out = true;
    out.account = "acct-ada";
    check(g.bus.set_driver_holds("ada", out), "holds: a change is taken");
    const std::string id = g.send("while signed out");
    (void)g.bus.dispatch_session(g.ada);
    check(g.sink.calls.empty() && g.stage(id) == MessageStage::Held, "holds: signed out holds the message, no attempt");
    const std::string d = g.bus.delivery_status("bo", id);
    check(d.find(": nexus holds it. ada's account acct-ada is signed out; nexus gives it to ada when it is signed in.") !=
              std::string::npos,
          "holds: v1's words for signed out");
    const std::uint64_t commits = g.store.commit_count();
    check(!g.bus.set_driver_holds("ada", out), "holds: the same holds are no change");
    check(g.store.commit_count() == commits, "holds: the same holds write nothing");

    DriverHolds credits;
    credits.out_of_credits = true;
    credits.until_s = g.clock.now_ms() / 1000 + 1800;
    check(g.bus.set_driver_holds("ada", credits), "holds: signed in, out of credits now");
    (void)g.bus.dispatch_session(g.ada);
    check(g.sink.calls.empty() && g.stage(id) == MessageStage::Held, "holds: out of credits still holds it");
    check(g.bus.delivery_status("bo", id).find("ada's account is out of credits until its reset time, or its provider "
                                               "asked it to wait after a rate limit; nexus gives it to ada then.") !=
              std::string::npos,
          "holds: v1's words for out of credits");

    check(g.bus.set_driver_holds("ada", DriverHolds{}), "holds: the hold ends");
    (void)g.bus.dispatch_session(g.ada);
    check(g.sink.calls.size() == 1 && g.stage(id) == MessageStage::Delivered, "holds: given once the hold ends");
}

// A hold fed while a message already waits (Queued or WakeFailed) holds it too, and a retry time is dropped.
void holds_take_waiting_mail() {
    Rig g;
    g.sink.kind = WakeDeliveryOutcome::Kind::FailedStart;
    g.sink.retry_at_ms = kRetryOnNewMail;
    const std::string id = g.send("waiting");
    (void)g.bus.dispatch_session(g.ada);
    check(g.stage(id) == MessageStage::WakeFailed, "waiting: a failed wake");
    DriverHolds out;
    out.signed_out = true;
    check(g.bus.set_driver_holds("ada", out), "waiting: signed out");
    check(g.stage(id) == MessageStage::Held, "waiting: the failed wake is held now");
    g.sink.kind = WakeDeliveryOutcome::Kind::AcceptedInTurn;
    g.sink.retry_at_ms = 0;
    check(g.bus.set_driver_holds("ada", DriverHolds{}), "waiting: signed in");
    (void)g.bus.dispatch_session(g.ada);
    check(g.sink.calls.size() == 2 && g.stage(id) == MessageStage::Delivered,
          "waiting: a change of holds drops the retry time, and the message goes");
}

}  // namespace

int main() {
    retry_time_is_kept();
    new_mail_tries_again();
    a_timed_message_tries_again();
    driver_holds();
    holds_take_waiting_mail();
    std::printf("app_bus_peer_holds_test: %d checks, %d failed\n", g_checks, g_failed);
    return g_failed == 0 ? 0 : 1;
}
