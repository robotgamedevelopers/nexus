#include "app/engine/dashboard_tabs.h"
#include "app/engine/window_state.h"

#include "app/starlark/json_lite.h"
#include "app/sync/dashboards.h"

#include <vector>

namespace nexus::app::engine::window_sections {

namespace {

const char* kind_name(window::TabGroup group) {
    switch (group) {
    case window::TabGroup::Dashboard: return "dashboard";
    case window::TabGroup::Ai: return "ai";
    case window::TabGroup::Terminal: return "terminal";
    }
    return "ai";
}

}  // namespace

std::string tabs(const WindowStateInput& in) {
    namespace jl = nexus::starlark::detail;
    const auto& strip = in.shell.tab_strip();
    std::vector<sync::Dashboard> dashboards;
    if (in.sync != nullptr) {
        if (const auto list = sync::read_replicated_dashboards(*in.sync)) dashboards = shown_dashboards(*list);
    }
    std::string out = "{\"tabs\":[";
    bool first = true;
    for (const auto& tab : strip.tabs()) {
        out += first ? "" : ",";
        first = false;
        out += "{\"id\":\"" + std::to_string(tab.tab_id) + "\",\"kind\":\"" + kind_name(tab.group) + "\"";
        out += ",\"ai\":" + jl::json_escape(tab.group == window::TabGroup::Ai ? tab.title : std::string());
        out += ",\"title\":" + jl::json_escape(tab.title);
        for (const auto& d : dashboards) {
            if (tab.group != window::TabGroup::Dashboard || tab.tab_id == kBuiltinDashboardTab || d.name != tab.title) continue;
            out += ",\"url\":" + jl::json_escape(d.url) + ",\"profile\":" + jl::json_escape(dashboard_profile(d));
        }
        out += "}";
    }
    out += "],\"selected\":\"";
    out += strip.active_tab_id() != 0 ? std::to_string(strip.active_tab_id()) : std::string();
    return out + "\"}";
}

}  // namespace nexus::app::engine::window_sections
