#pragma once

#include <algorithm>
#include <chrono>

namespace nexus::app::engine {

// Owned by the desktop loop. A replacement is still recovering through hello,
// ready and the first frame request. Only a submitted surface ends backoff.
class RescueTime {
public:
    using Time = std::chrono::steady_clock::time_point;
    static constexpr auto budget = std::chrono::seconds(5);

    void failed(Time now) {
        delay_ = recovering() ? std::min(delay_ * 2, std::chrono::seconds(30)) : std::chrono::seconds(1);
        retry_ = now + delay_;
    }
    bool recovering() const { return delay_.count() != 0; }
    bool retry_due(Time now) const { return !asleep_ && recovering() && now >= retry_; }
    void recovered() { delay_ = std::chrono::seconds::zero(); }

    void suspend() { asleep_ = true; }
    bool asleep() const { return asleep_; }
    void wake(Time now) {
        asleep_ = false;
        // Keep the outstanding frame number and heartbeat round. Their
        // replies can still arrive. Neither has spent its budget asleep.
        arm_frame(now);
        arm_beat(now);
    }
    void arm_frame(Time now) { frame_ = now + budget; }
    void arm_beat(Time now) { beat_ = now + budget; }
    bool frame_expired(Time now) const { return !asleep_ && now >= frame_; }
    bool beat_expired(Time now) const { return !asleep_ && now >= beat_; }

private:
    Time frame_{}, beat_{}, retry_{};
    std::chrono::seconds delay_{0};
    bool asleep_ = false;
};

}  // namespace nexus::app::engine
