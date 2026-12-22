// The driver-poll slice's time budget reads the engine's clock (engine_clock.h). With an injected clock the
// slice is decided by that clock alone: held still, the budget never ends a slice; moved past the budget
// during a visit, the slice ends after that visit. No real time is read.
#include "app/engine/driver_polling.h"
#include "app/engine/engine_clock.h"

#include <cstdio>
#include <string>
#include <vector>

namespace {

using nexus::app::bus::ManualClock;
using nexus::app::engine::DriverPolling;
using nexus::app::engine::engine_steady_now;

int failures = 0;

void check(bool ok, const char* what) {
    if (!ok) {
        std::fprintf(stderr, "driver_polling_test: FAIL %s\n", what);
        ++failures;
    }
}

// A roster of `count` sessions named s00, s01, ... in order; next(after) is the first id after `after`,
// wrapping, as DriverSessionManager::next_session_id does.
struct Roster {
    std::vector<std::string> ids;
    explicit Roster(std::size_t count) {
        for (std::size_t i = 0; i < count; ++i) {
            ids.push_back((i < 10 ? "s0" : "s") + std::to_string(i));
        }
    }
    std::string next(const std::string& after) const {
        for (const auto& id : ids) {
            if (id > after) return id;
        }
        return ids.empty() ? std::string() : ids.front();
    }
};

std::uint64_t budget_ms() {
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(DriverPolling::kTimePerTick).count());
}

// Held still: however slow a visit, the slice ends only by the session cap or the wrap, never the budget.
void held_clock_never_ends_a_slice() {
    ManualClock clock;
    for (std::size_t sessions : {1u, 3u, 16u, 40u}) {
        Roster roster(sessions);
        DriverPolling polling;
        for (int tick = 0; tick < 50; ++tick) {
            std::size_t visits = 0;
            polling.tick([&](const std::string& after) { return roster.next(after); },
                         [&](const std::string&) { ++visits; },
                         [&] { return engine_steady_now(&clock); });
            const auto slice = polling.last_slice();
            const std::size_t want = sessions < DriverPolling::kSessionsPerTick ? sessions
                                                                                : DriverPolling::kSessionsPerTick;
            check(!slice.time_budget_reached, "a held clock never reaches the time budget");
            check(slice.visited == want && visits == want, "a held clock visits up to the cap or the roster");
        }
    }
}

// Each visit moves the clock past the budget: every slice ends after its first visit, and the next slice
// starts at the next session, so the whole roster is still visited in turn.
void advancing_past_budget_ends_the_slice() {
    ManualClock clock;
    Roster roster(5);
    DriverPolling polling;
    std::vector<std::string> order;
    for (int tick = 0; tick < 10; ++tick) {
        polling.tick([&](const std::string& after) { return roster.next(after); },
                     [&](const std::string& id) {
                         order.push_back(id);
                         clock.advance(budget_ms() + 1);
                     },
                     [&] { return engine_steady_now(&clock); });
        const auto slice = polling.last_slice();
        check(slice.time_budget_reached, "a visit past the budget ends the slice");
        check(slice.visited == 1, "the slice ends after the visit that spent the budget");
    }
    const std::vector<std::string> want{"s00", "s01", "s02", "s03", "s04", "s00", "s01", "s02", "s03", "s04"};
    check(order == want, "slices cut by the budget still go round the roster in order");
}

// The budget is exactly kTimePerTick of the injected clock: a visit of one millisecond less than the budget
// leaves room for another visit, and reaching the budget exactly ends the slice.
void budget_edge_is_the_injected_clock() {
    ManualClock clock;
    Roster roster(8);
    DriverPolling polling;
    const std::uint64_t step = budget_ms() - 1;  // 1 ms with the 2 ms budget
    polling.tick([&](const std::string& after) { return roster.next(after); },
                 [&](const std::string&) { clock.advance(step); },
                 [&] { return engine_steady_now(&clock); });
    const auto slice = polling.last_slice();
    check(slice.time_budget_reached, "reaching the budget exactly ends the slice");
    check(slice.visited == (budget_ms() + step - 1) / step, "visits fit the budget of the injected clock");
}

}  // namespace

int main() {
    check(budget_ms() >= 2, "the budget is at least two milliseconds, so the edge case has room");
    held_clock_never_ends_a_slice();
    advancing_past_budget_ends_the_slice();
    budget_edge_is_the_injected_clock();
    if (failures != 0) return 1;
    std::puts("driver_polling_test: poll budget follows the injected clock: passed");
    return 0;
}
