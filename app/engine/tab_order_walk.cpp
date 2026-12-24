// A seeded walk over the real TabOrder (tab_order.h) and the strip it orders, for models/EngineTabOrderTrace.tla: rosters
// in any order, moves that the disk takes or refuses, and restarts; after each, the strip and the file as they are.
//
//   app_engine_tab_order_walk <seed> <steps> <out> [--faulty-unread]     the walk of a window that never reads the file
#include "app/engine/tab_order.h"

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
namespace aw = nexus::app::window;

aw::TabState tab(const std::string& name) {
    aw::TabState t;
    t.tab_id = static_cast<std::uint64_t>(name[0]);
    t.session_id = t.tab_id + 100u;
    t.title = name;
    return t;
}

std::string quoted(const std::vector<std::string>& names) {
    std::string out = "<<";
    for (const auto& n : names) out += (out.size() > 2 ? ", \"" : "\"") + n + "\"";
    return out + ">>";
}

std::string on_disk(const fs::path& path) {
    std::ifstream in(path);
    std::vector<std::string> names;
    std::string line;
    std::getline(in, line);   // the header
    while (std::getline(in, line)) names.push_back(line);
    return quoted(names);
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 4) return 2;
    std::mt19937_64 rng(std::strtoull(argv[1], nullptr, 10));
    const int steps = std::atoi(argv[2]);
    const bool unread = argc > 4 && std::string(argv[4]) == "--faulty-unread";
    const fs::path home = fs::absolute("home"), away = fs::absolute("away");
    fs::remove_all(home);
    fs::remove_all(away);
    fs::create_directories(home);
    const fs::path file = home / "tab-order.txt";
    auto order = std::make_unique<nexus::app::engine::TabOrder>(file.string());
    auto strip = std::make_unique<aw::TabStrip>();
    if (!order->load().ok()) return 1;
    std::ofstream out(argv[3], std::ios::binary | std::ios::trunc);
    out << "---- MODULE EngineTabOrderTraceData ----\nEXTENDS Integers, Sequences\nTrace == <<\n";
    for (int i = 0; i < steps; ++i) {
        std::string did;
        const auto roll = rng() % 8u;
        const std::size_t count = strip->tabs().size();
        if (roll < 3 || count == 0) {
            std::vector<std::string> list;
            for (const char* name : {"a", "b", "c"}) {
                if (rng() % 4u != 0u) list.insert(list.begin() + static_cast<std::ptrdiff_t>(rng() % (list.size() + 1)), name);
            }
            std::vector<aw::TabState> roster;
            for (const auto& name : list) roster.push_back(tab(name));
            order->arrange(roster);
            if (!strip->reconcile_roster_tabs(roster).is_ok()) return 1;
            order->seen(*strip);
            did = "op |-> \"roster\", list |-> " + quoted(list);
        } else if (roll < 7) {
            const std::size_t from = rng() % count, to = rng() % count;
            const bool ok = rng() % 4u != 0u;
            // A disk that refuses: the window's directory is not there for the write.
            if (!ok) fs::rename(home, away);
            if (!strip->move_tab(strip->tabs()[from].tab_id, to).is_ok()) return 1;
            const auto saved = order->save(*strip);
            if (!ok) fs::rename(away, home);
            if (saved.ok() != (ok || from == to)) return 1;
            did = "op |-> \"move\", from |-> " + std::to_string(from + 1) + ", to |-> " + std::to_string(to + 1) +
                  ", ok |-> " + (ok ? "TRUE" : "FALSE");
        } else {
            strip = std::make_unique<aw::TabStrip>();
            order = std::make_unique<nexus::app::engine::TabOrder>(file.string());
            if (!unread && !order->load().ok()) return 1;
            did = "op |-> \"restart\"";
        }
        std::vector<std::string> now;
        for (const auto& t : strip->tabs()) now.push_back(t.title);
        out << (i > 0 ? ",\n" : "") << "    [" << did << ", strip |-> " << quoted(now) << ", file |-> " << on_disk(file) << "]";
    }
    out << "\n>>\n====\n";
    out.close();
    std::printf("app_engine_tab_order_walk seed=%s records %d\n", argv[1], steps);
    return out.good() ? 0 : 1;
}
