// The tool calls that end when the person's message is to run now (v1.0.80: drivers/rpc/nexus_rpc/driver.py
// preempt_person_steer, _PreemptHandle; broker_tools.py _run_preemptable; project_tools.py shell, Cancellable):
// nexus_ssh, nexus_github and project_shell. The AI is in such a call for as long as it runs, an hour or more, and reads
// nothing meanwhile, so the call is ended and answered with v1's sentence, and the message runs. Only what waits here is
// ended: a job nexus_ssh started on another machine runs on there.
//
// A call ends so in two ways. On a harness that takes no message into its running turn (Antigravity), look(), each time
// round the loop, ends the calls a waiting message is behind. On Codex, Grok and Muse, end() does when the person has the
// message go in now (DriverSessionManager's empty Enter). On Claude nothing does, as in v1: the call goes on to its own end,
// and Claude reads the message then. Another AI's message and a timer end none.
//
// A message waits behind the AI's own calls only. A sub-agent's alone holds nothing up, and is never ended; one over the
// sub-agents' own connection ends with the AI's own of the same turn, as in v1.
//
// The third way, give_up(), is the harness's: it cancelled the request (MCP notifications/cancelled). It may do so when the
// call is ended already, or its answer on the way: who ended a call and whether anybody reads its answer are two facts.
//
// A command nexus_ssh may have started on a machine is known to its AI: an answer it reads names it, or it is on the AI's
// ledger (BrokerRunPlan::keep_job). It is put there, once and on the loop, when the answer is given and says so
// (ssh_github.cpp finish_ssh), when the harness gives the call up after that, and when no answer is ever given, the call's
// connection having closed, or the server closing (settle).
//
// But for the person's stop: it clears everything, the ledger too (v1 Hub::blankSlate), and what an AI had started before it
// is forgotten, whenever and by whichever of these ways it would be put there; the job runs on, and the server's log says
// where. Every way asks at one place, Listed::keeper: whether the AI was stopped since the call was asked.
//
// On the loop only, but for a Listed's end. app/engine/models/EngineProjectShell.tla; tests/engine_project_shell_walk.cpp.
#pragma once

#include <atomic>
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
        bool child = false;       // over a sub-agent's connection
        std::uint64_t turn = 0;   // the turn open when it was asked
        std::uint64_t job = 0;
        bool by_message = false;  // the person's message ended it
        bool unread = false;      // the harness gave it up
        // Listed::keeps, and that no answer came of it.
        std::shared_ptr<std::atomic<bool>> may_run;
        std::function<void()> keep;
        std::uint64_t stops = 0;  // the AI's, when it was asked
        bool dropped = false;
    };
    struct Config {
        std::function<std::uint64_t(const std::string& session)> open_turn;
        // DriverSessionManager::person_waits_behind_turn.
        std::function<bool(const std::string& session)> message_waits;
        // DriverSessionManager::turn_waits_on; left out: every call over the harness's own connection is the AI's own.
        std::function<bool(const Call& call)> own;
        std::function<void(const std::string& line)> log;  // left out: the server's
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
        [[nodiscard]] bool unread() const;
        // The call starts something elsewhere that outlives it, `name`: `keep`, on the loop, when nobody reads its answer and
        // `may_run`. The answer: `keep` for whoever finishes the call, which does nothing when the AI was stopped meanwhile.
        std::function<void()> keeps(std::shared_ptr<std::atomic<bool>> may_run, std::function<void()> keep, std::string name);
        // Its answer is given; `over`: with nothing left running.
        void answered(bool over);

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
    // Keeps what the calls started that are gone with no answer; look() does too.
    void settle();
    // The AI was stopped, as the person's stop does it: nothing it started before is kept from now on.
    void forget(const std::string& ai);
    // A connection (CallerContext::connection) closed: no cancel comes over it any more.
    void closed(const std::string& connection);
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
