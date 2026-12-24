// A seeded walk over the real PageTurns (page_turns.h) for models/AppPageTurnsTrace.tla: the window's hand-overs and its
// close, and the page's thread's turns, some with a script that ends only when it is told to; every field after each.
//
//   app_page_turns_walk <seed> <steps> <out> [--faulty-unstopped]     the walk of a navigation that ends no script
#include "page_turns.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <random>
#include <string>

int main(int argc, char** argv) {
    if (argc < 4) return 2;
    std::mt19937_64 rng(std::strtoull(argv[1], nullptr, 10));
    const int steps = std::atoi(argv[2]);
    const bool faulty = argc > 4 && std::string(argv[4]) == "--faulty-unstopped";
    nexus::app::window::PageTurns turns;
    std::uint64_t turn = 0;
    std::string running = "no";
    std::ofstream out(argv[3], std::ios::binary | std::ios::trunc);
    out << "---- MODULE AppPageTurnsTraceData ----\nEXTENDS Integers, Sequences\nTrace == <<\n";
    const auto truth = [](bool b) { return b ? "TRUE" : "FALSE"; };
    int written = 0;
    while (written < steps) {
        std::string did;
        const auto roll = rng() % 8u;
        if (roll < 3) {
            const bool nav = rng() % 3u == 0u;
            (void)turns.post(nav);
            if (faulty && nav) turns.stop = false;
            did = std::string("op |-> \"post\", nav |-> ") + truth(nav);
        } else if (roll < 5 && running == "no") {
            turn = turns.take();
            running = rng() % 2u == 0u ? "short" : "endless";
            did = "op |-> \"take\", kind |-> \"" + running + "\"";
        } else if (roll < 7 && (running == "short" || (running == "endless" && turns.stop))) {
            turns.finish(turn);
            running = "no";
            did = "op |-> \"finish\"";
        } else if (roll == 7 && !turns.ending && written > steps * 3 / 4) {
            turns.end();
            did = "op |-> \"end\"";
        } else {
            continue;
        }
        out << (written++ > 0 ? ",\n" : "") << "    [" << did << ", posted |-> " << turns.posted << ", taken |-> " << turns.taken
            << ", done |-> " << turns.done << ", navigated |-> " << turns.navigated << ", stop |-> " << truth(turns.stop)
            << ", ending |-> " << truth(turns.ending) << ", current |-> " << truth(turns.current()) << "]";
    }
    out << "\n>>\n====\n";
    out.close();
    std::printf("app_page_turns_walk seed=%s records %d\n", argv[1], written);
    return out.good() ? 0 : 1;
}
