// A seeded walk over the real PressOwner (press_owner.h), for app/engine/models/EngineWindowPressTrace.tla: its state
// and its answer after every step.
//
//   app_engine_window_press_walk <seed> <steps> <out.tla> [--faulty-<name>]
#include "app/engine/press_owner.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <random>
#include <string>

using nexus::app::engine::PressOwner;

namespace {

const char* name(PressOwner::Owner o) {
    switch (o) {
    case PressOwner::Owner::None: return "none";
    case PressOwner::Owner::Page: return "page";
    case PressOwner::Owner::Element: return "element";
    case PressOwner::Owner::Kit: return "kit";
    }
    return "?";
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 4) return 2;
    std::mt19937_64 rng(std::strtoull(argv[1], nullptr, 10));
    const int steps = std::atoi(argv[2]);
    const bool faulty = argc > 4 && std::strncmp(argv[4], "--faulty", 8) == 0;
    const auto yes = [](bool b) { return b ? "TRUE" : "FALSE"; };
    PressOwner press;
    std::ofstream out(argv[3], std::ios::binary | std::ios::trunc);
    out << "---- MODULE EngineWindowPressTraceData ----\nEXTENDS Integers, Sequences\nTrace == <<\n";
    for (int i = 0; i < steps; ++i) {
        const bool taken = rng() % 4u == 0, page = rng() % 2u == 0;
        PressOwner::Route route;
        const char* op = "move";
        switch (rng() % 9u) {
        case 0:
        case 1: op = "down"; route = press.down(taken, page); break;
        case 2: op = "up"; route = press.up(taken, page); break;
        case 3: op = page ? "covered" : "cancel"; route = press.cancel(page); break;
        case 4:
            op = "escape";   // window_host.cpp input: Escape cancels only a press the window holds
            if (press.held()) route = press.cancel(false);
            break;
        case 5: op = "give"; press.give_to_kit(); break;
        default: route = press.move(taken, page); break;
        }
        bool hover = press.hovering();
        if (faulty && i == 0) hover = !hover;
        out << (i > 0 ? ",\n" : "") << "    [op |-> \"" << op << "\", taken |-> " << yes(taken) << ", page |-> " << yes(page)
            << ", owner |-> \"" << name(press.owner()) << "\", hover |-> " << yes(hover) << ", to |-> \"" << name(route.to)
            << "\", leave |-> " << yes(route.leave) << "]";
    }
    out << "\n>>\n====\n";
    std::printf("app_engine_window_press_walk seed=%s records %d\n", argv[1], steps);
    return 0;
}
