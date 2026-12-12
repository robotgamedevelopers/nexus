// Replay through TerminalPointerTrace.tla. The faulty walk loses the Shift-selection override at the caller.
#include "terminal_pointer.h"

#include <cstdlib>
#include <fstream>
#include <random>
#include <string_view>

int main(int argc, char** argv) {
    if (argc < 4 || argc > 5) return 2;
    const bool faulty = argc == 5;
    if (faulty && std::string_view(argv[4]) != "--faulty-shift") return 2;
    std::ofstream out(argv[3]);
    std::mt19937 rng(std::strtoul(argv[1], nullptr, 10));
    nexus::TerminalPointer pointer;
    using Event = nexus::TerminalPointer::Event;
    constexpr const char* names[] = {"press", "move", "release", "wheel"};
    auto bit = [&] { return (rng() & 1) != 0; };
    auto boolean = [](bool b) { return b ? "TRUE" : "FALSE"; };
    out << "---- MODULE TerminalPointerTraceData ----\nTrace == <<\n";
    for (int n = 0; n < std::atoi(argv[2]); ++n) {
        const unsigned kind = n == 0 ? 0 : rng() % 4;
        const unsigned id = 1 + rng() % 2;
        const bool grid = n == 0 || bit(), shift = n == 0 || bit(), reports = n == 0 || bit();
        const bool offered = pointer.route(Event(kind), id, grid, !faulty && shift, reports);
        out << (n ? ",\n" : "") << "[kind |-> \"" << names[kind] << "\", id |-> " << id
            << ", grid |-> " << boolean(grid) << ", shift |-> " << boolean(shift)
            << ", reports |-> " << boolean(reports) << ", offered |-> " << boolean(offered)
            << ", owner |-> " << pointer.owner().value_or(0) << "]";
    }
    out << "\n>>\n====\n";
    out.close();
    return out ? 0 : 1;
}
