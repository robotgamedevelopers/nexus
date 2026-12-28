// Timed messages, ported from v1 (docs/notes.md, "Wakes" and "Timers"; src/sync/notes.cpp; models/RepeatWakes.tla):
// at/in/every with a key, replace by key, repeat, missed times as one delivery, scheduled and cancel, and wakes that
// arrive as turns of a mock driver, never inside one. The clock is a ManualClock; no real time, sockets or network.
#include "bus.h"

#include <cstdio>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace {

using namespace nexus::app::bus;

int g_checks = 0;
int g_failed = 0;

#define CHECK(expr)                                                              \
    do {                                                                         \
        ++g_checks;                                                              \
        if (!(expr)) {                                                           \
            ++g_failed;                                                          \
            std::fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #expr);         \
        }                                                                        \
    } while (0)

constexpr std::uint64_t kMin = 60'000;

std::size_t count_of(const std::string& hay, const std::string& needle) {
    std::size_t n = 0;
    for (auto at = hay.find(needle); at != std::string::npos; at = hay.find(needle, at + needle.size())) ++n;
    return n;
}

bool has(const std::string& hay, const std::string& needle) { return hay.find(needle) != std::string::npos; }

// A mock driver: a delivery opens a turn; while a turn is open it takes no new one (as EngineBusWakeSink answers
// BusyRetryLater for a driver whose turn is open).
class MockDriver final : public WakeSink {
public:
    bool turn_open = false;
    std::function<WakeDeliveryOutcome()> during_delivery;
    ReconcileProbe probe = ReconcileProbe::ConfirmedAccepted;
    std::vector<WakeDeliveryRequest> turns;

    WakeDeliveryOutcome deliver(const WakeDeliveryRequest& req) override {
        if (during_delivery) return during_delivery();
        if (turn_open && !req.is_turn_open_steer) {
            return WakeDeliveryOutcome{WakeDeliveryOutcome::Kind::BusyRetryLater, {}, "driver turn already open"};
        }
        if (turn_open) {
            steered.push_back(req);
            return WakeDeliveryOutcome{WakeDeliveryOutcome::Kind::AcceptedInTurn, "steer", {}};
        }
        turn_open = true;
        turns.push_back(req);
        return WakeDeliveryOutcome{WakeDeliveryOutcome::Kind::AcceptedInTurn,
                                   "turn-" + std::to_string(turns.size()), {}};
    }
    ReconcileProbe probe_attempt(std::uint64_t, std::uint64_t, const std::string&) override {
        return probe;
    }

    std::vector<WakeDeliveryRequest> steered;
};

struct World {
    MemoryStoreBackend store;
    ManualClock clock{1'796'000'000'000ull};
    BuiltinSecretScanner scanner;
    MockDriver emma_driver;
    std::unique_ptr<BusEngine> bus;
    std::uint64_t emma = 0, rowan = 0;

    World() {
        start();
        CHECK(bus->init_home("0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a4").ok);
        CHECK(bus->add_ai("emma").ok);
        CHECK(bus->add_ai("rowan").ok);
        CHECK(bus->open_session("emma", emma, "main", "local", true).ok);
        CHECK(bus->open_session("rowan", rowan, "main", "local", true).ok);
    }
    // A server (re)start over the same store.
    void start() { bus = std::make_unique<BusEngine>(store, clock, scanner, emma_driver); }

    // One server pass, as UnifiedServerEngine::tick_bus: driver state in, fire due wakes, dispatch.
    void pump() {
        bus->on_driver_state(emma, DriverSessionState{true, emma_driver.turn_open, 0, clock.now_ms(), false, false});
        bus->on_driver_state(rowan, DriverSessionState{true, true, 0, clock.now_ms(), false, false});
        (void)bus->tick();
        (void)bus->dispatch_all();
    }
    // The clock goes on a minute at a time, the server passing each minute.
    void minutes(int n) {
        for (int i = 0; i < n; ++i) {
            clock.advance(kMin);
            pump();
        }
    }
    ScheduleReceipt schedule(std::string to, std::string subject, std::string in, std::string every = {},
                             std::string key = {}, std::string at = {}) {
        std::string body = "body of " + subject;
        return bus->schedule(ScheduleRequest{emma, "emma", std::move(to), std::move(subject), std::move(body),
                                             std::move(at), std::move(in), std::move(every), std::move(key)});
    }
};

void wake_arrives_as_one_turn_at_its_time() {
    World w;
    const ScheduleReceipt rc = w.schedule("emma", "Check CI", "10m");
    CHECK(rc.status.ok);
    CHECK(has(rc.summary, "Scheduled " + rc.id + " for " + utc_time(rc.due_at_ms) + ", to yourself."));
    CHECK(has(rc.summary, "cancel with id " + rc.id + " takes it back."));
    w.minutes(9);
    CHECK(w.emma_driver.turns.empty());
    w.minutes(1);
    CHECK(w.emma_driver.turns.size() == 1);
    if (!w.emma_driver.turns.empty()) {
        const std::string& p = w.emma_driver.turns[0].prompt;
        CHECK(has(p, "Note from emma, set for " + utc_time(rc.due_at_ms)));
        CHECK(has(p, "Subject: Check CI"));
        CHECK(has(p, "body of Check CI"));
    }
    w.emma_driver.turn_open = false;
    w.minutes(30);
    CHECK(w.emma_driver.turns.size() == 1);  // delivered once
    CHECK(w.bus->scheduled("emma") == "No timed messages pending.");
    std::string why;
    CHECK(w.bus->cancel_wake("emma", rc.id, &why).code == "not_found");
}

// v1 Drivers gives on-time notes individually. Only overdue one-shots may share a turn.
void simultaneous_on_time_notes_take_separate_turns() {
    World w;
    const auto a = w.schedule("emma", "Water plants", "5m");
    const auto b = w.schedule("emma", "Check oven", "5m");
    CHECK(a.status.ok && b.status.ok && a.due_at_ms == b.due_at_ms);
    w.minutes(5);
    const auto& turns = w.emma_driver.turns;
    CHECK(turns.size() == 1);
    if (!turns.empty()) CHECK(turns.front().message_ids.size() == 1);
    w.emma_driver.turn_open = false;
    w.pump();
    CHECK(turns.size() == 2);
    if (turns.size() == 2) {
        CHECK(turns.back().message_ids.size() == 1);
        const auto prompts = turns.front().prompt + turns.back().prompt;
        CHECK(count_of(prompts, "body of Water plants") == 1);
        CHECK(count_of(prompts, "body of Check oven") == 1);
    }
}

// v1 wakeDelivered advances the cadence only once the recipient takes the turn.
void busy_timer_lists_original_due_time_until_delivery() {
    World w;
    const auto timer = w.schedule("emma", "Tea", "", "5m", "tea");
    CHECK(timer.status.ok);
    w.emma_driver.turn_open = true;
    w.minutes(6);
    CHECK(w.emma_driver.turns.empty() && w.emma_driver.steered.empty());
    const auto pending = w.bus->scheduled("emma");
    CHECK(has(pending, timer.id + "  " + utc_time(timer.due_at_ms)));
    w.emma_driver.turn_open = false;
    w.pump();
    CHECK(w.emma_driver.turns.size() == 1);
    CHECK(has(w.bus->scheduled("emma"), timer.id + "  " + utc_time(timer.due_at_ms + 5 * kMin)));
}

// v1 Drivers::serveWakes: overdue notes share a turn and one on time has a turn of its own. The overdue ones go first,
// which v1 has the other way round: there a timer due again within every turn keeps them waiting for ever.
void overdue_notes_share_a_turn_before_the_one_on_time() {
    World w;
    CHECK(w.schedule("emma", "Old one", "5m").status.ok);
    CHECK(w.schedule("emma", "Old two", "6m").status.ok);
    CHECK(w.schedule("emma", "Fresh", "3h").status.ok);
    w.emma_driver.turn_open = true;
    w.minutes(180);
    const auto& turns = w.emma_driver.turns;
    CHECK(turns.empty());
    for (int i = 0; i < 3; ++i) {
        w.emma_driver.turn_open = false;
        w.pump();
    }
    CHECK(turns.size() == 2);
    if (turns.size() == 2) {
        CHECK(turns[0].message_ids.size() == 2);
        CHECK(has(turns[0].prompt, "body of Old one") && has(turns[0].prompt, "body of Old two"));
        CHECK(has(turns[1].prompt, "body of Fresh") && !has(turns[1].prompt, "OVERDUE"));
    }
}

// Every turn takes six minutes and a timer comes due every five: a one-time note that came due meanwhile still goes.
void a_timer_due_in_every_turn_starves_no_overdue_note() {
    World w;
    CHECK(w.schedule("emma", "Again", "", "5m", "again").status.ok);
    CHECK(w.schedule("emma", "Once", "7m").status.ok);
    std::size_t once = 0, again = 0;
    for (int turn = 0; turn < 6; ++turn) {
        w.minutes(6);  // the mock's turn stays open until it is closed here
        w.emma_driver.turn_open = false;
        w.pump();
    }
    for (const auto& t : w.emma_driver.turns) {
        once += count_of(t.prompt, "body of Once");
        again += count_of(t.prompt, "body of Again");
    }
    CHECK(once == 1 && again >= 3);
}

// v1 parseDuration takes no part of a duration over 1,000,000: the same span in larger units is taken.
void a_duration_part_has_v1s_bound() {
    World w;
    CHECK(!w.schedule("emma", "Seconds", "1209600s").status.ok);
    CHECK(!w.schedule("emma", "Seconds", "", "1209600s", "weekly").status.ok);
    CHECK(w.schedule("emma", "At the bound", "1000000s").status.ok);
    CHECK(w.schedule("emma", "Days", "14d").status.ok);
}

void wake_waits_for_the_turn_and_stays_pending() {
    World w;
    const ScheduleReceipt rc = w.schedule("emma", "After the turn", "5m");
    CHECK(rc.status.ok);
    w.emma_driver.turn_open = true;  // the person's turn opens and runs past the wake's time
    w.minutes(20);
    CHECK(w.emma_driver.turns.empty());
    CHECK(w.emma_driver.steered.empty());  // never steered into the open turn
    // Not yet given: it is still pending, listed and the AI still waits on it (v1: kept until its turn takes it).
    CHECK(has(w.bus->scheduled("emma"), rc.id));
    CHECK(has(w.bus->who(), "waiting"));
    w.emma_driver.turn_open = false;
    w.pump();
    CHECK(w.emma_driver.turns.size() == 1);
    w.emma_driver.turn_open = false;
    w.pump();
    CHECK(w.bus->scheduled("emma") == "No timed messages pending.");
}

void timer_repeats_and_missed_times_are_one_delivery() {
    World w;
    const ScheduleReceipt rc = w.schedule("emma", "Standup", "", "10m", "standup");
    CHECK(rc.status.ok);
    CHECK(has(rc.summary, "Scheduled timer " + rc.id + " first at " + utc_time(rc.due_at_ms) +
                              ", then every 10m, to yourself (key standup)."));
    w.minutes(10);
    CHECK(w.emma_driver.turns.size() == 1);
    if (!w.emma_driver.turns.empty()) {
        CHECK(has(w.emma_driver.turns[0].prompt, "Timer from emma, due " + utc_time(rc.due_at_ms) +
                                                     ", repeating every 10m (key standup; set "));
        CHECK(has(w.emma_driver.turns[0].prompt, "id " + rc.id + ", which cancel takes to stop it)"));
    }
    // The turn stays open across three more of its times: they come as ONE delivery when it ends, never a burst.
    w.minutes(35);
    CHECK(w.emma_driver.turns.size() == 1);
    w.emma_driver.turn_open = false;
    w.pump();
    CHECK(w.emma_driver.turns.size() == 2);
    if (w.emma_driver.turns.size() == 2) {
        CHECK(count_of(w.emma_driver.turns[1].prompt, "Timer from emma") == 1);
        CHECK(w.emma_driver.turns[1].message_ids.size() == 1);
    }
    w.emma_driver.turn_open = false;
    w.pump();
    CHECK(w.emma_driver.turns.size() == 2);
    // On cadence: due at start + n * 10m, the first slot after now.
    const auto wakes = w.bus->snapshot().wakes;
    CHECK(wakes.size() == 1);
    if (!wakes.empty()) {
        CHECK(wakes[0].due_at_ms > w.clock.now_ms());
        CHECK((wakes[0].due_at_ms - rc.due_at_ms) % (10 * kMin) == 0);
    }
    // ...and it comes again at its next time, as its own turn.
    w.minutes(10);
    CHECK(w.emma_driver.turns.size() == 3);
}

void timer_survives_restart_and_downtime_is_one_delivery() {
    World w;
    const ScheduleReceipt rc = w.schedule("emma", "Nightly", "", "10m", "nightly");
    CHECK(rc.status.ok);
    w.bus.reset();               // the server stops
    w.clock.advance(45 * kMin);  // four and a half periods pass
    w.start();
    w.pump();
    CHECK(w.emma_driver.turns.size() == 1);
    w.emma_driver.turn_open = false;
    w.pump();
    CHECK(w.emma_driver.turns.size() == 1);
    CHECK(has(w.bus->scheduled("emma"), rc.id + "  "));
}

void key_replaces_and_takes_back_a_waiting_occurrence() {
    World w;
    const ScheduleReceipt first = w.schedule("emma", "Old check", "", "10m", "ci-watch");
    CHECK(first.status.ok);
    w.emma_driver.turn_open = true;
    w.minutes(12);  // it came due inside the turn and waits
    const ScheduleReceipt second = w.schedule("emma", "New check", "", "30m", "ci-watch");
    CHECK(second.status.ok && second.replaced_id == first.id);
    CHECK(has(second.summary, ", replacing " + first.id + " (key ci-watch)"));
    w.emma_driver.turn_open = false;
    w.pump();
    CHECK(w.emma_driver.turns.empty());  // the replaced timer's waiting time never arrives
    const std::string listed = w.bus->scheduled("emma");
    CHECK(has(listed, "Pending 1\n" + second.id));
    CHECK(!has(listed, first.id));
    // A one-time wake and a timer of one key replace each other.
    const ScheduleReceipt third = w.schedule("emma", "Once", "5m", "", "ci-watch");
    CHECK(third.status.ok && third.replaced_id == second.id);
    CHECK(has(third.summary, "Scheduled " + third.id + " for "));
    CHECK(has(third.summary, ", replacing " + second.id + " (key ci-watch)."));
}

void cancel_takes_back_a_waiting_wake() {
    World w;
    const ScheduleReceipt rc = w.schedule("emma", "Ping", "5m");
    CHECK(rc.status.ok);
    w.emma_driver.turn_open = true;
    w.minutes(10);  // due, fired, waiting for the turn to end
    std::string summary;
    CHECK(w.bus->cancel_wake("rowan", rc.id, &summary).code == "forbidden");
    const Status st = w.bus->cancel_wake("emma", rc.id, &summary);
    CHECK(st.ok);
    CHECK(summary == "Cancelled " + rc.id + ".");
    w.emma_driver.turn_open = false;
    w.minutes(5);
    CHECK(w.emma_driver.turns.empty());  // cancel is final
    const Status again = w.bus->cancel_wake("emma", rc.id, &summary);
    CHECK(again.code == "not_found");
    CHECK(has(again.message, "No pending timed message " + rc.id + " of yours"));

    // A timer stopped for good by its recipient.
    const ScheduleReceipt t = w.bus->schedule(ScheduleRequest{w.rowan, "rowan", "emma", "Poke", "b", "", "", "10m", "poke"});
    CHECK(t.status.ok);
    CHECK(w.bus->cancel_wake("emma", t.id, &summary).ok);
    w.minutes(25);
    CHECK(w.emma_driver.turns.empty());
}

void wakes_have_no_pending_count_cap() {
    World w;
    for (int i = 0; i < 50; ++i) {
        CHECK(w.schedule("emma", "Later " + std::to_string(i), "2h").status.ok);
    }
    const auto timer = w.schedule("emma", "Repeat", "", "5m", "repeat");
    const auto survivor = w.schedule("emma", "Deliver this one", "10m");
    CHECK(timer.status.ok && survivor.status.ok);
    CHECK(has(w.bus->scheduled("emma"), "Pending 52\n" + timer.id + "  "));

    w.emma_driver.turn_open = true;
    w.minutes(5);
    CHECK(w.emma_driver.turns.empty());
    CHECK(w.bus->cancel_wake("emma", timer.id).ok);
    const std::string listed = w.bus->scheduled("emma");
    CHECK(has(listed, "Pending 51\n" + survivor.id + "  "));
    CHECK(!has(listed, timer.id + "  "));

    w.emma_driver.turn_open = false;
    w.minutes(5);
    CHECK(w.emma_driver.turns.size() == 1);
    if (w.emma_driver.turns.size() == 1) {
        CHECK(has(w.emma_driver.turns.front().prompt, "Subject: Deliver this one"));
        CHECK(!has(w.emma_driver.turns.front().prompt, "Subject: Repeat"));
    }
    CHECK(has(w.bus->scheduled("emma"), "Pending 50\n"));
}

void scheduled_lists_v1_lines() {
    World w;
    CHECK(w.bus->scheduled("emma") == "No timed messages pending.");
    const ScheduleReceipt t = w.schedule("emma", "Standup", "", "1d", "standup", "");
    const ScheduleReceipt o = w.schedule("rowan", "For rowan", "2h");
    const ScheduleReceipt in = w.bus->schedule(ScheduleRequest{w.rowan, "rowan", "emma", "From rowan", "b", "", "1h", "", ""});
    CHECK(t.status.ok && o.status.ok && in.status.ok);
    const std::string listed = w.bus->scheduled("emma");
    // Earliest first: rowan's at 1h, emma's to rowan at 2h, the daily timer at 1d.
    CHECK(listed == "Pending 3\n" + in.id + "  " + utc_time(in.due_at_ms) + "  from rowan  From rowan\n" + o.id + "  " +
                        utc_time(o.due_at_ms) + "  to rowan  For rowan\n" + t.id + "  " + utc_time(t.due_at_ms) +
                        "  to yourself  every 1d  key standup  Standup");
    // A self-wake set in another of emma's sessions says so.
    std::uint64_t other = 0;
    CHECK(w.bus->open_session("emma", other, "second").ok);
    CHECK(has(w.bus->scheduled("emma", other), "key standup  set in another session  Standup"));
    CHECK(!has(w.bus->scheduled("emma", w.emma), "set in another session"));
}

// v1 #968 (PORTS row 29): a wake an AI set for itself comes back to the session it was set in while that session is
// open; once it is closed, or for a wake from another AI, to the continuing session.
void self_wake_comes_back_to_its_session() {
    World w;
    std::uint64_t second = 0;
    CHECK(w.bus->open_session("emma", second, "second").ok);
    w.bus->on_driver_state(second, DriverSessionState{true, false, 0, w.clock.now_ms(), false, false});
    const ScheduleReceipt mine =
        w.bus->schedule(ScheduleRequest{second, "emma", "emma", "From second", "b", "", "5m", "", ""});
    const ScheduleReceipt closed =
        w.bus->schedule(ScheduleRequest{second, "emma", "emma", "Second closes", "b", "", "20m", "", ""});
    const ScheduleReceipt other =
        w.bus->schedule(ScheduleRequest{w.rowan, "rowan", "emma", "From rowan", "b", "", "10m", "", ""});
    CHECK(mine.status.ok && closed.status.ok && other.status.ok);
    w.minutes(5);
    CHECK(w.emma_driver.turns.size() == 1);
    if (!w.emma_driver.turns.empty()) CHECK(w.emma_driver.turns[0].session_id == second);
    w.emma_driver.turn_open = false;
    w.minutes(5);
    CHECK(w.emma_driver.turns.size() == 2);
    if (w.emma_driver.turns.size() == 2) CHECK(w.emma_driver.turns[1].session_id == w.emma);
    w.emma_driver.turn_open = false;
    CHECK(w.bus->archive_session(second).ok);
    w.minutes(10);
    CHECK(w.emma_driver.turns.size() == 3);
    if (w.emma_driver.turns.size() == 3) CHECK(w.emma_driver.turns[2].session_id == w.emma);
}

void peer_opt_out_waits_for_running_driver() {
    World w;
    RuntimeAvailability availability;
    availability.kinds_off = bit(NoteKind::WakeFromOthers);
    w.bus->set_availability("emma", availability);
    const auto peer = w.bus->schedule(ScheduleRequest{
        w.rowan, "rowan", "emma", "Peer wake", "b", "", "1m", "", ""});
    CHECK(peer.status.ok);
    w.clock.advance(kMin);
    CHECK(w.bus->tick() == 1);
    CHECK(w.bus->dispatch_session(w.emma).attempted_messages == 0);
    CHECK(w.emma_driver.turns.empty());

    w.emma_driver.turn_open = true;
    w.pump();
    CHECK(w.emma_driver.turns.empty());
    CHECK(w.emma_driver.steered.empty());

    w.emma_driver.turn_open = false;
    w.pump();
    CHECK(w.emma_driver.turns.size() == 1);
    if (!w.emma_driver.turns.empty())
        CHECK(has(w.emma_driver.turns.front().prompt, "Peer wake"));
}

// deliver() runs outside the bus lock. A cancellation there must survive a negative result,
// including a result learned only after reopening the store.
void cancellation_during_delivery() {
    using Kind = WakeDeliveryOutcome::Kind;
    for (const Kind result : {Kind::BusyRetryLater, Kind::FailedStart, Kind::DispatchedPendingConfirm,
                              Kind::AcceptedInTurn}) {
        World w;
        const auto old = w.schedule("emma", "Old", "", "10m", "standup");
        CHECK(old.status.ok);
        w.clock.advance(10 * kMin);
        CHECK(w.bus->tick() == 1);
        w.emma_driver.during_delivery = [&] {
            if (result == Kind::FailedStart) {
                CHECK(w.schedule("emma", "New", "", "10m", "standup").status.ok);
            } else {
                CHECK(w.bus->cancel_wake("emma", old.id).ok);
            }
            return WakeDeliveryOutcome{result, "original", {}};
        };
        const auto first = w.bus->dispatch_session(w.emma);
        CHECK(first.attempted_messages == 1);
        CHECK(first.delivered_messages == (result == Kind::AcceptedInTurn ? 1u : 0u));
        w.emma_driver.during_delivery = {};
        w.start();
        w.emma_driver.probe = WakeSink::ReconcileProbe::ConfirmedNotAccepted;
        CHECK(w.bus->reconcile_pending(w.emma).ok);
        CHECK(w.bus->dispatch_session(w.emma).attempted_messages == 0);
        if (result == Kind::FailedStart) {
            w.minutes(10);
            CHECK(w.emma_driver.turns.size() == 1);
            if (!w.emma_driver.turns.empty()) CHECK(has(w.emma_driver.turns.front().prompt, "New"));
        }
    }
}

void stop_during_delivery_preserves_acknowledgement() {
    for (const bool accepted : {false, true}) {
        World w;
        const auto wake = w.schedule("emma", "Check status", "1m");
        CHECK(wake.status.ok);
        w.clock.advance(kMin);
        CHECK(w.bus->tick() == 1);
        w.emma_driver.during_delivery = [&] {
            CHECK(w.bus->stop_by_person("emma").ok);
            return WakeDeliveryOutcome{WakeDeliveryOutcome::Kind::DispatchedPendingConfirm, {}, {}};
        };
        CHECK(w.bus->dispatch_session(w.emma).attempted_messages == 1);
        w.emma_driver.during_delivery = {};
        const auto pending = w.bus->snapshot().messages;
        CHECK(pending.size() == 1);
        if (pending.size() != 1) continue;
        CHECK(pending.front().stage == MessageStage::TakenPending);
        if (accepted) {
            CHECK(w.bus->confirm_vendor_turn(w.emma, pending.front().attempt, "late-ack").ok);
        } else {
            w.emma_driver.probe = WakeSink::ReconcileProbe::ConfirmedNotAccepted;
            CHECK(w.bus->reconcile_pending(w.emma).ok);
        }
        CHECK(w.bus->prompted_by_person("emma").ok);
        CHECK(w.bus->dispatch_session(w.emma).attempted_messages == 0);
        const auto settled = w.bus->snapshot().messages;
        CHECK(settled.size() == 1);
        if (settled.size() == 1) {
            CHECK(settled.front().stage == (accepted ? MessageStage::Delivered : MessageStage::Returned));
            CHECK(settled.front().hold_reason.empty() == accepted);
        }
    }
}

void dispatch_before_tick_coalesces_missed_intervals() {
    World w;
    const auto rc = w.schedule("emma", "Standup", "", "10m", "standup");
    CHECK(rc.status.ok);
    w.clock.advance(10 * kMin);
    CHECK(w.bus->tick() == 1);
    w.clock.advance(35 * kMin);
    CHECK(w.bus->dispatch_session(w.emma).delivered_messages == 1);
    w.emma_driver.turn_open = false;
    CHECK(w.bus->tick() == 0);
    CHECK(w.bus->dispatch_session(w.emma).attempted_messages == 0);
    w.minutes(5);
    CHECK(w.emma_driver.turns.size() == 2);
    if (w.emma_driver.turns.size() == 2)
        CHECK(has(w.emma_driver.turns.back().prompt, utc_time(rc.due_at_ms + 40 * kMin)));
}

void timer_advances_past_an_interval_reached_at_acceptance() {
    enum class Acceptance { Synchronous, Confirmation, Reopened };
    for (const auto acceptance : {Acceptance::Synchronous, Acceptance::Confirmation, Acceptance::Reopened}) {
        const bool asynchronous = acceptance != Acceptance::Synchronous;
        World w;
        const auto rc = w.schedule("emma", "Standup", "", "10m", "standup");
        CHECK(rc.status.ok);
        w.clock.advance(10 * kMin);
        CHECK(w.bus->tick() == 1);
        w.emma_driver.during_delivery = [&] {
            if (asynchronous) {
                return WakeDeliveryOutcome{WakeDeliveryOutcome::Kind::DispatchedPendingConfirm, {}, {}};
            }
            w.clock.advance(10 * kMin);
            return WakeDeliveryOutcome{WakeDeliveryOutcome::Kind::AcceptedInTurn, "accepted", {}};
        };
        const auto first = w.bus->dispatch_session(w.emma);
        CHECK(first.attempted_messages == 1);
        CHECK(first.delivered_messages == (asynchronous ? 0u : 1u));
        w.emma_driver.during_delivery = {};
        if (asynchronous) {
            const auto messages = w.bus->snapshot().messages;
            CHECK(messages.size() == 1);
            if (messages.size() != 1) continue;
            CHECK(messages.front().stage == MessageStage::TakenPending);
            w.clock.advance(10 * kMin);
            if (acceptance == Acceptance::Reopened) {
                w.start();
                CHECK(w.bus->simulate_restart_recovery().ok);
                const auto recovered = w.bus->snapshot().messages;
                CHECK(recovered.size() == 1 && recovered.front().stage == MessageStage::Delivered);
            } else {
                CHECK(w.bus->confirm_vendor_turn(w.emma, messages.front().attempt, "accepted").ok);
            }
        }

        CHECK(w.clock.now_ms() == rc.due_at_ms + 10 * kMin);
        CHECK(w.bus->tick() == 0);
        CHECK(w.bus->dispatch_session(w.emma).attempted_messages == 0);
        w.minutes(9);
        CHECK(w.emma_driver.turns.empty());
        w.minutes(1);
        CHECK(w.emma_driver.turns.size() == 1);
        if (w.emma_driver.turns.size() == 1) {
            const std::vector<std::string> expected{rc.id + "@" + std::to_string(rc.due_at_ms + 20 * kMin)};
            CHECK(w.emma_driver.turns.front().message_ids == expected);
        }
    }
}

void refusals_keep_v1_bounds() {
    World w;
    CHECK(w.schedule("emma", "s", "", "10m", "").status.code == "every_requires_key");
    CHECK(w.schedule("emma", "s", "", "4m", "k").status.code == "every_out_of_range");
    CHECK(w.schedule("emma", "s", "", "31d", "k").status.code == "every_out_of_range");
    CHECK(w.schedule("emma", "s", "31d").status.code == "schedule_out_of_range");
    CHECK(w.schedule("emma", "s", "", "", "k").status.code == "key_requires_schedule");
    CHECK(w.schedule("emma", "s", "10m", "", "Bad_Key", "").status.code == "bad_key");
    CHECK(w.schedule("emma", "s", "10m", "", "", "2026-12-02T16:45Z").status.code == "bad_schedule");
}

}  // namespace

int main() {
    wake_arrives_as_one_turn_at_its_time();
    simultaneous_on_time_notes_take_separate_turns();
    busy_timer_lists_original_due_time_until_delivery();
    overdue_notes_share_a_turn_before_the_one_on_time();
    a_timer_due_in_every_turn_starves_no_overdue_note();
    a_duration_part_has_v1s_bound();
    wake_waits_for_the_turn_and_stays_pending();
    timer_repeats_and_missed_times_are_one_delivery();
    timer_survives_restart_and_downtime_is_one_delivery();
    key_replaces_and_takes_back_a_waiting_occurrence();
    cancel_takes_back_a_waiting_wake();
    wakes_have_no_pending_count_cap();
    scheduled_lists_v1_lines();
    self_wake_comes_back_to_its_session();
    peer_opt_out_waits_for_running_driver();
    cancellation_during_delivery();
    stop_during_delivery_preserves_acknowledgement();
    dispatch_before_tick_coalesces_missed_intervals();
    timer_advances_past_an_interval_reached_at_acceptance();
    refusals_keep_v1_bounds();
    std::printf("app_bus_timers_test: %d checks, %d failed\n", g_checks, g_failed);
    return g_failed == 0 ? 0 : 1;
}
