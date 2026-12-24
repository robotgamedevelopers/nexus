#pragma once

#include <algorithm>
#include <chrono>

namespace nexus::app::engine {

// Time that passes only while the machine is awake. A child cannot answer while
// the machine sleeps, so a sleep must spend none of its budget: with this clock
// it does not, and no notice of a sleep or a wake is needed (one may never come).
// The desktop's main defines now(). Tests pass times and never read it.
// Core's own limit on one message (interface.h io_timeout_ms) still counts sleep.
struct AwakeClock {
    using duration = std::chrono::nanoseconds;
    using rep = duration::rep;
    using period = duration::period;
    using time_point = std::chrono::time_point<AwakeClock>;
    static constexpr bool is_steady = true;
    static time_point now() noexcept;
};

// Owned by the desktop loop: the deadlines of its two children, and when to
// start a new pair after a failure.
class RescueTime {
public:
    using Time = AwakeClock::time_point;
    static constexpr std::chrono::seconds budget{5};
    // A pair that ran this long after its first surface had recovered: the next
    // failure waits one second again. One that fails sooner waits longer.
    static constexpr std::chrono::seconds settled{30};

    void failed(Time now) {
        if (lived_ && now - lived_since_ >= settled) delay_ = std::chrono::seconds::zero();
        delay_ = delay_.count() == 0 ? std::chrono::seconds(1) : std::min(delay_ * 2, std::chrono::seconds(30));
        retry_ = now + delay_;
        recovering_ = true;
        lived_ = false;
    }
    // From a failure to the first surface of the pair that takes its place,
    // through hello, ready and the first frame request. Rescue stays up for it.
    bool recovering() const { return recovering_; }
    bool retry_due(Time now) const { return recovering_ && now >= retry_; }
    void surfaced(Time now) {
        recovering_ = false;
        if (!lived_) lived_since_ = now;
        lived_ = true;
    }

    void arm_frame(Time now) { frame_ = now + budget; }
    void arm_beat(Time now) { beat_ = now + budget; }
    // A hidden window draws nothing and answers a heartbeat instead. Its own
    // deadline: a beat answered must not keep an unanswered frame alive.
    void arm_window(Time now) { window_ = now + budget; }
    bool frame_expired(Time now) const { return now >= frame_; }
    bool beat_expired(Time now) const { return now >= beat_; }
    bool window_expired(Time now) const { return now >= window_; }

private:
    Time frame_{}, beat_{}, window_{}, retry_{}, lived_since_{};
    std::chrono::seconds delay_{0};
    bool recovering_ = false, lived_ = false;
};

}  // namespace nexus::app::engine
