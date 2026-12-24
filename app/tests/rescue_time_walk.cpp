#include "app/engine/rescue_time.h"
#include "walk.h"

#include <chrono>
#include <string>
#include <vector>

using nexus::app::engine::RescueTime;
using namespace std::chrono_literals;

#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "failed: %s\n", #x); return 1; } } while (false)

int main(int argc, char** argv) {
    RescueTime timers;
    RescueTime::Time now{};
    if (argc == 1) {
        CHECK(!timers.retry_due(now));
        timers.arm_beat(now);
        timers.arm_frame(now + 1s);
        CHECK(timers.beat_expired(now + 5s));
        CHECK(!timers.frame_expired(now + 5s));
        timers.arm_window(now + 2s);
        timers.arm_beat(now + 6s);
        CHECK(!timers.window_expired(now + 6999ms) && timers.window_expired(now + 7s));
        timers.suspend();
        now += 12h;
        CHECK(!timers.frame_expired(now) && !timers.beat_expired(now) && !timers.window_expired(now));
        timers.wake(now);
        CHECK(!timers.frame_expired(now + 4999ms) && !timers.beat_expired(now + 4999ms));
        CHECK(!timers.window_expired(now + 4999ms) && timers.window_expired(now + 5s));
        CHECK(timers.frame_expired(now + 5s) && timers.beat_expired(now + 5s));

        for (auto delay : {1s, 2s, 4s, 8s, 16s, 30s, 30s}) {
            timers.failed(now);
            now += delay;
            CHECK(!timers.retry_due(now - 1ms));
            CHECK(timers.retry_due(now));
        }
        timers.suspend();
        CHECK(!timers.retry_due(now));
        timers.wake(now);
        CHECK(timers.retry_due(now));
        timers.recovered();
        CHECK(!timers.retry_due(now + 1h) && !timers.recovering());
        timers.failed(now);
        CHECK(timers.retry_due(now + 1s));
        return 0;
    }

    walk::Args args;
    if (!walk::parse(argc, argv, args)) return 2;
    walk::Random random(args.seed);
    std::vector<std::string> records;
    for (int i = 0; i <= args.steps; ++i) {
        std::string op = "init";
        if (i > 0) {
            switch (random.below(15)) {
                case 0: op = "suspend"; timers.suspend(); break;
                case 1: op = "wake"; timers.wake(now); break;
                case 2: op = "fail"; timers.failed(now); break;
                case 3: op = "recover"; timers.recovered(); break;
                case 4: op = "frame"; timers.arm_frame(now); break;
                case 5: op = "beat"; timers.arm_beat(now); break;
                case 6: op = "window"; timers.arm_window(now); break;
                default: op = "tick"; now += 1s; break;
            }
        }
        const bool frame = timers.frame_expired(now);
        records.push_back("[op |-> \"" + op + "\", asleep |-> " + walk::boolean(timers.asleep()) +
                          ", recovering |-> " + walk::boolean(timers.recovering()) +
                          ", retry |-> " + walk::boolean(timers.retry_due(now)) +
                          ", frame |-> " + walk::boolean(i == 5 && args.faulty == "frame" ? !frame : frame) +
                          ", beat |-> " + walk::boolean(timers.beat_expired(now)) +
                          ", window |-> " + walk::boolean(timers.window_expired(now)) + "]");
    }
    return walk::write(args.out, "RescueTimeTraceData", records, "") ? 0 : 1;
}
