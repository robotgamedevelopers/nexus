// A seeded walk over the real WindowLink (window_link.h), for app/engine/models/EngineWindowLinkTrace.tla: the walk is the
// server and the connection's two directions. --faulty-flag: the answers are not counted, one clears them all.
#include "app/engine/window_link.h"
#include "core/tests/walk.h"

#include <deque>
#include <string>
#include <vector>

int main(int argc, char** argv) {
    walk::Args args;
    if (!walk::parse(argc, argv, args)) return 2;
    walk::Random rng(args.seed);
    nexus::app::engine::WindowLink link;
    std::deque<bool> from;     // true: an answer
    int window = 1, heard = 1, gone = 0;
    std::vector<std::string> records;
    const auto record = [&](const char* op) {
        records.push_back(std::string("[op |-> \"") + op + "\", window |-> " + std::to_string(window) + ", heard |-> " +
                          std::to_string(heard) + ", passes |-> " + walk::boolean(link.passes()) + "]");
    };
    record("init");
    while (records.size() < static_cast<std::size_t>(args.steps) + 1) {
        switch (rng.below(6)) {
            case 0:
                if (gone > 3) break;
                ++window;
                ++gone;
                link.told();
                record("follow");
                break;
            case 1:
                if (gone == 0 || from.size() >= 5) break;
                --gone;
                from.push_back(true);
                record("reads");
                break;
            case 2:
            case 3:
                if (from.size() >= 5) break;
                from.push_back(false);
                record("says");
                break;
            default: {
                if (from.empty()) break;
                const bool answer = from.front();
                from.pop_front();
                if (answer && args.faulty == "flag") link.new_server();
                else if (answer) link.answered();
                else if (link.passes()) heard = window;
                record("hears");
                break;
            }
        }
    }
    return walk::write(args.out, "EngineWindowLinkTraceData", records, "") ? 0 : 1;
}
