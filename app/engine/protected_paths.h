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
// What this cannot do: a process that left its group and outlived a command that ended by itself (as in v1) may change
// them while no command runs, and what it left is then what the next command finds. Nor does it know a repository of the
// AI's own beneath the project. So nothing outside a wall may run git in an AI's folder as if it were the person's.
//
// What is held is 64 MB at most, the shallowest first; past it a file is told by its times and is not put back, and a
// folder tells only of names added or gone.
//
// It reads and writes files: for a worker thread, never the engine's loop.
#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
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
    // Asked again and again by what may take long: true ends it where it is.
    using Stop = std::function<bool()>;
    static bool never() { return false; }

    // Reads them as they are now.
    explicit ProtectedPaths(std::string project, const Stop& stop = never);

    // Compares them with what was read, puts back every one that differs, and names the first; empty when none does.
    // (v1 put back only the one it named.)
    std::string restore_changed(const Stop& stop = never) const;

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
    bool was_folder_ = false;  // .git was; else git_ is what it was, empty for nothing
    Tree git_;
};

// One project's protected paths while commands run in it, several at once: all are held to what the first of them found,
// and a reading and a putting back never cross. So a command is told of a change another of the AI's made meanwhile, and
// what the person changes there while commands run is put back too (v1 the same, for one command's time).
// app/engine/models/EngineProtectedPaths.tla; tests/engine_protected_paths_walk.cpp.
class ProtectedProject {
public:
    explicit ProtectedProject(std::string project) : project_(std::move(project)) {}

    // One command's part in it. However the command ends, begun or refused, this ends with it, and the paths are looked at.
    class Hold {
    public:
        ~Hold() { (void)leave(nullptr); }
        Hold(const Hold&) = delete;
        Hold& operator=(const Hold&) = delete;
        // Once every process of the command has ended: ProtectedPaths::restore_changed. `cancel` is set
        // when its answer was given without it, before or while this works; null is the same as set.
        std::string leave(const std::atomic<bool>* cancel) {
            return project_ ? std::exchange(project_, nullptr)->leave(cancel) : std::string();
        }

    private:
        friend class ProtectedProject;
        explicit Hold(std::shared_ptr<ProtectedProject> project) : project_(std::move(project)) {}
        std::shared_ptr<ProtectedProject> project_;
    };
    // Null: cancelled, and not held.
    static std::unique_ptr<Hold> hold(std::shared_ptr<ProtectedProject> project, const std::atomic<bool>& cancel);

private:
    bool enter(const std::atomic<bool>& cancel);
    std::string leave(const std::atomic<bool>* cancel);
    std::mutex mu_;
    std::string project_;
    int inside_ = 0;
    std::optional<ProtectedPaths> before_;
};

}  // namespace nexus::app::engine
