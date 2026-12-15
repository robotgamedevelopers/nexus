#pragma once

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <random>
#include <string>

namespace check {

// Isolates a test process into a unique per-process subdirectory of its current working directory,
// restoring the original working directory and removing the scratch directory on scope exit.
class ScopedCoreWorkDir {
public:
    ScopedCoreWorkDir() {
        namespace fs = std::filesystem;
        orig_ = fs::current_path();
        std::random_device rd;
        const std::uint64_t rnd = (static_cast<std::uint64_t>(rd()) << 32) ^ static_cast<std::uint64_t>(rd());
        const auto tick = static_cast<unsigned long long>(
            std::chrono::steady_clock::now().time_since_epoch().count());
        dir_ = orig_ / ("run-" + std::to_string(rnd) + "-" + std::to_string(tick));
        std::error_code ec;
        fs::remove_all(dir_, ec);
        fs::create_directories(dir_);
        fs::current_path(dir_);
    }
    ~ScopedCoreWorkDir() {
        namespace fs = std::filesystem;
        std::error_code ec;
        if (!orig_.empty()) fs::current_path(orig_, ec);
        if (!dir_.empty()) fs::remove_all(dir_, ec);
    }
    ScopedCoreWorkDir(const ScopedCoreWorkDir&) = delete;
    ScopedCoreWorkDir& operator=(const ScopedCoreWorkDir&) = delete;

private:
    std::filesystem::path orig_;
    std::filesystem::path dir_;
};

}  // namespace check
