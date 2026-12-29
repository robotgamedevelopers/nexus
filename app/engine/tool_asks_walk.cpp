// A seeded walk over the real ToolAsks (tool_asks.h), for app/engine/models/ToolAskTrace.tla: one session's turns open and
// end, its AI asks, and the person's answers come in time or late; after each step, which ask is open and what each heard.
//
//   app_engine_tool_asks_walk <seed> <steps> <out.tla> [--faulty-<name>]
#include "app/engine/tool_asks.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <random>
#include <set>
#include <string>
#include <utility>
#include <vector>

int main(int argc, char** argv) {
    if (argc < 4) return 2;
    std::mt19937_64 rng(std::strtoull(argv[1], nullptr, 10));
    const int steps = std::atoi(argv[2]);
    const bool faulty = argc > 4 && std::strncmp(argv[4], "--faulty", 8) == 0;

    nexus::app::engine::ToolAsks asks;
    std::uint64_t turn = 0, turns = 0, minted = 0;
    std::set<std::uint64_t> held;                                   // asked for, and not answered by the person yet
    std::vector<std::pair<std::uint64_t, std::uint64_t>> got;       // (answer's ask, the ask it resolved)
    std::vector<std::uint64_t> dropped;
    std::uint64_t answering = 0;
    std::ofstream out(argv[3], std::ios::binary | std::ios::trunc);
    out << "---- MODULE ToolAskTraceData ----\nEXTENDS Integers, Sequences\nTrace == <<\n";
    for (int i = 0; i < steps; ++i) {
        std::string op = "none";
        std::uint64_t n = 0;
        switch (rng() % 5u) {
        case 0:
            if (turn == 0) {
                op = "open";
                turn = ++turns;
            }
            break;
        case 1:
            if (turn != 0) {
                op = "close";
                turn = 0;
                if (!faulty) asks.settle([&](const std::string&) { return turn; }, "refused: cancelled");
            }
            break;
        case 2:
        case 3: {
            const std::uint64_t next = minted + 1;
            const bool taken = asks.add(next, "7", turn, [&, next](const std::string& said) {
                if (said == "stored") got.emplace_back(answering, next);
                else dropped.push_back(next);
            });
            if (taken) {
                op = "ask";
                minted = next;
                held.insert(next);
            }
            break;
        }
        default:
            if (!held.empty()) {
                auto it = held.begin();
                std::advance(it, static_cast<long>(rng() % held.size()));
                n = answering = *it;
                held.erase(it);
                op = "answer";
                asks.answered(n, "stored");
            }
            break;
        }
        out << (i > 0 ? ",\n" : "") << "    [op |-> \"" << op << "\", n |-> " << n << ", turn |-> " << (turn != 0 ? "TRUE" : "FALSE")
            << ", open |-> " << (asks.open("7") ? "TRUE" : "FALSE") << ", asks |-> " << minted << ", got |-> {";
        for (std::size_t k = 0; k < got.size(); ++k) out << (k > 0 ? ", " : "") << "<<" << got[k].first << ", " << got[k].second << ">>";
        out << "}, dropped |-> {";
        for (std::size_t k = 0; k < dropped.size(); ++k) out << (k > 0 ? ", " : "") << dropped[k];
        out << "}]";
    }
    out << "\n>>\n====\n";
    std::printf("app_engine_tool_asks_walk seed=%s records %d, asks %llu, heard %zu, dropped %zu\n", argv[1], steps,
                static_cast<unsigned long long>(minted), got.size(), dropped.size());
    return !faulty && (got.empty() || dropped.empty()) ? 1 : 0;    // a walk that never did both checks too little
}
