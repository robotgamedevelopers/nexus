// The dashboards a server offers its windows (docs/formats.md, SessionsDiff.dashboards): pages the person chose to keep
// beside their AIs, each a tab at the head of every window's strip, labelled with its name. nexus-server takes them from
// its own config, one `dashboard [id=<id>] <url> <name>` line each, in order (server/home.h); none is the default. Pure.

#pragma once

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace nexus::sync {

struct Dashboard {
    std::string name;   // the tab's label, and what a saved layout and selection know it by
    std::string url;    // the page, http:// or https://

    std::string id{};   // explicit profile key, empty on old links and URL-first config lines
    const std::string& profileId() const { return id.empty() ? name : id; }

    bool operator==(const Dashboard&) const = default;
};

// The bounds a server keeps and a window holds it to: what a tab strip can show and a diff carries whole.
constexpr std::size_t kDashboardsMax = 16;
constexpr std::size_t kDashboardNameMax = 64;
constexpr std::size_t kDashboardUrlMax = 2048;

// Why `d` is not a dashboard a window can show, or empty when it is: a name of 1 to kDashboardNameMax bytes of UTF-8
// with no control character, and an http:// or https:// address of at most kDashboardUrlMax ASCII bytes.
// Require a host name or IP literal, optional port 1..65535, no user info, spaces, controls or backslashes,
// and complete percent escapes.
std::string dashboardProblem(const Dashboard& d);

// One config line's value, `[id=<id>] <url> <name>` (the name is the rest of the line and may hold spaces), into `out`. False,
// with why, when it is malformed or dashboardProblem refuses it.
bool parseDashboardLine(std::string_view value, Dashboard* out, std::string* why);

// The address the dashboard page starts at, before the strip holds a tab for each dashboard: the first dashboard of
// `list` a window can show (dashboardProblem), and its profile key in `id` when requested. Both empty for none.
std::string boardAddress(const std::vector<Dashboard>& list, std::string* id = nullptr);

} // namespace nexus::sync
