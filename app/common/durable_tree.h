#pragma once

#include "../../core/platform/platform.h"

#include <filesystem>
#include <vector>

namespace nexus::app::common {

// Publish each component before creating the next. On retry the deepest
// existing directory can be the mkdir interrupted before its parent flush.
// Re-publish it too, without walking the entire host path up to the root.
template<class Publish>
core::platform::Status publish_state_tree(std::filesystem::path dir, Publish publish) {
    namespace fs = std::filesystem;
    using core::platform::Code;
    using core::platform::Status;
    std::vector<fs::path> chain;
    while (dir.has_relative_path()) {
        if (!dir.has_filename() || dir.filename() == ".") {
            dir = dir.parent_path();
            continue;
        }
        std::error_code ec;
        const bool found = fs::exists(dir, ec);
        if (ec) return Status{Code::os, ec.value(), "checking state directory " + dir.string() + ": " + ec.message()};
        // An existing symlink above the state tree (e.g. /tmp on macOS)
        // cannot have been created by our interrupted mkdir.
        if (found && !chain.empty() && fs::is_symlink(dir, ec)) break;
        if (ec) return Status{Code::os, ec.value(), "checking state directory " + dir.string() + ": " + ec.message()};
        chain.push_back(dir);
        if (found) break;
        dir = dir.parent_path();
    }
    for (auto it = chain.rbegin(); it != chain.rend(); ++it) {
        auto st = publish(it->u8string());
        if (!st.ok()) return st;
    }
    return Status{};
}

inline core::platform::Status durable_state_tree(const std::string& dir) {
    return publish_state_tree(std::filesystem::u8path(dir), core::platform::durable_make_directory);
}

} // namespace nexus::app::common
