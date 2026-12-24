// A seeded walk over the real places of the window's tabs (tab_layout.h) and the strip they are of, for
// models/EngineTabLayoutTrace.tla: tabs that come and go, arrangements that are whole or not and that the disk takes or
// refuses, and restarts; after each, the places and the file as they are.
//
//   app_engine_tab_layout_walk <seed> <steps> <out> [--faulty-unread]     the walk of a window that never reads the file
#include "app/engine/tab_layout.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <random>
#include <string>
#include <utility>
#include <vector>

namespace {

namespace fs = std::filesystem;
namespace ae = nexus::app::engine;
namespace aw = nexus::app::window;

aw::TabState tab(char name) {
    aw::TabState t;
    t.tab_id = static_cast<std::uint64_t>(name);
    t.title = std::string(1, name);
    t.group = name == 'a' ? aw::TabGroup::Ai : name == 'd' ? aw::TabGroup::Dashboard : name == 'm' ? aw::TabGroup::Terminal
              : aw::TabGroup::Ai;
    t.ai_opened_secondary = name == 't';
    return t;
}

std::string row(const std::string& name, const std::string& group) { return "<<\"" + name + "\", \"" + group + "\">>"; }

// The places in the model's names: an AI's and a dashboard's tab by name, the terminal's and the one an AI opened by id.
std::string rows(const std::vector<aw::TabPlace>& places) {
    std::string out = "<<";
    for (const auto& p : places) {
        const std::string name = p.key == "ai:a" ? "a" : p.key == "dashboard:d" ? "d" : p.key == ae::tab_key(tab('t')) ? "t"
                                 : p.key == ae::tab_key(tab('m')) ? "m" : p.key;
        out += (out.size() > 2 ? ", " : "") + row(name, p.group);
    }
    return out + ">>";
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
    const std::string path = (home / "tab-layout.json").string();
    auto file = std::make_unique<ae::TabLayoutFile>(path);
    auto strip = std::make_unique<aw::TabStrip>();
    std::vector<aw::TabPlace> places;
    std::string selected;
    if (!file->load(places, selected).ok()) return 1;
    std::ofstream out(argv[3], std::ios::binary | std::ios::trunc);
    out << "---- MODULE EngineTabLayoutTraceData ----\nEXTENDS Integers, Sequences\nTrace == <<\n";
    for (int i = 0; i < steps; ++i) {
        std::string did;
        const auto roll = rng() % 10u;
        if (roll < 4) {
            const char name = "admt"[rng() % 4u];
            const bool there = strip->find_tab(static_cast<std::uint64_t>(name)) != nullptr;
            const auto done = there ? strip->close_tab(static_cast<std::uint64_t>(name)) : strip->add_tab(tab(name));
            if (!done.is_ok()) return 1;
            did = std::string("op |-> \"") + (there ? "close" : "open") + "\", tab |-> \"" + name + "\"";
        } else if (roll < 9) {
            std::vector<std::pair<std::uint64_t, std::string>> asked;
            for (const auto& t : strip->tabs()) {
                asked.insert(asked.begin() + static_cast<std::ptrdiff_t>(rng() % (asked.size() + 1)),
                             {t.tab_id, rng() % 2u == 0u ? "g" : ""});
            }
            if (!asked.empty() && rng() % 5u == 0u) asked.pop_back();   // not every tab: refused
            const bool whole = asked.size() == strip->tabs().size();
            const bool ok = rng() % 4u != 0u;
            std::string said;
            for (const auto& [id, group] : asked) said += (said.empty() ? "" : ", ") + row(std::string(1, static_cast<char>(id)), group);
            // A disk that refuses: the window's directory is not there for the write.
            if (!ok) fs::rename(home, away);
            const bool taken = ae::arrange_tabs(*strip, places, asked);
            (void)file->save(places, {});   // which dashboard shows is a field of its own, kept as the places are
            if (!ok) fs::rename(away, home);
            if (taken != whole) return 1;
            did = "op |-> \"arrange\", rows |-> <<" + said + ">>, ok |-> " + (ok ? "TRUE" : "FALSE");
        } else {
            strip = std::make_unique<aw::TabStrip>();
            file = std::make_unique<ae::TabLayoutFile>(path);
            places.clear();
            if (!unread && !file->load(places, selected).ok()) return 1;
            did = "op |-> \"restart\"";
        }
        std::vector<aw::TabPlace> on_disk;
        if (!ae::TabLayoutFile(path).load(on_disk, selected).ok()) return 1;
        out << (i > 0 ? ",\n" : "") << "    [" << did << ", places |-> " << rows(places) << ", file |-> " << rows(on_disk) << "]";
    }
    out << "\n>>\n====\n";
    out.close();
    std::printf("app_engine_tab_layout_walk seed=%s records %d\n", argv[1], steps);
    return out.good() ? 0 : 1;
}
