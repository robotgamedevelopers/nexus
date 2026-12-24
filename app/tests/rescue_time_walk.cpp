#include "app/engine/rescue_time.h"
#include "walk.h"

#include <chrono>
#include <string>
#include <vector>

using nexus::app::engine::RescueTime;
using namespace std::chrono_literals;

#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "line %d failed: %s\n", __LINE__, #x); return 1; } } while (false)

namespace {
int unit() {
    RescueTime timers;
    RescueTime::Time now{};
    CHECK(!timers.recovering() && !timers.retry_due(now + 1h));
    timers.arm_beat(now);
    timers.arm_frame(now + 1s);
    timers.arm_window(now + 2s);
    CHECK(!timers.beat_expired(now + 4999ms) && timers.beat_expired(now + 5s));
    CHECK(!timers.frame_expired(now + 5999ms) && timers.frame_expired(now + 6s));
    CHECK(!timers.window_expired(now + 6999ms) && timers.window_expired(now + 7s));

    // Pairs that never show a surface.
    for (auto delay : {1s, 2s, 4s, 8s, 16s, 30s, 30s}) {
        timers.failed(now);
        CHECK(timers.recovering());
        now += delay;
        CHECK(!timers.retry_due(now - 1ms));
        CHECK(timers.retry_due(now));
    }
    timers.surfaced(now);
    CHECK(!timers.recovering() && !timers.retry_due(now + 1h));
    // One that dies soon after its first surface, however many it showed, does not start the delays again.
    now += 29s;
    timers.surfaced(now);
    timers.failed(now);
    CHECK(!timers.retry_due(now + 29999ms) && timers.retry_due(now + 30s));
    // One that settled does, counted from its first surface and not from its last.
    timers.surfaced(now);
    now += 15s;
    timers.surfaced(now);
    now += 15s;
    timers.failed(now);
    CHECK(!timers.retry_due(now + 999ms) && timers.retry_due(now + 1s));
    return 0;
}
}  // namespace

int main(int argc, char** argv) {
    if (argc == 1) return unit();

    walk::Args args;
    if (!walk::parse(argc, argv, args)) return 2;
    walk::Random random(args.seed);
    RescueTime timers;
    RescueTime::Time now{};
    std::vector<std::string> records;
    // Runs of failures reach the longest delay, and quiet runs let a pair settle.
    int failing = 0, quiet = 0;
    for (int i = 0; i <= args.steps; ++i) {
        std::string op = "init";
        if (i > 0) {
            if (failing == 0 && quiet == 0) {
                if (random.below(40) == 0) failing = 7;
                else if (random.below(40) == 0) quiet = 32;
            }
            const auto pick = failing > 0 ? 0u : quiet > 0 ? 9u : random.below(15);
            if (failing > 0) --failing;
            if (quiet > 0) --quiet;
            switch (pick) {
                case 0: op = "fail"; timers.failed(now); break;
                case 1: case 2: op = "surface"; timers.surfaced(now); break;
                case 3: op = "frame"; timers.arm_frame(now); break;
                case 4: op = "beat"; timers.arm_beat(now); break;
                case 5: op = "window"; timers.arm_window(now); break;
                default: op = "tick"; now += 1s; break;
            }
        }
        const bool frame = timers.frame_expired(now);
        records.push_back("[op |-> \"" + op + "\", recovering |-> " + walk::boolean(timers.recovering()) +
                          ", retry |-> " + walk::boolean(timers.retry_due(now)) +
                          ", frame |-> " + walk::boolean(i == 5 && args.faulty == "frame" ? !frame : frame) +
                          ", beat |-> " + walk::boolean(timers.beat_expired(now)) +
                          ", window |-> " + walk::boolean(timers.window_expired(now)) + "]");
    }
    return walk::write(args.out, "RescueTimeTraceData", records, "") ? 0 : 1;
}
