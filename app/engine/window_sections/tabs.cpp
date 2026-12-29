#include "app/engine/dashboard_tabs.h"
#include "app/engine/window_state.h"

#include "app/engine/tab_layout.h"
#include "app/starlark/json_lite.h"
#include "app/sync/ai_info.h"
#include "app/sync/dashboards.h"
#include "app/sync/session_info.h"

#include <algorithm>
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

// The account the selected tab's session is on, by the name the person gave it (v1.0.80: src/frame_host.cpp
// accountCaption); empty where the server names none for the AI. "auto": at a limit it goes on on the AI's next
// account by itself (v1 offersAuto and autoAccount).
std::string account(const WindowStateInput& in, const window::TabState& tab) {
    if (in.sync == nullptr || tab.group != window::TabGroup::Ai) return {};
    const auto info = sync::read_replicated_session_info(*in.sync, tab.session_id);
    const auto record = in.sync->get(sync::kKindAiInfo, tab.title);
    sync::AiInfoRecord ai;
    if (!info || !record || !sync::decode_ai_info_record(record->value, ai) || ai.accounts.empty()) return {};
    std::string label = info->account;
    for (const auto& linked : ai.accounts) {
        if (linked.name == info->account && !linked.label.empty()) label = linked.label;
    }
    return ",\"account\":{\"label\":" + nexus::starlark::detail::json_escape(label) + ",\"auto\":" +
           (ai.can_auto_account && !info->pinned ? "true}" : "false}");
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
            if (tab.group != window::TabGroup::Dashboard || d.name != tab.title) continue;
            out += ",\"url\":" + jl::json_escape(d.url) + ",\"profile\":" + jl::json_escape(dashboard_profile(d));
        }
        if (tab.tab_id == strip.active_tab_id()) out += account(in, tab);
        out += "}";
    }
    out += "]";
    std::string layout;
    for (const auto& place : in.shell.tab_places()) {
        const auto at = std::find_if(strip.tabs().begin(), strip.tabs().end(),
                                     [&](const auto& tab) { return tab_key(tab) == place.key; });
        if (at == strip.tabs().end()) continue;   // away: its place waits for it
        layout += (layout.empty() ? "[\"" : ",[\"") + std::to_string(at->tab_id) + "\"," + jl::json_escape(place.group) + "]";
    }
    if (!layout.empty()) out += ",\"layout\":[" + layout + "]";
    out += ",\"selected\":\"";
    out += strip.active_tab_id() != 0 ? std::to_string(strip.active_tab_id()) : std::string();
    return out + "\"}";
}

}  // namespace nexus::app::engine::window_sections
