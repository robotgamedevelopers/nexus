// The dashboards a server offers its windows (swap row t-sp-window-data, part 7): v1.0.80's
// src/sync/dashboards.h. Pages the person chose to keep beside their AIs, each a tab at the head of every
// window's strip, labelled with its name; the sprint tab is one of them. The server takes them from its
// config, one `dashboard [id=<id>] <url> <name>` line each, in order (v1 src/server/home.h); none is the
// default. Carried as one record, kind `dashboards`, key `list`, so a window gets the whole list at once.
#pragma once

#include "store.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace nexus::app::sync {

class WindowSync;

inline constexpr const char* kKindDashboards = "dashboards";
inline constexpr const char* kDashboardsKey = "list";

struct Dashboard {
    std::string name;  // the tab's label
    std::string url;   // the page, http:// or https://
    std::string id;    // explicit profile key; empty: the name
    bool operator==(const Dashboard& o) const noexcept { return name == o.name && url == o.url && id == o.id; }
};

// v1.0.80's bounds (src/sync/dashboards.h): what a tab strip shows and a state carries whole.
inline constexpr std::size_t kDashboardsMax = 16;
inline constexpr std::size_t kDashboardNameMax = 64;
inline constexpr std::size_t kDashboardUrlMax = 2048;

// Why `d` is not a dashboard a window can show, or empty when it is (v1 dashboardProblem).
[[nodiscard]] std::string dashboard_problem(const Dashboard& d);

// The dashboards of a server config's text: each `dashboard` line, in order, by v1's rules (src/config.cpp
// parseConfig, src/server/home.cpp): `#` comments and blank lines skipped, other keys left to their own readers.
// A line that is not a dashboard a window can show, a name or id given twice, and a line past the 16th are
// left out, each with a line in `problems` naming where and why.
[[nodiscard]] std::vector<Dashboard> parse_config_dashboards(std::string_view text, const std::string& path,
                                                             std::vector<std::string>* problems);

[[nodiscard]] store::Bytes encode_dashboards_record(const std::vector<Dashboard>& list);
[[nodiscard]] bool decode_dashboards_record(store::ByteSpan data, std::vector<Dashboard>& out);
[[nodiscard]] std::optional<std::vector<Dashboard>> read_replicated_dashboards(const WindowSync& win);

}  // namespace nexus::app::sync
