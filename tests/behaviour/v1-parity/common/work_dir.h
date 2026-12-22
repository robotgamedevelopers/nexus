#pragma once

// A parity test keeps its state in its own working directory, named with this process.
// Two runners on one host share a login and the system temp directory; a fixed name there
// lets one job delete the other's engine state.

#include <cctype>
#include <filesystem>
#include <string>

#if defined(_WIN32)
#include <process.h>
#else
#include <unistd.h>
#endif

namespace nexus::v1_parity {

inline std::filesystem::path v1_parity_work_dir(const std::string& name) {
#if defined(_WIN32)
    const long pid = static_cast<long>(_getpid());
#else
    const long pid = static_cast<long>(::getpid());
#endif
    std::string safe;
    safe.reserve(name.size());
    for (unsigned char c : name) {
        safe.push_back(std::isalnum(c) || c == '-' || c == '_' ? static_cast<char>(c) : '_');
    }
    return std::filesystem::current_path() / ".nexus-v1-parity" / (safe + "-" + std::to_string(pid));
}

}  // namespace nexus::v1_parity
