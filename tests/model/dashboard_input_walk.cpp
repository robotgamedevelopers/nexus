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
    for (int from = 0; from < 8; ++from) {
        for (int to = 0; to < 8; ++to) {
            for (const int state : {from, to}) {
                const bool text = state & 1;
                const bool page = state & 2;
                const bool hardware = state & 4;
                bool continued = false;
                const bool requested = input.laidOut(text, page, hardware, [&](bool keep) {
                    // Plant a platform adapter that ignores resignation. A field's transition can
                    // mask it, so the trace must reach an already settled touch-only Dashboard.
                    if (!faulty || keep) held = keep;
                }, [&] {
                    continued = true;
                    return false;
                });
                if (editing != text) held = true;
                editing = text;
                if (!first) out << ",\n";
                first = false;
                out << "[text |-> " << bit(text) << ", dashboard |-> " << bit(page)
                    << ", hardware |-> " << bit(hardware) << ", held |-> " << bit(held)
                    << ", requested |-> " << bit(requested) << ", continued |-> " << bit(continued)
                    << ", editing |-> " << bit(input.editing) << "]";
            }
        }
    }
    out << "\n>>\n====\n";
    out.close();
    return out ? 0 : 1;
}
