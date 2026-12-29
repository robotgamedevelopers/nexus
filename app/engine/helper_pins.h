// The helper programs' pins: the SHA-256 of every nova-* and nexus-* program, and gh, in the pinned helper directory, taken once
// when the server starts, off the engine loop. A helper runs only while its file still has the bytes it had then: the
// worker about to start it hashes it through one open descriptor, and checks that the path still names that very file.
// The program is then started by its path, not by the descriptor (macOS has no way to, and nexus-wall-exec closes every
// descriptor it was not told of), so what remains is the moment between the check and the exec, and only a process of
// the server's own login outside every wall could use it.
#pragma once

#include "core/platform/platform.h"

#include <future>
#include <map>
#include <mutex>
#include <string>

namespace nexus::app::engine {

// The lowercase hex SHA-256 of the regular file at `path` (never a symlink), read through one descriptor; refused when
// the path names another file by the end.
[[nodiscard]] core::platform::Status hash_helper_file(const std::string& path, std::string& out_hex);

class HelperPins {
public:
    // Starts hashing the directory's helpers on a thread of its own; the constructor does not wait for it.
    explicit HelperPins(std::string trusted_dir);

    // Never on the engine loop: waits for the hashing, then hashes the file again. `path` is a helper's own path in the
    // pinned directory.
    [[nodiscard]] core::platform::Status verify(const std::string& path) const;

private:
    // One helper read at a time (they are tens of megabytes), and none again while its file is the one last checked: the
    // same inode, size and change time, which only root can put back.
    mutable std::mutex mu_;
    mutable std::map<std::string, std::string> checked_;  // path -> the file as it was when it last matched
    std::shared_future<std::map<std::string, std::string>> pins_;  // file name -> hex digest
};

}  // namespace nexus::app::engine
