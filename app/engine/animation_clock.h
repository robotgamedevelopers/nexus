#pragma once

#include <chrono>
#include <cstdint>
#include <optional>

namespace nexus::app::engine {

class AnimationClock {
public:
    using Clock = std::chrono::steady_clock;

    struct Sample {
        double delta_sec = 0.0;
        std::uint64_t step = 0;
    };

    Sample sample(Clock::time_point now = Clock::now()) noexcept {
        if (!start_) {
            start_ = now;
            previous_ = now;
            return {};
        }
        // Preserve the renderer's nominal 60 steps per second at any presentation rate.
        using Step = std::chrono::duration<std::uint64_t, std::ratio<1, 60>>;
        const auto step = std::chrono::duration_cast<Step>(now - *start_).count();
        const double delta_sec = std::chrono::duration<double>(now - previous_).count();
        previous_ = now;
        return {delta_sec, step};
    }

private:
    std::optional<Clock::time_point> start_;
    Clock::time_point previous_{};
};

}  // namespace nexus::app::engine
