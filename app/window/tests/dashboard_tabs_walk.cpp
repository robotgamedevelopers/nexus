// A seeded walk over the real strip (app/window/chrome.h TabStrip) as the server's dashboards and AIs come and go, for
// app/window/models/AppDashboardTabsTrace.tla: after every step, the strip's own tabs, the tab that shows and those that have.
//
//   app_dashboard_tabs_walk <seed> <steps> <out> [--faulty-forgetactive]     the walk of a strip whose selection is lost
#include "chrome.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <random>
#include <string>
#include <vector>

using namespace nexus::app::window;

namespace {

TabState tab(const std::string& name) {
    TabState t;
    const bool ai = name == "x" || name == "y";
    t.tab_id = static_cast<std::uint64_t>(name[0]);
    t.session_id = ai ? t.tab_id + 100u : 0u;
    t.group = ai ? TabGroup::Ai : TabGroup::Dashboard;
    t.title = name;
    return t;
}

std::string quoted(const std::vector<std::string>& names) {
    std::string out = "<<";
    for (const auto& n : names) out += (out.size() > 2 ? ", \"" : "\"") + n + "\"";
    return out + ">>";
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 4) return 2;
    std::mt19937_64 rng(std::strtoull(argv[1], nullptr, 10));
    const int steps = std::atoi(argv[2]);
    const bool faulty = argc > 4 && std::string(argv[4]) == "--faulty-forgetactive";
    TabStrip strip;
    std::ofstream out(argv[3], std::ios::binary | std::ios::trunc);
    out << "---- MODULE AppDashboardTabsTraceData ----\nEXTENDS Integers, Sequences\nTrace == <<\n";
    for (int i = 0; i < steps; ++i) {
        std::string did;
        const auto& tabs = strip.tabs();
        std::size_t boards = 0;
        while (boards < tabs.size() && tabs[boards].group == TabGroup::Dashboard) ++boards;
        const auto roll = rng() % 10u;
        if (roll < 4) {
            std::vector<std::string> list;
            for (const char* name : {"a", "b", "c"}) {
                if (rng() % 2u == 0u) list.insert(list.begin() + static_cast<std::ptrdiff_t>(rng() % (list.size() + 1)), name);
            }
            std::vector<TabState> wanted;
            for (const auto& name : list) wanted.push_back(tab(name));
            strip.reconcile_dashboard_tabs(wanted);
            did = "op |-> \"list\", list |-> " + quoted(list);
        } else if (roll < 6) {
            if (tabs.empty()) {
                --i;
                continue;
            }
            const TabState chosen = tabs[rng() % tabs.size()];
            if (!strip.select_tab(chosen.tab_id).is_ok()) return 1;
            did = "op |-> \"choose\", tab |-> \"" + chosen.title + "\"";
        } else if (roll == 6) {
            if (boards == 0) {
                --i;
                continue;
            }
            const std::size_t from = rng() % boards, to = rng() % boards;
            if (!strip.move_tab(tabs[from].tab_id, to).is_ok()) return 1;
            did = "op |-> \"move\", from |-> " + std::to_string(from + 1) + ", to |-> " + std::to_string(to + 1);
        } else if (roll >= 8) {
            // An AI closed by the person, or gone from the server's roster: the strip holds the rest either way.
            std::vector<TabState> stay;
            for (std::size_t t = boards; t < tabs.size(); ++t) stay.push_back(tabs[t]);
            if (stay.empty()) {
                --i;
                continue;
            }
            const std::size_t at = rng() % stay.size();
            const TabState gone = stay[at];
            stay.erase(stay.begin() + static_cast<std::ptrdiff_t>(at));
            const auto done = rng() % 2u == 0u ? strip.close_tab(gone.tab_id) : strip.reconcile_roster_tabs(stay);
            if (!done.is_ok()) return 1;
            did = "op |-> \"leave\", tab |-> \"" + gone.title + "\"";
        } else {
            const std::string name = strip.find_tab('x') == nullptr ? "x" : "y";
            if (strip.find_tab(static_cast<std::uint64_t>(name[0])) != nullptr) {
                --i;
                continue;
            }
            if (!strip.add_background_tab(tab(name)).is_ok()) return 1;
            did = "op |-> \"arrive\", tab |-> \"" + name + "\"";
        }
        std::vector<std::string> now, seen;
        for (const auto& t : strip.tabs()) now.push_back(t.title);
        for (const auto id : strip.shown_tabs()) seen.push_back(strip.find_tab(id) != nullptr ? strip.find_tab(id)->title : "gone");
        const auto* active = strip.active_tab();
        const std::string shows = active != nullptr && !faulty ? active->title : "none";
        out << (i > 0 ? ",\n" : "") << "    [" << did << ", strip |-> " << quoted(now) << ", seen |-> " << quoted(seen) << ", active |-> \"" << shows << "\"]";
    }
    out << "\n>>\n====\n";
    out.close();
    std::printf("app_dashboard_tabs_walk seed=%s records %d\n", argv[1], steps);
    return out.good() ? 0 : 1;
}
