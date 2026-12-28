// A seeded walk over the real DriverEnding (driver_ending.h), for app/drivers/models/AppDriverEndingTrace.tla: one
// driver after another, deaf or not, second by second. --faulty-hasty: the clock it is told runs a grace ahead.
#include "app/drivers/driver_ending.h"
#include "core/tests/walk.h"

#include <string>
#include <vector>

int main(int argc, char** argv) {
    using nexus::app::drivers::DriverEnding;
    walk::Args args;
    if (!walk::parse(argc, argv, args)) return 2;
    walk::Random rng(args.seed);
    std::vector<std::string> records;
    bool killed = false, first = true;
    while (records.size() < static_cast<std::size_t>(args.steps) + 1) {
        std::uint64_t now = 5000 + rng.below(100000);
        DriverEnding ending(now);
        const bool deaf = rng.below(3) == 0;
        std::string phase = "closed", driver = "runs";
        bool done = false;
        int waited = 0;
        const auto record = [&](const char* op) {
            records.push_back(std::string("[op |-> \"") + op + "\", phase |-> \"" + phase + "\", driver |-> \"" + driver +
                              "\", deaf |-> " + walk::boolean(deaf) + ", done |-> " + walk::boolean(done) + ", waited |-> " +
                              std::to_string(waited) + "]");
        };
        record(first ? "init" : "again");
        first = false;
        while (!done) {
            switch (ending.step(now + (args.faulty == "hasty" ? 2000 : 0), driver == "gone")) {
                case DriverEnding::Act::terminate: phase = "termed"; waited = 0; record("term"); break;
                case DriverEnding::Act::kill: phase = "killed"; waited = 0; driver = "gone"; killed = true; record("kill"); break;
                case DriverEnding::Act::done: done = true; record("done"); break;
                case DriverEnding::Act::wait:
                    if (!deaf && rng.below(4) == 0) { driver = "gone"; record("exits"); }
                    else { now += 1000; ++waited; record("second"); }
                    break;
            }
        }
    }
    if (!killed) {
        std::fprintf(stderr, "driver_ending_walk: seed %u killed no driver\n", args.seed);
        return 1;
    }
    return walk::write(args.out, "AppDriverEndingTraceData", records, "") ? 0 : 1;
}
