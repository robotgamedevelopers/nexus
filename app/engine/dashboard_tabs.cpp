#include "app/engine/dashboard_tabs.h"

#include <set>
#include <string_view>

namespace nexus::app::engine {

namespace {

// A dashboard's tab id, from its name, so that the same dashboard is the same tab in every run: far above every
// session's (a session's tab is its id and one).
std::uint64_t tab_id_of(std::string_view name) {
    std::uint64_t h = 0xcbf29ce484222325ull;
    for (const char c : name) h = (h ^ static_cast<unsigned char>(c)) * 0x100000001b3ull;
    return h | (std::uint64_t{1} << 63);
}

}  // namespace

std::vector<sync::Dashboard> shown_dashboards(const std::vector<sync::Dashboard>& list,
                                              std::vector<std::string>* problems) {
    std::vector<sync::Dashboard> out;
    std::set<std::string> names, profiles;
    const auto skip = [&](std::size_t at, const std::string& why) {
        if (problems != nullptr) problems->push_back("dashboard " + std::to_string(at + 1) + " has no tab: " + why);
    };
    for (std::size_t i = 0; i < list.size(); ++i) {
        const auto& d = list[i];
        if (const std::string problem = sync::dashboard_problem(d); !problem.empty()) {
            skip(i, problem);
        } else if (names.count(d.name) != 0 || profiles.count(dashboard_profile(d)) != 0) {
            skip(i, "its name or id is another's");
        } else if (out.size() == sync::kDashboardsMax) {
            skip(i, "there are more than " + std::to_string(sync::kDashboardsMax));
        } else {
            names.insert(d.name);
            profiles.insert(dashboard_profile(d));
            out.push_back(d);
        }
    }
    return out;
}

void apply_dashboard_tabs(window::TabStrip& strip, const std::vector<sync::Dashboard>& list) {
    std::vector<window::TabState> tabs;
    for (const auto& d : list) {
        window::TabState tab;
        tab.tab_id = tab_id_of(d.name);
        tab.group = window::TabGroup::Dashboard;
        tab.title = d.name;
        tab.closable = false;
        tabs.push_back(std::move(tab));
    }
    if (tabs.empty()) {
        window::TabState tab;
        tab.tab_id = kBuiltinDashboardTab;
        tab.group = window::TabGroup::Dashboard;
        tab.title = kBuiltinDashboardName;
        tabs.push_back(std::move(tab));
    }
    strip.reconcile_dashboard_tabs(tabs);
}

}  // namespace nexus::app::engine
