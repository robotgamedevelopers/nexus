// A capacity-three or -four Prax scrollback under two readers. Row text names its absolute line.
// Each step observes both real projections, even when only the other reader scrolled.
#include <array>
#include <cstdlib>
#include <fstream>
#include <random>
#include <string_view>

#include "server/terminal_screen.h"

int main(int argc, char** argv) {
    if (argc != 4 && argc != 5) return 2;
    const unsigned seed = std::strtoul(argv[1], nullptr, 10);
    const unsigned steps = std::strtoul(argv[2], nullptr, 10);
    const bool faulty = argc == 5;
    const int path = std::string_view(argv[3]) == "--faulty-shared" ? 4 : 3;
    if (path >= argc || (faulty && path == 3 && std::string_view(argv[4]) != "--faulty-shared")) return 2;
    std::ofstream out(argv[path]);
    const unsigned limit = steps + 1;
    PrVtermDesc desc{};
    desc.extent = {20, 2};
    desc.scrollback = 3 + seed % 2;
    PrVterm* vt = prVtermCreate(&desc);
    auto write = [vt](std::string_view s) {
        prVtermWrite(vt, {reinterpret_cast<const std::uint8_t*>(s.data()), s.size()});
    };
    write("0\r\n1");
    std::minstd_rand rng(seed);
    std::array<nexus::server::TerminalPages, 2> links;
    const auto link = [&](unsigned index) -> nexus::server::TerminalPages& { return links[faulty ? 0 : index]; };
    constexpr nexus::sync::TerminalId id = 1;
    unsigned top = 0;
    out << "---- MODULE TerminalScrollTraceData ----\nCapacity == " << desc.scrollback
        << "\nLimit == " << limit << "\nWalk == <<\n";
    for (unsigned i = 0; i <= steps; ++i) {
        unsigned reader = 0;
        unsigned anchor = limit;
        if (i) {
            out << ",\n";
            reader = i == 1 ? 0 : i == 2 ? 1 : rng() % 3;
            if (!reader) {
                ++top;
                write("\r\n" + std::to_string(top + 1));
            } else {
                anchor = i == 2 ? 0 : rng() % 4 == 0 ? limit : rng() % top;
                nexus::sync::Action action;
                action.kind = nexus::sync::ActionKind::TerminalScroll;
                action.terminal = id;
                action.request = anchor == limit ? 0 : anchor + 1;
                link(reader - 1).accepted(action);
            }
        }
        auto live = std::make_shared<nexus::sync::TerminalView>();
        live->id = id;
        live->oldestLine = prVtermScrollbackDropped(vt);
        live->viewport = live->liveLine = live->oldestLine + prVtermScrollbackCount(vt);
        live->columns = desc.extent.x;
        live->rows = desc.extent.y;
        for (unsigned r = 0; r < 2; ++r)
            live->lines.push_back(std::make_shared<const std::string>(nexus::server::paintRow(vt, r)));
        out << "[reader |-> " << reader << ", anchor |-> " << anchor << ", oldest |-> " << live->oldestLine
            << ", pages |-> <<";
        for (unsigned j = 0; j < 2; ++j) {
            const auto page = link(j).project(vt, live);
            if (j) out << ", ";
            out << "<<" << *page->lines[0] << ", " << *page->lines[1] << ">>";
        }
        out << ">>]";
    }
    out << "\n>>\n====\n";
    prVtermDestroy(vt);
    return out ? 0 : 1;
}
