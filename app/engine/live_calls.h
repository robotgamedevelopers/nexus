// The tool calls that end when the person's message is to run now (v1.0.80: drivers/rpc/nexus_rpc/driver.py
// preempt_person_steer, _PreemptHandle; broker_tools.py _run_preemptable; project_tools.py shell, Cancellable):
// nexus_ssh, nexus_github and project_shell. The AI is in such a call for as long as it runs, an hour or more, and reads
// nothing meanwhile, so the call is ended and answered with v1's sentence, and the message runs. Only what waits here is
// ended: a job nexus_ssh started on another machine runs on there.
//
// A call ends so in two ways. On a harness that takes no message into its running turn (Antigravity), look(), each time
// round the loop, ends the calls a waiting message is behind. On every other, end() does when the person has the message
// go in now (DriverSessionManager's empty Enter and /goal). Another AI's message and a timer end none.
//
// A message waits behind the AI's own calls only. A sub-agent's alone holds nothing up, and is never ended; one over the
// sub-agents' own connection ends with the AI's own of the same turn, as in v1.
//
// The third way, give_up(), is the harness's: it cancelled the request (MCP notifications/cancelled).
//
// On the loop only, but for a Listed's end. app/engine/models/EngineProjectShell.tla; tests/engine_project_shell_walk.cpp.
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "app/broker/traits.h"
#include "app/engine/async_jobs.h"

namespace nexus::app::engine {

class LiveCalls {
public:
    struct Call {
        std::string connection, request, ai, session;
        std::string harness_call;  // CallerContext::harness_call
        bool child = false;        // over a sub-agent's connection
        std::uint64_t turn = 0;    // the turn open when it was asked
        std::uint64_t job = 0;
        bool by_message = false;   // the person's message ended it
    };
    struct Config {
        std::function<std::uint64_t(const std::string& session)> open_turn;
        // DriverSessionManager::person_waits_behind_turn.
        std::function<bool(const std::string& session)> message_waits;
        // DriverSessionManager::turn_waits_on; left out: every call over the harness's own connection is the AI's own.
        std::function<bool(const std::string& session, const std::string& harness_call, std::uint64_t turn)> own;
    };

private:
    struct State;

public:
    // A call's place in the list, for as long as its answer is owed: the last copy to go takes it out, on whatever thread.
    class Listed {
    public:
        Listed(std::shared_ptr<State> state, std::uint64_t id) : state_(std::move(state)), id_(id) {}
        ~Listed();
        Listed(const Listed&) = delete;
        Listed& operator=(const Listed&) = delete;
        void set_job(std::uint64_t job);
        [[nodiscard]] bool by_message() const;

    private:
        std::shared_ptr<State> state_;
        std::uint64_t id_;
    };

    LiveCalls(AsyncJobCoordinator& jobs, Config config);

    // Whether a call asked now would only hold up a message that waits already: it is answered at once, and does nothing.
    [[nodiscard]] bool message_waits(const broker::CallerContext& caller) const;
    [[nodiscard]] std::shared_ptr<Listed> put(const broker::CallerContext& caller);

    // Whether a call was ended.
    bool end(const std::string& session);
    void look();
    void give_up(const broker::CallerContext& caller, const std::string& request);

    [[nodiscard]] std::size_t size() const;

private:
    [[nodiscard]] std::vector<std::pair<std::uint64_t, Call>> copy() const;

    AsyncJobCoordinator& jobs_;
    Config config_;
    std::shared_ptr<State> state_;
    std::uint64_t next_ = 0;
};

}  // namespace nexus::app::engine
