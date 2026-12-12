// Exercise adjacent readings (including gaps, resets and decreases) in a seeded order.
// The reversed witness bills the entire previous session on its first resumed turn.
#include "server/turn_cost.h"

#include <cstdlib>
#include <fstream>
#include <optional>
#include <random>
#include <string_view>

int main(int argc, char** argv) {
    const bool faulty = argc == 5 && std::string_view(argv[4]) == "--faulty-resume";
    if (argc != 4 && !faulty) return 2;
    std::ofstream out(argv[3]);
    std::minstd_rand random(static_cast<unsigned>(std::strtoul(argv[1], nullptr, 10)));
    const int steps = std::atoi(argv[2]);
    nexus::server::TurnCost meter;
    out << "---- MODULE TurnCostData ----\nEXTENDS Integers\nTrace == <<\n";
    for (int i = 0; i < steps; ++i) {
        // Force a resumed positive balance before the random walk so the witness is deterministic.
        const int action = i == 0 ? 0 : i == 1 ? 5 : static_cast<int>(random() % 7);
        const char* kind = action == 0 ? "resume" : action == 1 ? "fresh" : "done";
        const int total = action < 3 ? -1 : action - 3;
        std::optional<double> cost;
        if (action < 2) meter.start(action == 0 && !faulty);
        else cost = meter.finish(total < 0 ? std::nullopt : std::optional<double>{static_cast<double>(total)});
        if (i) out << ",\n";
        out << "[kind |-> \"" << kind << "\", total |-> " << total << ", charge |-> " << cost.value_or(-1) << "]";
    }
    out << "\n>>\n====\n";
    out.close();
    return out ? 0 : 1;
}
