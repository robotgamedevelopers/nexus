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
#include <string>
#include <vector>

namespace nexus::app::engine {

// The `machine` line of <state_dir>/config: the name this machine has in the roster (v1.0.80 src/server/home.h
// ServerSettings::machine). Empty when there is none, or no config: the caller then takes the host name's.
inline std::string configured_machine(const std::string& state_dir) {
    std::ifstream in(state_dir + "/config", std::ios::binary);
    for (std::string line; std::getline(in, line);) {
        const auto first = line.find_first_not_of(" \t");
        if (first == std::string::npos || line.compare(first, 7, "machine") != 0) continue;
        const auto from = line.find_first_not_of(" \t", first + 7);
        if (from == std::string::npos || from == first + 7) continue;
        return line.substr(from, line.find_last_not_of(" \t\r") + 1 - from);
    }
    return {};
}

inline store::Status publish_server_dashboards(store::Store& store, const std::string& state_dir) {
    const std::string path = state_dir + "/config";
    std::string text;
    std::error_code ec;
    const bool exists = std::filesystem::exists(path, ec);
    if (ec || exists) {
        // stdio, whose ferror says a read failed: a stream read through rdbuf() ends the same way on an error (a
        // directory, a failed disk) as at the end of the file.
        std::FILE* in = ec ? nullptr : std::fopen(path.c_str(), "rb");
        bool whole = in != nullptr;
        if (in != nullptr) {
            char buf[4096];
            for (std::size_t n = 0; (n = std::fread(buf, 1, sizeof buf, in)) != 0;) text.append(buf, n);
            whole = std::ferror(in) == 0;
            std::fclose(in);
        }
        if (!whole) {
            // A config that is there but cannot be read is not a config with no dashboards: say so loudly and
            // leave the stored list as it is (v1 stopped the server on an unreadable config).
            std::fprintf(stderr,
                         "nexus engine: ERROR: %s cannot be read (%s); the dashboards stay as last stored\n",
                         path.c_str(), ec ? ec.message().c_str() : "read failed");
            return store::Status::ok();
        }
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
