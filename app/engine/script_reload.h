// The game tree's live reload, with its compile off the engine's one event loop (roadmap row 3.6).
//
// The loop asks (request). When the tree differs from the bundle in force, its compile runs as a job of the
// async job coordinator; the loop installs the result in one step when it drains the job's completion.
// Until then every call is served by the bundle in force. At most one compile runs at a time. A request that
// arrives while one runs is answered after the next look at the tree, which starts once the running compile
// is installed and so reads the tree as it is after that request. A failed compile changes nothing but the
// error recorded, and the same tree is not compiled again until it changes. A compile that another load of
// the host overtook is thrown away and the tree looked at again.
//
// Everything here runs on the loop's thread; only the job's work (StarlarkHost::prepare_game_tree_reload)
// runs off it. The model is app/engine/models/EngineScriptReload.tla; app/tests/engine_script_reload_walk.cpp
// binds it to this class.
#pragma once

#include "app/engine/async_jobs.h"
#include "app/starlark/starlark.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace nexus::app::engine {

// The coordinator connection the reload's jobs run on: the engine's own, never a client's, so that a client
// going away does not cancel a compile others wait on.
inline constexpr std::uint64_t kScriptReloadConnectionId = UINT64_MAX;

struct ScriptReloadAnswer {
    starlark::ReloadResult result;
    // A new bundle became the one in force.
    bool changed = false;
    // That bundle's sources (empty otherwise).
    std::vector<starlark::ModuleSource> went_live;
};

class ScriptReloader {
public:
    enum class Phase : std::uint8_t { idle = 0, compiling = 1 };
    using Answer = std::function<void(const ScriptReloadAnswer&)>;
    using Clock = std::function<std::uint64_t()>;

    // on_installed runs on the loop after every reload the host took (a new bundle, an unchanged tree, a
    // refused one), before any request is answered: the engine keeps its counters and error there.
    // now_ms (when given) stamps each compile job's start, as the coordinator's drain refusal shows it.
    ScriptReloader(starlark::StarlarkHost& host, std::string root, std::shared_ptr<AsyncJobCoordinator> jobs,
                   Answer on_installed = {}, Clock now_ms = {});
    ~ScriptReloader();

    ScriptReloader(const ScriptReloader&) = delete;
    ScriptReloader& operator=(const ScriptReloader&) = delete;

    // On the loop; never waits. True when the tree as it is now needs nothing (its look costs stats only):
    // the caller goes on at once and `answer` is dropped. False when a compile runs, started now or already
    // running: `answer` is called once, on the loop, after the compile that reads the tree as it is now has
    // been installed, and only while `conn` is still open (a closed connection's answer is dropped). A false
    // return with no compile started (the coordinator refused the job) answers at once with the reason.
    [[nodiscard]] bool request(AsyncConnectionTag conn = {}, Answer answer = {});

    // The answer a request that needs nothing gets: the bundle in force and the error recorded.
    [[nodiscard]] ScriptReloadAnswer settled() const;

    // True once (then false) after a reload installed a new bundle.
    [[nodiscard]] bool take_installed_new();

    [[nodiscard]] Phase phase() const noexcept { return phase_; }
    [[nodiscard]] bool look_again() const noexcept { return again_; }
    [[nodiscard]] std::size_t waiting_on_compile() const noexcept { return current_.size(); }
    [[nodiscard]] std::size_t waiting_on_next() const noexcept { return next_.size(); }
    [[nodiscard]] std::uint64_t compiles_started() const noexcept { return compiles_started_; }
    [[nodiscard]] std::uint64_t job_id() const noexcept { return job_id_; }

private:
    struct Waiter {
        AsyncConnectionTag conn;
        Answer answer;
    };
    struct Slot;

    bool start(std::vector<Waiter>& refused);
    void finished(const std::shared_ptr<Slot>& slot, const std::string& kind);
    void answer_all(std::vector<Waiter>& waiters, const ScriptReloadAnswer& ans) const;

    starlark::StarlarkHost& host_;
    const std::string root_;
    std::shared_ptr<AsyncJobCoordinator> jobs_;
    Answer on_installed_;
    Clock now_ms_;
    AsyncConnectionTag own_conn_;
    std::shared_ptr<char> alive_;

    Phase phase_ = Phase::idle;
    bool again_ = false;
    bool installed_new_ = false;
    std::uint64_t compiles_started_ = 0;
    std::uint64_t job_id_ = 0;
    std::string refused_why_;
    std::vector<Waiter> current_;
    std::vector<Waiter> next_;
};

}  // namespace nexus::app::engine
