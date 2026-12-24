// The frame pacer's cases with times (frame_pacer.h); its order of events is FramePacer.tla's.
#include "check.h"
#include "window/frame_pacer.h"

int main() {
    using nexus::core::window::FramePacer;
    using Answer = FramePacer::Answer;
    constexpr std::uint64_t ms = 1'000'000;
    FramePacer pacer(5000 * ms);
    std::uint64_t present = 0;

    // Nothing is asked for before the display ticks, and one tick is one frame.
    CHECK(!pacer.take(1, 0, present));
    pacer.display_ticked(8 * ms);
    CHECK(pacer.take(1, 0, present) && present == 8 * ms && pacer.in_flight() == 1);
    CHECK(!pacer.take(2, 1 * ms, present));
    // Unchanged is no answer from a window that has shown nothing, nor is any answer for another frame.
    CHECK(!pacer.answered(1, Answer::unchanged));
    CHECK(!pacer.answered(2, Answer::surface));
    CHECK(pacer.answered(1, Answer::surface) && pacer.has_surface());
    CHECK(!pacer.answered(1, Answer::surface));
    CHECK(!pacer.take(3, 5 * ms, present));

    // A frame longer than the display's interval: the ticks it covered are one frame due, asked for as it ends, for the
    // latest of them.
    pacer.display_ticked(16 * ms);
    CHECK(pacer.take(4, 8 * ms, present));
    pacer.display_ticked(24 * ms);
    pacer.display_ticked(32 * ms);
    CHECK(!pacer.take(5, 24 * ms, present));
    CHECK(pacer.answered(4, Answer::unchanged));
    CHECK(pacer.take(6, 25 * ms, present) && present == 32 * ms);
    CHECK(pacer.answered(6, Answer::surface) && !pacer.take(7, 26 * ms, present));

    // Hung: five seconds with no answer, and never while nothing is asked.
    CHECK(!pacer.overdue(100'000 * ms));
    pacer.display_ticked(0);
    CHECK(pacer.take(8, 1000 * ms, present) && present == 0);
    CHECK(!pacer.overdue(5999 * ms) && pacer.overdue(6000 * ms));
    return check::finish("frame_pacer_test");
}
