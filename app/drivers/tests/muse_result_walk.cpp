// Real Muse notifications through DriverSessionManager. Capture pending IDs
// independently of the child count and of the decision to adopt a native turn.
#include "rpc_rig.h"

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <functional>
#include <set>
#include <sstream>

namespace {
using namespace nexus::app::drivers;
#include "muse_result_walk.inc"

std::string ids(const std::set<std::string>& values) {
    std::string out = "{";
    for (const auto& key : values) {
        if (out.size() > 1) out += ", ";
        out += key == "c1" ? "1" : key == "c2" ? "2" : "0";
    }
    return out + "}";
}
}  // namespace

int main(int argc, char** argv) {
    if (argc < 4 || argc > 5 || std::string_view(argv[2]) != "1") return 2;
    const int scenario = std::atoi(argv[1]);
    const std::string fault = argc == 5 ? argv[4] : "";
    rpc_rig::Rig r(Harness::Muse, "muse-result-walk");
    if (!r.ok) return 1;
    std::vector<std::string> rows;
    std::size_t stops = 0;
    bool mutated = false;
    std::set<std::string> spawned, gone;
    auto driver = r.mgr->driver_pid("s");
    const auto record = [&](const char* op) {
        const auto& s = r.snap();
        const auto context = r.adapter().snapshot_turn_context();
        std::set<std::string> ready;
        for (const auto& item : context.muse_results) ready.insert(item.first);
        auto cancelled = r.adapter().stopped_result_ids();
        if (std::string_view(op) == "agentstarts") spawned.insert("c" + std::to_string(spawned.size() + 1));
        if (r.mgr->driver_pid("s") != driver) {     // the stopped host is gone, and its children with it
            driver = r.mgr->driver_pid("s");
            if (driver < 0) gone = spawned;
        }
        cancelled.insert(gone.begin(), gone.end());
        const bool own = std::string_view(op) == "ownbegins";
        const bool interrupted = r.stops > stops;
        stops = r.stops;
        // Reverse observations only, after executing the same production path.
        if (!mutated && fault == "--faulty-lostready" && !ready.empty()) {
            ready.clear();
            mutated = true;
        } else if (!mutated && fault == "--faulty-wrongfirst" && ready.size() == 1 && ready.count("c2")) {
            ready = {"c1"};  // same counts, wrong identity
            mutated = true;
        }
        const auto summary = s.held_wake.empty() ? "none"
                             : s.held_wake == "1 sub-agent finished:\n- spark: RESULT-2" ? "fresh" : "other";
        const auto turn = !s.open_turn ? "none" : s.open_turn_is_wake ? "wake" : "prompt";
        std::ostringstream row;
        row << "[op |-> \"" << op << "\", open |-> \"" << turn << "\", agents |-> " << s.child_count
            << ", ready |-> " << ids(ready) << ", cancelled |-> " << ids(cancelled)
            << ", stopped |-> " << rpc_rig::tla(s.stopped_by_person) << ", hold |-> " << rpc_rig::tla(s.credits.holds(r.now))
            << ", writes |-> " << r.starts.size() << ", interrupted |-> " << rpc_rig::tla(own && interrupted)
            << ", summary |-> \"" << summary << "\"]";
        rows.push_back(row.str());
    };
    if (!play_muse_results(r, scenario, record) || (!fault.empty() && !mutated)) return 1;
    std::ofstream out(argv[3]);
    out << "---------------- MODULE MuseResultTraceData ----------------\nScenario == " << scenario << "\nTrace == <<\n";
    for (std::size_t i = 0; i < rows.size(); ++i) out << (i ? ",\n" : "") << rows[i];
    out << "\n>>\n============================================================\n";
    out.close();
    std::printf("records %zu\n", rows.size());
    return out.good() ? 0 : 1;
}
