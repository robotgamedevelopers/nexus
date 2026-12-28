// project_shell in the engine (the tool: app/broker/project_shell.h; v1.0.80: drivers/rpc/nexus_rpc/project_tools.py
// `shell`). A call is one run of the walled runner, as the seat its connection was opened for, in that seat's own
// wall: /bin/sh -c <command> in the AI's project. What resolves the command's words, reads the project or runs the
// person's login shell for its PATH happens in the run itself, on its worker, never on the engine's loop.
//
// A run ends by itself, at its deadline, or when its call ends: the harness cancels it, the harness's connection
// closes (its driver ended or was restarted), the person stops the AI, or a message of the person's waits behind the
// turn of a harness that takes none meanwhile. The first ends the command's process group, as v1. The others take every
// process the command's living shell is an ancestor of: on Linux, in the wall, all it started (--subreaper); on macOS,
// and for the admin AI, which has no wall, not one that left the group and lost its parent, nor any that left the
// group once the shell itself has ended.
//
// The network is open, as v1's: every machine and port but 22, which no wall of v2's has. On macOS, as in v1, that is
// outbound only, so a command cannot serve there.
//
// One difference from v1: a call the harness or the person ended is answered at once, so the refusal for a protected
// path it changed is not said, though the path is put back.
// app/engine/models/EngineProjectShell.tla; tests/engine_project_shell_walk.cpp walks this class against it.
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include "app/broker/project_shell.h"
#include "app/drivers/wall_spec.h"
#include "app/engine/shell_setup.h"
#include "app/engine/walled_runner.h"

namespace nexus::app::engine {

class ProtectedProject;

class ProjectShell final : public broker::ProjectShellHost {
public:
    // The caller's session, as the engine holds it: only one whose harness has no shell of its own.
    struct Session {
        std::string id;
        std::string conversation;     // the harness's own id for it, once it has one
        std::string antigravity_home;  // an Antigravity session's account home, for what agy wrote there; else empty
        bool message_waits = false;   // DriverSessionManager::person_waits_behind_turn
    };
    struct Config {
        std::string state_dir;
        std::string login_home;  // the server login's own home
        std::string fixed_path;  // tests: the PATH to give, with no login shell run
        std::function<AsyncConnectionTag()> connection;  // the connection of the call being answered
        std::function<std::optional<Session>(const std::string& ai, const std::string& session_id)> session;
        // What the AI's git is given (GitGrant::settings); not ok: the command is not run.
        std::function<core::platform::Status(const std::string& ai, bool admin, drivers::GitSettings& out)> git;
    };

    ProjectShell(WalledProcessRunner& runner, AsyncJobCoordinator& jobs, Config config);
    ~ProjectShell() override;

    [[nodiscard]] bool serves(const broker::CallerContext& caller) const override;
    void call(const broker::CallerContext& caller, const std::string& request, const broker::JsonValue& args,
              Answer answer) override;
    void cancel(const broker::CallerContext& caller, const std::string& request) override;

    // On the loop, each time round: ends the commands a waiting message of the person's is behind.
    void look_for_waiting_messages();

    [[nodiscard]] std::size_t running() const { return calls_->copy().size(); }

private:
    struct Call {
        std::string connection, request, ai, session;
        bool child = false;  // over a sub-agent's connection
        std::uint64_t job = 0;
    };
    // The loop's list. A job dropped with its connection may let go of its call on its worker, so it has a lock.
    class Calls {
    public:
        void put(std::uint64_t id, Call call);
        void set_job(std::uint64_t id, std::uint64_t job);
        void erase(std::uint64_t id);
        std::vector<Call> copy() const;

    private:
        mutable std::mutex mu_;
        std::map<std::uint64_t, Call> calls_;
    };
    // Which wall lines a conversation has been shown (v1 WallBanner). Workers of one conversation share it.
    struct Banner {
        std::mutex mu;
        std::string conversation;
        std::map<std::string, bool> shown;
    };
    // What the runs share and keep alive, however long they outlast this object.
    struct Shared {
        explicit Shared(Config c) : config(std::move(c)), path(config.fixed_path) {}
        Config config;
        ShellPath path;
        std::mutex stand_ins_mu;
        std::string stand_ins;
        std::mutex projects_mu;
        std::map<std::string, std::shared_ptr<ProtectedProject>> projects;  // by real path
    };
    struct Run;

    static core::platform::Status start(Shared& shared, Run& run, WalledRunRequest& request, WalledSeatConfig& seat,
                                        const std::atomic<bool>& cancel);
    static void finish(Run& run, WalledRunResult& result, const std::atomic<bool>& cancel);

    WalledProcessRunner& runner_;
    AsyncJobCoordinator& jobs_;
    std::shared_ptr<Shared> shared_;
    std::shared_ptr<Calls> calls_;  // the running ones; a run's answer, or its end without one, takes it out
    std::uint64_t next_ = 0;
    std::map<std::string, std::shared_ptr<Banner>> banners_;
};

// The folders of an Antigravity AI's own harness home its shell reads (v1 antigravity_grants): agy writes an answer
// over some 8 KB to a file of the conversation's and hands the AI its path. Empty but for real folders in their place.
std::vector<std::string> antigravity_reads(const std::string& account_home, const std::string& conversation,
                                           const std::string& state_dir);

}  // namespace nexus::app::engine
