// nexus core, layer 8: when the application's window is asked for its next frame (roadmap row 4.10). The display's own
// ticks drive it, in place of a sleep: each tick of the display makes one frame due, and one frame is in flight at a
// time. A tick that comes while a frame is in flight stays due and is asked for as soon as the answer comes, so a frame
// that takes longer than the display's interval costs no more than its own time. An answer is taken only for the frame in
// flight: a surface, or "unchanged" (interface minor 1), which leaves the last surface up.
// Its rules are FramePacer.tla in core/models, checked against this code by core/tests/frame_pacer_walk.cpp.
//
// No clock of its own: the time is an argument, in nanoseconds of std::chrono::steady_clock.
#pragma once

#include <cstdint>

namespace nexus::core::window {

class FramePacer {
public:
    enum class Answer : std::uint8_t { surface, unchanged };

    // How long a window may take over one frame before it is taken for hung.
    explicit FramePacer(std::uint64_t budget_ns) noexcept : budget_ns_(budget_ns) {}

    // The display ticked; what is drawn now is shown at `present_at_ns` (0: not known).
    void display_ticked(std::uint64_t present_at_ns) noexcept {
        due_ = true;
        present_at_ns_ = present_at_ns;
    }

    // Whether to ask for a frame now, and if so it is in flight, as `frame` (never 0), until answered.
    bool take(std::uint64_t frame, std::uint64_t now_ns, std::uint64_t& present_at_ns) noexcept {
        if (!due_ || in_flight_ != 0 || frame == 0) return false;
        due_ = false;
        in_flight_ = frame;
        deadline_ns_ = now_ns + budget_ns_;
        present_at_ns = present_at_ns_;
        return true;
    }

    // The window's answer for `frame`. False: that frame is not in flight, or "unchanged" with no surface up yet.
    bool answered(std::uint64_t frame, Answer answer) noexcept {
        if (in_flight_ == 0 || frame != in_flight_) return false;
        if (answer == Answer::unchanged && !has_surface_) return false;
        has_surface_ = true;
        in_flight_ = 0;
        return true;
    }

    bool overdue(std::uint64_t now_ns) const noexcept { return in_flight_ != 0 && now_ns >= deadline_ns_; }
    std::uint64_t in_flight() const noexcept { return in_flight_; }
    bool due() const noexcept { return due_; }
    bool has_surface() const noexcept { return has_surface_; }

private:
    std::uint64_t budget_ns_;
    std::uint64_t in_flight_ = 0, deadline_ns_ = 0, present_at_ns_ = 0;
    bool due_ = false, has_surface_ = false;
};

}  // namespace nexus::core::window
