// Replay through TerminalPointerTrace.tla. Either lose Shift at the caller or disable ownership at release.
#define NEXUS_TERMINAL_POINTER_WALK 1
#include "terminal_pointer.h"

#include <cstdlib>
#include <fstream>
#include <random>
#include <string_view>

int main(int argc, char** argv) {
    if (argc < 4 || argc > 5) return 2;
    const std::string_view fault = argc == 5 ? argv[4] : "";
    if (!fault.empty() && fault != "--faulty-shift" && fault != "--faulty-orphan") return 2;
    std::ofstream out(argv[3]);
    std::mt19937 rng(std::strtoul(argv[1], nullptr, 10));
    nexus::TerminalPointer pointer;
    pointer.allowOrphan = fault == "--faulty-orphan";
    using Event = nexus::TerminalPointer::Event;
    constexpr const char* names[] = {"press", "move", "release", "wheel"};
    auto bit = [&] { return (rng() & 1) != 0; };
    auto boolean = [](bool b) { return b ? "TRUE" : "FALSE"; };
    out << "---- MODULE TerminalPointerTraceData ----\nTrace == <<\n";
    for (int n = 0; n < std::atoi(argv[2]); ++n) {
        // Shift leaves the first press with the view. Its release has no program owner.
        const unsigned kind = n == 0 ? 0 : n == 1 ? 2 : rng() % 4;
        const unsigned id = n < 2 ? 1 : 1 + rng() % 2;
        const bool grid = n < 2 || bit(), shift = n < 2 ? n == 0 : bit(), reports = n < 2 || bit();
        const bool offered = pointer.route(Event(kind), id, grid, fault != "--faulty-shift" && shift, reports);
        out << (n ? ",\n" : "") << "[kind |-> \"" << names[kind] << "\", id |-> " << id
            << ", grid |-> " << boolean(grid) << ", shift |-> " << boolean(shift)
            << ", reports |-> " << boolean(reports) << ", offered |-> " << boolean(offered)
            << ", owner |-> " << pointer.owner().value_or(0) << "]";
    }
    out << "\n>>\n====\n";
    out.close();
    return out ? 0 : 1;
}
