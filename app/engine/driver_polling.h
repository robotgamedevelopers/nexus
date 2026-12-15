#pragma once

#include <chrono>
#include <cstddef>
#include <string>

namespace nexus::app::engine {

struct DriverPollSlice {
    std::size_t visited = 0;
    bool time_budget_reached = false;
};

// Count idle sessions too. Each synchronous visit finishes before yielding, so
// the time budget limits the start of another visit rather than interrupting one.
class DriverPolling {
public:
    static constexpr std::size_t kSessionsPerTick = 16;
    static constexpr auto kTimePerTick = std::chrono::milliseconds(2);

    template <typename Next, typename Visit, typename Now>
    void tick(Next&& next, Visit&& visit, Now&& now) {
        last_slice_ = {};
        const auto deadline = now() + kTimePerTick;
        std::string id = next(after_);
        const std::string first = id;
        while (!id.empty()) {
            visit(id);
            after_ = id;
            ++last_slice_.visited;
            if (last_slice_.visited == kSessionsPerTick) break;
            if (now() >= deadline) {
                last_slice_.time_budget_reached = true;
                break;
            }
            // The ordered scan wraps at most once. Stop before re-visiting
            // any session even when the tick can fit the entire roster.
            id = next(after_);
            if (id == first) break;
        }
    }

    DriverPollSlice last_slice() const noexcept { return last_slice_; }

private:
    std::string after_;
    DriverPollSlice last_slice_;
};

}  // namespace nexus::app::engine
