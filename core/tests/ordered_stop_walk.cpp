// A seeded walk over the real OrderedStop (boot/ordered_stop.h), for core/models/CoreStopTrace.tla: one ordinary stop
// after another. The walk is the engine, the window and the clock, which counts in steps of 2 s as the model does.
// --faulty-early: the kill is asked for with a clock a wait ahead.
#include <string>
#include <vector>

#include "boot/ordered_stop.h"
#include "walk.h"

int main(int argc, char** argv) {
    walk::Args args;
    if (!walk::parse(argc, argv, args)) return 2;
    walk::Random rng(args.seed);
    std::vector<std::string> records;
    constexpr std::int64_t kUnit = 2000, kEngine = 4;
    std::size_t run = 0;
    bool hung_seen = false, saving_killed = false, saving_finished = false;
    while (records.size() < static_cast<std::size_t>(args.steps) + 1) {
        const std::int64_t start = 1000 + rng.below(100000);
        nexus::core::boot::OrderedStop stop(start);
        std::int64_t t = 0;
        std::string core = "waits", server = "ending", window = "ending", drivers = "run", step = rng.below(2) ? "spent" : "none";
        // First a slow save, then one that hangs, then an ordinary hung server. Leave the rest to the seed.
        if (run < 3) step = run == 2 ? "none" : "spent";
        const bool hung = run < 3 ? run != 0 : rng.below(3) == 0;
        const bool saving = step == "spent";
        const auto save_ms = saving ? nexus::core::boot::kLoginSaveMaxMs : 0;
        const auto finish_by = saving ? static_cast<std::int64_t>(save_ms) / kUnit : kEngine;
        const auto record = [&](const std::string& op) {
            records.push_back("[op |-> \"" + op + "\", t |-> " + std::to_string(t) + ", core |-> \"" + core + "\", server |-> \"" +
                              server + "\", window |-> \"" + window + "\", drivers |-> \"" + drivers + "\", step |-> \"" + step +
                              "\", hung |-> " + walk::boolean(hung) + ", next |-> " + walk::boolean(op == "next") + "]");
        };
        record(run == 0 ? "init" : "again");
        while (core != "gone") {
            const std::int64_t now = start + t * kUnit + (args.faulty == "early" ? 10000 : 0);
            const auto kill = stop.due(now, server != "ending", window != "ending", save_ms);
            if (kill.server) {
                server = "killed";
                if (hung && saving) saving_killed = true;
                if (hung && !saving) hung_seen = true;
                record("kill_server");
            }
            if (kill.window) { window = "killed"; record("kill_window"); }
            if (server != "ending" && window != "ending") { core = "gone"; record("core"); break; }
            const bool must = server == "ending" && !hung && (t >= finish_by || (drivers == "run" && t >= kEngine));
            const unsigned pick = must ? 0 : run == 0 ? 5 : rng.below(6);
            if (pick < 3 && server == "ending" && !hung) {
                if (drivers == "run") { drivers = "gone"; record("drivers"); }
                else if (step == "spent") {
                    if (t > 5) saving_finished = true;
                    step = "whole";
                    record("whole");
                } else { server = "gone"; record("engine"); }
            } else if (pick == 3 && window == "ending") {
                window = "gone";
                record("window");
            } else if (!must) {
                ++t;
                record("tick");
            }
        }
        record("next");
        ++run;
    }
    if (args.faulty.empty() && (!saving_killed || !saving_finished || !hung_seen)) {
        std::fprintf(stderr, "ordered_stop_walk: seed %u missed a slow save or a hung engine\n", args.seed);
        return 1;
    }
    return walk::write(args.out, "CoreStopTraceData", records, "") ? 0 : 1;
}
