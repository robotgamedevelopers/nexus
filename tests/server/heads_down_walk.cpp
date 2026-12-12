// The server's actual FIFO. No driver process is started, so the first released prompt stays waiting.
#include <cstdlib>
#include <fstream>
#include <optional>
#include <string>
#include <string_view>

#include "server/supervisor.h"

int main(int argc, char** argv) {
    using namespace nexus::server;
    if (argc < 4 || argc > 5 || (argc == 5 && std::string_view(argv[4]) != "--faulty-skip-stop")) return 2;
    const bool faulty = argc == 5;
    const auto seed = std::strtoul(argv[1], nullptr, 10);
    const auto count = std::strtoul(argv[2], nullptr, 10);
    std::ofstream trace(argv[3]);
    trace << "---- MODULE HeadsDownTraceData ----\nTrace == <<\n";
    Config cfg;
    cfg.name = "ada";
    cfg.command = {"driver"};
    cfg.cwd = "/work";
    cfg.limited = false;
    std::optional<Supervisor> sup;
    Millis now = 1000;
    unsigned reports = 0;
    std::string released = "0";
    for (unsigned long i = 0; i < count; ++i) {
        const auto phase = i % 9;
        Output out;
        std::string_view action;
        if (phase == 0) {
            sup.emplace(cfg, nexus::sync::DriverState{}, now, &out);
            reports = 0;
            released = "0";
        }
        if (phase == 0 || phase == 3) {
            action = "arm";
            out = sup->armHeadsDown(now, 2);
        } else if (phase == 1 || phase == 4 || phase == 5) {
            action = "enqueue";
            out = sup->queued(std::to_string(sup->queue().size() + 1), now);
        } else if (phase == 6 && (seed + i / 9) % 2 == 1) {
            action = "stop";
            if (!faulty) out = sup->blankSlate(now);
        } else if (phase == 8) {
            action = "reset";
            sup.emplace(cfg, nexus::sync::DriverState{}, now, &out);
            reports = 0;
            released = "0";
        } else {
            action = "tick";
            out = sup->tick(++now);
        }
        for (const auto& e : out.effects) {
            if (e.what == Effect::What::Prompt) released = e.text;
            if (e.what == Effect::What::Notice && e.answer) ++reports;
        }
        if (i) trace << ",\n";
        trace << "[action |-> \"" << action << "\", seen |-> [armed |-> " << (sup->headsDown() ? "TRUE" : "FALSE")
              << ", queue |-> <<";
        for (std::size_t j = 0; j < sup->queue().size(); ++j) trace << (j ? "," : "") << sup->queue()[j];
        trace << ">>, released |-> " << released << ", reports |-> " << reports << "]]";
    }
    trace << "\n>>\n====\n";
    return trace ? 0 : 1;
}
