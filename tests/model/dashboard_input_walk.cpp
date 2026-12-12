// Walk every pair of input states, including a field opening before the requested frame.
// The UIKit backend runs setEditing after laidOut and reclaims first responder on a change.
#include "keyboard_start.h"

#include <fstream>
#include <string_view>

namespace {
const char* bit(bool value) { return value ? "TRUE" : "FALSE"; }
}

int main(int argc, char** argv) {
    using namespace nexus;
    if (argc != 4 && argc != 5) return 2;
    const bool faulty = argc == 5 && std::string_view(argv[4]) == "--faulty-keep";
    if (argc == 5 && !faulty) return 2;
    std::ofstream out(argv[3]);
    out << "---- MODULE DashboardInputTraceData ----\nTrace == <<\n";
    TextInputStart input;
    bool held = true;
    bool editing = false;
    bool first = true;
    for (int from = 0; from < 4; ++from) {
        for (int to = 0; to < 4; ++to) {
            for (const int state : {from, to}) {
                const bool text = state & 1;
                const bool page = state & 2;
                const auto action = input.frameEnds(text, page);
                if (action == KeyboardStart::Present || (action == KeyboardStart::Release && !faulty)) held = false;
                if (editing != text) held = true;
                editing = text;
                if (!first) out << ",\n";
                first = false;
                out << "[text |-> " << bit(text) << ", dashboard |-> " << bit(page)
                    << ", held |-> " << bit(held) << ", requested |-> " << bit(action == KeyboardStart::Settle)
                    << ", editing |-> " << bit(input.editing) << "]";
            }
        }
    }
    out << "\n>>\n====\n";
    out.close();
    return out ? 0 : 1;
}
