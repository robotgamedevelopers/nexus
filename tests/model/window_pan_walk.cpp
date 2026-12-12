// Drive the actual gesture owner. The two transcript pages reuse a layout node.
// The negative control omits the tab change at the call to leave.
#include "window_pan.h"

#include <cstdlib>
#include <fstream>
#include <random>
#include <string_view>

int main(int argc, char** argv) {
    const bool fault = argc == 5 && std::string_view(argv[4]) == "--faulty-tab";
    if (!fault && argc != 4) return 2;
    std::mt19937 random(static_cast<unsigned>(std::strtoul(argv[1], nullptr, 10)));
    const int n = std::atoi(argv[2]);
    std::ofstream out(argv[3]);
    out << "---- MODULE WindowPanTraceData ----\nTrace == <<\n";
    constexpr const char* names[] = {"first", "second", "help", "picker"};
    constexpr unsigned port[] = {1, 1, 2, 3};
    unsigned page = 0;
    nexus::WindowPan route;
    for (int i = 0; i < n; ++i) {
        const unsigned event = i < 3 ? static_cast<unsigned>(i) : static_cast<unsigned>(random() % 3);
        if (event == 0) route.begin(port[page], page);
        if (event == 1) {
            const unsigned previous = page;
            page = i == 1 ? 1 : (page + 1 + static_cast<unsigned>(random() % 3)) % 4;
            route.leave(port[page], fault ? previous : page);
        }
        const bool moved = event == 2 && !route.discarded() && route.owns(port[page]);
        out << (i ? ",\n" : "") << "[event |-> " << event << ", page |-> \"" << names[page]
            << "\", discarded |-> " << (route.discarded() ? "TRUE" : "FALSE")
            << ", moved |-> " << (moved ? "TRUE" : "FALSE") << "]";
    }
    out << "\n>>\n====\n";
    return out.good() ? 0 : 1;
}
