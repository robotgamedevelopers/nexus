// A seeded walk over the real KeptDashboard (tab_layout.h), the strip it looks at and the file it is kept in, for
// models/EngineKeptDashboardTrace.tla: the server's tabs coming and going, choices, inputs, restarts and live updates;
// after each, the tab that shows and the dashboard on the disk.
//
//   app_engine_kept_dashboard_walk <seed> <steps> <out> [--faulty-unread]     the walk of a window that never reads the file
#include "app/engine/tab_layout.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <random>
#include <string>
#include <vector>

namespace {

namespace fs = std::filesystem;
namespace ae = nexus::app::engine;
namespace aw = nexus::app::window;

aw::TabState tab(char name) {
    aw::TabState t;
    t.tab_id = static_cast<std::uint64_t>(name);
    t.session_id = name == 'a' ? 100u : 0u;
    t.title = std::string(1, name);
    t.group = name == 'a' ? aw::TabGroup::Ai : aw::TabGroup::Dashboard;
    return t;
}

std::string quoted(const std::string& name) { return "\"" + (name.empty() ? std::string("none") : name) + "\""; }

}  // namespace

int main(int argc, char** argv) {
    if (argc < 4) return 2;
    std::mt19937_64 rng(std::strtoull(argv[1], nullptr, 10));
    const int steps = std::atoi(argv[2]);
    const bool unread = argc > 4 && std::string(argv[4]) == "--faulty-unread";
    const std::string path = fs::absolute("tab-layout.json").string();
    fs::remove(path);
    std::unique_ptr<ae::TabLayoutFile> file;
    std::unique_ptr<ae::KeptDashboard> kept;
    aw::TabStrip strip;
    std::vector<aw::TabPlace> places;
    const auto start = [&] {
        file = std::make_unique<ae::TabLayoutFile>(path);
        kept = std::make_unique<ae::KeptDashboard>();
        std::string key;
        if (!file->load(places, key).ok()) return false;
        if (!unread) kept->read(key);
        return true;
    };
    const auto save = [&] { return file->save(places, kept->to_keep(strip)).ok(); };
    if (!start()) return 1;
    std::ofstream out(argv[3], std::ios::binary | std::ios::trunc);
    out << "---- MODULE EngineKeptDashboardTraceData ----\nEXTENDS Integers, Sequences\nTrace == <<\n";
    for (int i = 0; i < steps; ++i) {
        std::string did;
        const auto roll = rng() % 10u;
        if (roll < 4) {
            std::vector<aw::TabState> ais, boards;
            std::string names;
            for (const char name : {'a', 'd', 'e'}) {
                if (rng() % 2u == 0u) continue;
                (name == 'a' ? ais : boards).push_back(tab(name));
                names += (names.empty() ? "" : ", ") + quoted(std::string(1, name));
            }
            kept->look(strip);
            if (!strip.reconcile_roster_tabs(ais).is_ok()) return 1;
            strip.reconcile_dashboard_tabs(boards);
            if (const auto id = kept->arrived(strip); id != 0 && !strip.select_tab(id).is_ok()) return 1;
            did = "op |-> \"server\", tabs |-> {" + names + "}";
        } else if (roll < 6) {
            const auto count = strip.tabs().size();
            const aw::TabState chosen = count != 0 ? strip.tabs()[rng() % count] : aw::TabState{};
            if (count == 0 || chosen.tab_id == strip.active_tab_id()) {
                --i;
                continue;
            }
            if (!strip.select_tab(chosen.tab_id).is_ok() || !save()) return 1;
            did = "op |-> \"choose\", tab |-> " + quoted(chosen.title);
        } else if (roll < 8) {
            if (!save()) return 1;
            did = "op |-> \"input\"";
        } else if (roll == 8) {
            strip = aw::TabStrip{};
            if (!start()) return 1;
            did = "op |-> \"restart\"";
        } else {
            if (!start()) return 1;
            kept->handed_over(strip);
            did = "op |-> \"update\"";
        }
        std::string disk;
        std::vector<aw::TabPlace> ignored;
        if (!ae::TabLayoutFile(path).load(ignored, disk).ok()) return 1;
        const auto* shows = strip.active_tab();
        out << (i > 0 ? ",\n" : "") << "    [" << did << ", shows |-> " << quoted(shows != nullptr ? shows->title : std::string())
            << ", file |-> " << quoted(disk.empty() ? disk : disk.substr(std::string("dashboard:").size())) << "]";
    }
    out << "\n>>\n====\n";
    out.close();
    std::printf("app_engine_kept_dashboard_walk seed=%s records %d\n", argv[1], steps);
    return out.good() ? 0 : 1;
}
