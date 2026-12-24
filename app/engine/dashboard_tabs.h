// The dashboards' tabs: one for each dashboard the server lists (app/sync/dashboards.h), named by it (v1.0.80:
// src/frame_host.cpp takeDashboards and src/model.cpp sync_dashboards). They come and go with the list; those that stay
// keep the order the person gave them.
#pragma once

#include "app/sync/dashboards.h"
#include "app/window/window_shell.h"

#include <cstdint>
#include <string>
#include <vector>

namespace nexus::app::engine {

// The id of the tab the window has while the server lists no dashboard, and its name.
inline constexpr std::uint64_t kBuiltinDashboardTab = 1;
inline constexpr char kBuiltinDashboardName[] = "Dashboard";

// A dashboard's own key for its profile: its id, or its name when it has none (v1 Dashboard::profileId).
inline const std::string& dashboard_profile(const sync::Dashboard& d) { return d.id.empty() ? d.name : d.id; }

// Those of a list that have a tab: each one a window can show, the first of a name or a profile twice, at most
// kDashboardsMax. `problems` has a line for each of the others.
std::vector<sync::Dashboard> shown_dashboards(const std::vector<sync::Dashboard>& list,
                                              std::vector<std::string>* problems = nullptr);

// Makes the strip's dashboard tabs those of `list`.
void apply_dashboard_tabs(window::TabStrip& strip, const std::vector<sync::Dashboard>& list);

}  // namespace nexus::app::engine
