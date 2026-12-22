// The server's dashboards, read from its config at open (swap row t-sp-window-data, part 7). v1.0.80 keeps
// them in the server home's `config` file, one `dashboard [id=<id>] <url> <name>` line each (src/server/home.h);
// v2's state directory has v1's home layout (nexus-config/ beside it), so the same file is read from the same
// place. The list is written as the `dashboards` record when it differs from the stored one; a config with
// none, or no config, clears it; a config that is there but cannot be read leaves it as stored, loudly. A line a window cannot show is left out and named on stderr (v1 refused the whole config
// instead; a server that will not start for a dashboard's typo is worse than one tab fewer).
#pragma once

#include "app/store/store.h"
#include "app/sync/dashboards.h"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

namespace nexus::app::engine {

inline store::Status publish_server_dashboards(store::Store& store, const std::string& state_dir) {
    const std::string path = state_dir + "/config";
    std::string text;
    std::error_code ec;
    const bool exists = std::filesystem::exists(path, ec);
    if (ec || exists) {
        std::ifstream in(path, std::ios::binary);
        std::ostringstream ss;
        if (in) ss << in.rdbuf();
        if (ec || !in || in.bad()) {
            // A config that is there but cannot be read is not a config with no dashboards: say so loudly and
            // leave the stored list as it is (v1 stopped the server on an unreadable config).
            std::fprintf(stderr,
                         "nexus engine: ERROR: %s cannot be read (%s); the dashboards stay as last stored\n",
                         path.c_str(), ec ? ec.message().c_str() : "read failed");
            return store::Status::ok();
        }
        text = ss.str();
    }
    std::vector<std::string> problems;
    const auto list = sync::parse_config_dashboards(text, path, &problems);
    for (const auto& p : problems) std::fprintf(stderr, "nexus engine: %s\n", p.c_str());
    const auto held = store.get(sync::kKindDashboards, sync::kDashboardsKey);
    if (list.empty()) {
        if (!held) return store::Status::ok();
        return store.transact([](store::Transaction& tx) { return tx.erase(sync::kKindDashboards, sync::kDashboardsKey); });
    }
    const auto value = sync::encode_dashboards_record(list);
    if (held && held->value == value) return store::Status::ok();
    return store.transact([&](store::Transaction& tx) { return tx.put(sync::kKindDashboards, sync::kDashboardsKey, value); });
}

}  // namespace nexus::app::engine
