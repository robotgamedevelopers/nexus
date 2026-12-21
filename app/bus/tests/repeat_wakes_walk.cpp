// v2's timers bound to v1's model: a seeded random walk of app/bus (BusEngine schedule, cancel_wake, tick,
// dispatch_all over a MemoryStoreBackend that outlives each server), written as RepeatWakesTraceData.tla for TLC to
// check against models/RepeatWakes.tla through models/RepeatWakesTrace.tla, the very model and trace module that bind
// v1's notes (tests/server/notes_walk).
//
//   app_bus_repeat_wakes_walk <seed> <steps> <out.tla> [--faulty-stack | --faulty-burst]
//
// stack: BusFault::StackScheduled (a post keeps its key's pending timer). burst: BusFault::TimerBurst (a timer fires
// again while its last occurrence waits). Each walk with one must be rejected (a deadlock: a step the spec cannot take).
//
// How the code's state reads as the model's. One AI, ada, sets up to three timers for itself, model 1 to 3 in posting
// order, over keys "j" and "k", each first due 1 or 2 ticks ahead and repeating every 2 or 3; a model tick is five
// minutes (the shortest period the code takes). The bus commits each change to its store before answering, so the
// model's notes file and the running server's notes are one: file is the store's, mem is the same while the server
// is up (0 while down), and Save never runs. A timer's due is its waiting occurrence's (a fired "<id>@<due>" not yet
// given to a turn), else its wake's next due, else 0 (cancelled or replaced). The store's receipts are the fired
// occurrences whose message a turn took (Delivered). A pass (Deliver, or nothing) is the server's: driver state in,
// tick, dispatch_all, as UnifiedServerEngine::tick_bus; the mock driver opens a turn on a delivery.
#include "bus.h"
#include "walk.h"

#include <map>
#include <memory>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace {

using namespace nexus::app::bus;

constexpr std::uint64_t kBase = 1'796'200'000'000ull;
constexpr std::uint64_t kTick = 5ull * 60 * 1000;
constexpr int kHorizon = 40;

class MockDriver final : public WakeSink {
public:
    bool turn_open = false;
    WakeDeliveryOutcome deliver(const WakeDeliveryRequest&) override {
        if (turn_open) return {WakeDeliveryOutcome::Kind::BusyRetryLater, {}, "driver turn already open"};
        turn_open = true;
        return {WakeDeliveryOutcome::Kind::AcceptedInTurn, "turn", {}};
    }
    ReconcileProbe probe_attempt(std::uint64_t, std::uint64_t, const std::string&) override {
        return ReconcileProbe::ConfirmedAccepted;
    }
};

int tick_of(std::uint64_t ms) { return static_cast<int>((ms - kBase) / kTick); }

std::string tuple(const std::map<int, int>& m, int none) {
    std::string out = "<<";
    for (int k = 1; k <= 3; ++k) out += (k > 1 ? ", " : "") + std::to_string(m.count(k) ? m.at(k) : none);
    return out + ">>";
}

std::string pairs(const std::set<std::pair<int, int>>& s) {
    std::string out = "{";
    for (const auto& p : s) {
        out += (out.size() > 1 ? ", " : "") + ("<<" + std::to_string(p.first) + ", " + std::to_string(p.second) + ">>");
    }
    return out + "}";
}

std::string ints(const std::set<int>& s) {
    std::string out = "{";
    for (int v : s) out += (out.size() > 1 ? ", " : "") + std::to_string(v);
    return out + "}";
}

} // namespace

int main(int argc, char** argv) {
    walk::Args args;
    if (!walk::parse(argc, argv, args)) return 2;
    if (!args.faulty.empty() && args.faulty != "stack" && args.faulty != "burst") {
        std::fprintf(stderr, "unknown fault %s (stack, burst)\n", args.faulty.c_str());
        return 2;
    }

    MemoryStoreBackend store;
    ManualClock clock(kBase);
    BuiltinSecretScanner scanner;
    MockDriver driver;
    std::unique_ptr<BusEngine> bus;
    std::uint64_t sid = 0;
    const auto start = [&] {
        bus = std::make_unique<BusEngine>(store, clock, scanner, driver);
        if (args.faulty == "stack") bus->set_fault_for_test(BusFault::StackScheduled);
        if (args.faulty == "burst") bus->set_fault_for_test(BusFault::TimerBurst);
    };
    start();
    if (!bus->init_home("0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a4").ok || !bus->add_ai("ada").ok ||
        !bus->open_session("ada", sid, "main", "local", true).ok) {
        return 1;
    }

    walk::Random rng(args.seed);
    bool up = true;
    int now = 0;
    std::map<std::string, int> model;  // wake id -> 1..3
    std::map<int, std::string> key_of;
    std::map<int, int> start_of, period_of, last_at;
    std::set<int> cancelled, replaced;
    std::set<std::pair<int, int>> fired;
    bool again = false, mid = false, burst = false, stale = false, late = false;

    // The model's due for each timer, read from the store (what a server starting now would hold).
    const auto dues = [&](const BusState& st) {
        std::map<int, int> d;
        for (const auto& w : st.wakes) {
            if (!model.count(w.id)) continue;
            d[model.at(w.id)] = tick_of(w.due_at_ms);
        }
        // A waiting occurrence is the due the model holds; the earliest when (a fault) there are several.
        std::map<int, int> waiting;
        for (const auto& m : st.messages) {
            const auto at = m.id.find('@');
            if (!m.from_timer || at == std::string::npos || !model.count(m.id.substr(0, at))) continue;
            if (m.stage != MessageStage::Queued && m.stage != MessageStage::Held && m.stage != MessageStage::WakeFailed &&
                m.stage != MessageStage::TakenPending) {
                continue;
            }
            const int t = model.at(m.id.substr(0, at));
            const int slot = tick_of(std::stoull(m.id.substr(at + 1)));
            if (!waiting.count(t) || slot < waiting[t]) waiting[t] = slot;
        }
        for (const auto& kv : waiting) {
            if (d.count(kv.first)) d[kv.first] = kv.second;  // a cancelled or replaced timer's is taken back
        }
        return d;
    };
    const auto receipts = [&](const BusState& st) {
        std::set<std::pair<int, int>> r;
        for (const auto& m : st.messages) {
            const auto at = m.id.find('@');
            if (!m.from_timer || at == std::string::npos || m.stage != MessageStage::Delivered) continue;
            if (!model.count(m.id.substr(0, at))) continue;
            r.insert({model.at(m.id.substr(0, at)), tick_of(std::stoull(m.id.substr(at + 1)))});
        }
        return r;
    };
    // While the server is down, its store is read as the next server would read it.
    const auto stored = [&] { return bus ? bus->snapshot() : BusEngine(store, clock, scanner, driver).snapshot(); };
    // file_as_held: the model's Deliver moves the timer in memory and leaves the file to the Save after it; the bus
    // commits both at once, so a pass that delivers is written as Deliver (the file as it was) then Save.
    const auto record = [&](const std::map<int, int>* file_as_held = nullptr) {
        const BusState st = stored();
        const std::map<int, int> held = dues(st);
        const std::map<int, int>& file = file_as_held != nullptr ? *file_as_held : held;
        std::string r = "[up |-> " + walk::boolean(up) + ", now |-> " + std::to_string(now) +
                        ", turn |-> " + walk::boolean(driver.turn_open) + ", key |-> <<";
        for (int k = 1; k <= 3; ++k) {
            r += (k > 1 ? ", " : "") + std::string("\"") + (key_of.count(k) ? key_of[k] : "none") + "\"";
        }
        r += ">>, start |-> " + tuple(start_of, 0) + ", period |-> " + tuple(period_of, 0) +
             ", mem |-> " + tuple(up ? held : std::map<int, int>{}, 0) + ", file |-> " + tuple(file, 0) +
             ", receipts |-> " + pairs(receipts(st)) + ", cancelled |-> " + ints(cancelled) +
             ", replaced |-> " + ints(replaced) + ", fired |-> " + pairs(fired) + ", lastAt |-> " + tuple(last_at, -1) +
             ", again |-> " + walk::boolean(again) + ", mid |-> " + walk::boolean(mid) +
             ", burst |-> " + walk::boolean(burst) + ", stale |-> " + walk::boolean(stale) +
             ", skipped |-> FALSE, late |-> " + walk::boolean(late) + "]";
        return r;
    };

    std::vector<std::string> trace{record()};
    int posts = 0, delivered = 0, crashes = 0, cancels = 0, swaps = 0;
    for (int step = 0; step < args.steps; ++step) {
        if (!up) {
            if (now < kHorizon && rng.below(3) == 0) {
                ++now;
                clock.set(kBase + static_cast<std::uint64_t>(now) * kTick);
            } else {
                up = true;
                start();
            }
            trace.push_back(record());
            continue;
        }
        const unsigned r = rng.below(40);
        if (r < 6) {
            if (posts < 3) {
                const int t = posts + 1;
                const std::string k = rng.below(2) == 0 ? "j" : "k";
                const std::uint64_t lead = 1 + rng.below(2), period = 2 + rng.below(2);
                ScheduleRequest req{sid, "ada", "ada", "Timer", "Body", "", duration_text(lead * kTick),
                                    duration_text(period * kTick), k};
                const ScheduleReceipt rc = bus->schedule(req);
                if (rc.status.ok) {
                    ++posts;
                    model[rc.id] = t;
                    key_of[t] = k;
                    start_of[t] = tick_of(rc.due_at_ms);
                    period_of[t] = static_cast<int>(rc.every_ms / kTick);
                    if (!rc.replaced_id.empty() && args.faulty != "stack") {
                        replaced.insert(model.at(rc.replaced_id));
                        ++swaps;
                    }
                }
            }
        } else if (r < 7) {
            if (step > args.steps / 2) {
                const BusState st = bus->snapshot();
                std::vector<std::string> ids;
                for (const auto& w : st.wakes) ids.push_back(w.id);
                if (!ids.empty()) {
                    const std::string id = ids[rng.below(static_cast<unsigned>(ids.size()))];
                    std::string summary;
                    if (bus->cancel_wake("ada", id, &summary).ok) {
                        cancelled.insert(model.at(id));
                        ++cancels;
                    }
                }
            }
        } else if (r < 13) {
            driver.turn_open = !driver.turn_open;  // the person's turn opens, or a turn ends
        } else if (r < 18) {
            if (now < kHorizon) {
                ++now;
                clock.set(kBase + static_cast<std::uint64_t>(now) * kTick);
            }
        } else if (r < 38) {
            // A server pass: what it delivers is the ghost's Deliver.
            const bool turn_before = driver.turn_open;
            const BusState was = bus->snapshot();
            const std::set<std::pair<int, int>> before = receipts(was);
            const std::map<int, int> file_before = dues(was);
            bus->on_driver_state(sid, DriverSessionState{true, driver.turn_open, 0, clock.now_ms(), false, false});
            (void)bus->tick();
            (void)bus->dispatch_all();
            const BusState st = bus->snapshot();
            const std::map<int, int> after = dues(st);
            for (const auto& rid : receipts(st)) {
                if (before.count(rid)) continue;
                const int t = rid.first;
                again = again || fired.count(rid) != 0;
                fired.insert(rid);
                mid = mid || turn_before;
                burst = burst || (last_at.count(t) && last_at[t] == now);
                last_at[t] = now;
                late = late || cancelled.count(t) != 0;
                if (after.count(t) && after.at(t) != 0 && after.at(t) <= now) stale = true;
                ++delivered;
            }
            if (receipts(st).size() != before.size()) trace.push_back(record(&file_before));
        } else if (r < 40) {
            up = false;
            ++crashes;
            bus.reset();
            driver.turn_open = false;
        }
        trace.push_back(record());
    }

    std::string defs = "\\* Written by app/bus/tests/repeat_wakes_walk " + std::to_string(args.seed) + " " +
                       std::to_string(args.steps) + (args.faulty.empty() ? "" : " --faulty-" + args.faulty);
    std::printf("repeat_wakes_walk: %d posted, %d replaced, %d cancelled, %d delivered, %d crashes, clock at %d\n",
                posts, swaps, cancels, delivered, crashes, now);
    return walk::write(args.out, "RepeatWakesTraceData", trace, defs) ? 0 : 1;
}
