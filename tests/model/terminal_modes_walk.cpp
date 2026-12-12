// Feed the server parser split DECSET/DECRST lists. The broken caller sorts parameters before feeding,
// losing the order in which the program selected its tracking mode.
#include "server/terminal_screen.h"

#include <cstdlib>
#include <fstream>
#include <random>
#include <string>
#include <string_view>
#include <utility>

int main(int argc, char** argv) {
    if (argc < 4 || argc > 5) return 2;
    const bool faulty = argc == 5;
    if (faulty && std::string_view(argv[4]) != "--faulty-order") return 2;
    std::ofstream out(argv[3]);
    std::mt19937 rng(std::strtoul(argv[1], nullptr, 10));
    nexus::server::TerminalModes modes;
    constexpr unsigned choices[] = {9, 1000, 1002, 1003, 1006};
    out << "---- MODULE TerminalMouseModesTraceData ----\nTrace == <<\n";
    for (int n = 0; n < std::atoi(argv[2]); ++n) {
        unsigned a = n == 0 ? 1003 : choices[rng() % 5];
        unsigned b = n == 0 ? 1000 : choices[rng() % 5];
        const bool on = n == 0 || (rng() & 1) != 0;
        out << (n ? ",\n" : "") << "[a |-> " << a << ", b |-> " << b << ", on |-> " << (on ? "TRUE" : "FALSE");
        if (faulty && a > b) std::swap(a, b);
        const std::string bytes = "\x1b[?" + std::to_string(a) + ";" + std::to_string(b) + (on ? "h" : "l");
        const auto cut = rng() % bytes.size();
        modes.feed(std::string_view(bytes).substr(0, cut));
        modes.feed(std::string_view(bytes).substr(cut));
        out << ", observed |-> {" << modes.text() << "}]";
    }
    out << "\n>>\n====\n";
    out.close();
    return out ? 0 : 1;
}
