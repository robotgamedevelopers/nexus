#pragma once

#include "../../core/platform/platform.h"

#include <filesystem>
#include <vector>

#ifndef _WIN32
#include <cerrno>
#include <fcntl.h>
#endif

namespace nexus::app::common {

// Only for operator-provided paths. Use durable_make_directory for a leaf
// below a job-writable directory so that a link there is refused.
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
        // Pre-existing directory links (including the configured root)
        // belong to the host. Our interrupted mkdir cannot leave a link.
        if (found && !fs::is_directory(dir, ec))
            return Status{Code::exists, ec.value(), "not a state directory: " + dir.string()};
        if (found && fs::is_symlink(dir, ec)) break;
        if (ec) return Status{Code::os, ec.value(), "checking state directory " + dir.string() + ": " + ec.message()};
        chain.push_back(dir);
        if (found) break;
        dir = dir.parent_path();
    }
    for (auto it = chain.rbegin(); it != chain.rend(); ++it) {
#ifndef _WIN32
        // A host may supply a state directory under a traverse-only parent.
        // Check access before mkdir so a denied parent cannot leave a fresh
        // component that looks pre-existing on retry. Never suppress an
        // error from the actual publication or flush.
        const auto parent = it->has_parent_path() ? it->parent_path() : fs::path(".");
        int fd;
        do {
            fd = ::open(parent.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        } while (fd < 0 && errno == EINTR);
        if (fd < 0) {
            const int err = errno;
            std::error_code ec;
            if (err == EACCES && fs::is_directory(*it, ec)) continue;
            return Status{Code::os, err, "opening state parent " + parent.string() + ": " +
                                         std::generic_category().message(err)};
        }
        core::platform::Handle checked_parent(fd);
#endif
        auto st = publish(it->u8string());
        if (!st.ok()) return st;
    }
    return Status{};
}

inline core::platform::Status durable_state_tree(const std::string& dir) {
    return publish_state_tree(std::filesystem::u8path(dir), core::platform::durable_make_directory);
}

} // namespace nexus::app::common
