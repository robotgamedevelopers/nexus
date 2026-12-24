// The files of an AI's project that a project_shell command never leaves changed, because a program outside the AI's
// wall runs or trusts them: git's hooks and configuration, the MCP servers' list and Claude's settings (v1.0.80,
// drivers/rpc/nexus_rpc/project_tools.py PROTECTED_PROJECT_PATHS). macOS's wall refuses the write itself
// (SeatWallRequest::deny_write); Linux's cannot, so there they are read before the command and put back after it, and
// the command's answer is the refusal, as in v1.
//
// The project is the AI's to write, and what it left running may still change it while this puts files back, so every
// step here is taken beneath the project's own directory, one name at a time, following no link: v1 wrote through
// whatever path the AI had left there.
//
// It reads and writes files: for a worker thread, never the engine's loop.
#pragma once

#include <array>
#include <cstdint>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace nexus::app::engine {

inline constexpr std::array<std::string_view, 5> kProtectedProjectPaths = {".git/hooks", ".git/config", ".git/commondir",
                                                                           ".mcp.json", ".claude"};

// The first of .git and the protected paths that is a link, or empty.
std::string protected_path_that_is_a_link(const std::string& project);

class ProtectedPaths {
public:
    // Reads them as they are now.
    explicit ProtectedPaths(std::string project);

    // Compares them with what was read, puts back every one that differs, and names the first; empty when none does.
    // (v1 put back only the one it named.)
    std::string restore_changed() const;

    struct Entry {
        char kind = 'f';  // f file, d directory, l link, o anything else (never opened)
        std::uint32_t mode = 0;
        std::string data;          // a file's bytes, a link's target
        bool kept = true;          // false: too large to hold, so `data` is what tells a change and it cannot be put back
    };
    using Tree = std::map<std::string, Entry>;  // by the name beneath the protected path; "" is the path itself

private:
    std::string project_;
    std::array<Tree, kProtectedProjectPaths.size()> before_;  // empty: it was not there
};

// One project's protected paths while commands run in it, several at once: all are held to what the first of them found,
// and a reading and a putting back never cross. So a command is told of a change another of the AI's made meanwhile.
// app/engine/models/EngineProtectedPaths.tla; tests/engine_protected_paths_walk.cpp.
class ProtectedProject {
public:
    explicit ProtectedProject(std::string project) : project_(std::move(project)) {}
    void enter();         // before a command
    std::string leave();  // once every process of it has ended: ProtectedPaths::restore_changed

private:
    std::mutex mu_;
    std::string project_;
    int inside_ = 0;
    std::optional<ProtectedPaths> before_;
};

}  // namespace nexus::app::engine
