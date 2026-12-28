// Trace walk for engine/models/JobPause.tla: a seeded walk over real jobs of the real AsyncJobCoordinator (its manual
// executor: no threads, no time of its own), one after another, whose work declares its waits through a real JobPause. Each step moves the
// clock, begins or ends a wait, or has the coordinator check its deadlines. JobPauseTrace.tla checks that the job is
// timed out exactly when the model says. The walk fails if a case the model names was never met.
// --faulty-early: reports the job as timed out one look too early.
#include "app/engine/async_jobs.h"
#include "walk.h"

#include <cstdint>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

namespace engine = nexus::app::engine;

int main(int argc, char** argv) {
    walk::Args args;
    if (!walk::parse(argc, argv, args)) return 2;
    if (!args.faulty.empty() && args.faulty != "early") {
        std::fprintf(stderr, "unknown fault kind: %s\n", args.faulty.c_str());
        return 2;
    }
    constexpr std::uint64_t kLimit = 40;  // JobPauseTrace.cfg
    engine::AsyncJobCoordinator coord(/*manual_executor=*/true);
    const auto conn = coord.open_connection(1);
    std::shared_ptr<engine::JobPause> pause;
    std::uint64_t id = 0, started = 0;
    const auto submit = [&](std::uint64_t now) {
        started = now;
        pause = std::make_shared<engine::JobPause>();
        engine::AsyncJobSpec spec;
        spec.ai_name = "emma";
        spec.conn = conn;
        spec.tool_name = "nexus_mail";
        spec.started_at_ms = now;
        spec.deadline_ms = now + kLimit;
        spec.pause = pause;
        spec.work = [](const std::atomic<bool>&) { return std::string("read"); };
        return coord.submit(std::move(spec), &id).ok();
    };
    if (!submit(1000)) return 1;

    walk::Random rnd(args.seed);
    std::vector<std::string> records;
    std::uint64_t clock = 0, since = 0;  // the job's
    bool waiting = false, dead = false, fault_done = false;
    int spared_in_wait = 0, spared_after = 0, timed_out = 0;
    const auto record = [&](const char* op, bool seen) {
        records.push_back(std::string("[op |-> \"") + op + "\", seen |-> " + walk::boolean(seen) + ", dead |-> " +
                          walk::boolean(dead) + "]");
    };
    record("start", true);
    for (int step = 0; step < args.steps; ++step) {
        if (dead) {  // the next job, submitted where the clock now stands
            ++timed_out;
            if (!submit(started + clock)) return 1;
            clock = since = 0;
            waiting = dead = false;
            record("new_job", true);
            continue;
        }
        const unsigned pick = rnd.below(12);
        if (pick < 7) {
            ++clock;
            record("tick", false);
        } else if (pick < 9) {
            if (!waiting) {
                pause->begin();
                since = clock;
                record("begin", false);
            } else {
                pause->end(clock - since);
                record("end_first", false);
                record("end_second", false);
            }
            waiting = !waiting;
        } else {
            (void)coord.check_deadlines(started + clock);
            const auto job = coord.snapshot_job(id);
            dead = job && job->state == engine::AsyncJobState::timed_out;
            if (!dead && clock >= kLimit) {
                ++(waiting ? spared_in_wait : spared_after);
                if (args.faulty == "early" && !waiting && !fault_done) dead = fault_done = true;
            }
            record("take_time", false);
            record("read_flag", waiting);  // the flag up: the look ends here
            if (!waiting) record("read_total", true);
        }
    }
    if (timed_out < 3 || spared_in_wait == 0 || spared_after == 0) {
        std::fprintf(stderr, "walk: a case was never met: timed out %d, spared in a wait %d, after one %d\n", timed_out,
                     spared_in_wait, spared_after);
        return 1;
    }
    if (!args.faulty.empty() && !fault_done) return 1;
    coord.shutdown();
    return walk::write(args.out, "JobPauseTraceData", records, "") ? 0 : 1;
}
