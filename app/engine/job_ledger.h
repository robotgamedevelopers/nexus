// One owned-work ledger (rows 1.9, 1.12, 1.19): what an AI declared it owns and its nexus_ssh jobs on other machines, in
// the engine's store (jobs::OwnedLedger over A2OwnedStore), as v1.0.80 keeps it in the server's (src/sync/hub.cpp,
// docs/coming-back.md "Jobs on other machines"). The broker's nexus_own and nexus_ssh write it through EngineOwnedLedger;
// JobSweeps asks the machines about its jobs and releases the ones done with. Model: app/engine/models/JobLedger.tla,
// bound by app/tests/job_ledger_walk.cpp.
//
// A run's job is on the ledger, committed, before ssh is started, and comes off when a call or a sweep finds it ended.
// (v1 declares it when the call's reply says it still runs, so a server that dies during the call forgets it.) A machine
// has no record of a job whose script has not begun, so a sweep asks nothing about one whose call is open, and does not
// believe "no record" until kNoRecordBelievedAfterSeconds after its call ended (or this server started, or it was
// declared, whichever is last).
//
// Everything here runs on the engine's loop. An ask is the AI's own `nexus_ssh wait` of no seconds, on a connection of the
// sweeps' own.
#pragma once

#include "app/broker/ssh_github.h"
#include "app/broker/ssh_job_sweep.h"
#include "jobs/jobs.h"

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace nexus::app::engine {

class EngineOwnedLedger final : public broker::OwnedWorkLedger {
public:
    // `now_seconds` is the ledger's clock; a call may end on any thread, so it is called on any.
    EngineOwnedLedger(jobs::OwnedLedger& ledger, std::function<std::int64_t()> now_seconds)
        : ledger_(ledger), calls_(std::make_shared<Calls>()) {
        calls_->now = std::move(now_seconds);
    }

    bool declare(const std::string& ai_name, const std::string& what, const std::string& until,
                 const std::string& how_to_stop, std::string& out_id, std::string& why) override;
    bool release(const std::string& ai_name, const std::string& id, std::string& why) override;
    std::vector<broker::OwnedWorkItem> list(const std::string& ai_name) const override;
    bool ssh_job_started(const std::string& ai_name, const std::string& host, const std::string& job_id,
                         const std::string& command, std::string& why) override;
    void ssh_job_finished(const std::string& ai_name, const std::string& host, const std::string& job_id) override;
    std::shared_ptr<void> ssh_job_call(const std::string& ai_name, const std::string& host,
                                       const std::string& job_id) override;
    // When the call that started a job ended: nothing while it is open, 0 when this server knows of none.
    [[nodiscard]] std::optional<std::int64_t> call_ended(const std::string& ai_name, const std::string& host,
                                                         const std::string& job_id) const;

private:
    // Shared with the calls, which may outlive this.
    struct Calls {
        std::mutex mu;
        std::multiset<std::string> open;
        std::map<std::string, std::int64_t> ended;  // those that ended a short while ago
        std::function<std::int64_t()> now;
    };
    jobs::OwnedLedger& ledger_;
    std::shared_ptr<Calls> calls_;
};

// How long a machine's "no record of it" is not believed after a job's call ended: ssh whose call has ended (the server
// stopped, the connection cut) may have asked for the script, and the machine may still be starting it.
inline constexpr std::int64_t kNoRecordBelievedAfterSeconds = 120;

// v1 kMaxOwnedPerAI: the declarations an AI may hold by nexus_own. Its nexus_ssh jobs do not count and are never refused:
// one that runs is on the ledger, however many there are.
inline constexpr std::size_t kMaxOwnDeclarations = 32;

// What `ai` left running, one line each in v1's words (src/sync/ledger.cpp renderLedger): for its return summary and
// nexus_own list. `states`: by own id, what a job's machine last said of it, in place of "unknown to nexus".
std::vector<std::string> left_running_lines(const jobs::OwnedLedger& ledger, const std::string& ai,
                                            const std::map<std::string, std::string>& states = {});

// A sweeper per AI (broker::ssh_job::JobSweeper), kicked at each turn's start and end and ticked with the engine.
class JobSweeps {
public:
    using Answer = std::function<void(const broker::ssh_job::MachineAnswer&)>;
    // Asks `host` about `job` as `ai`. True: `answer` is called once, later. False: it could not be asked.
    using Ask = std::function<bool(const std::string& ai, const std::string& host, const std::string& job, Answer answer)>;

    // `call_ended`: EngineOwnedLedger::call_ended; while it says nothing the machine is not asked. `now_seconds` is the
    // ledger's clock.
    using CallEnded =
        std::function<std::optional<std::int64_t>(const std::string& ai, const std::string& host, const std::string& job)>;
    JobSweeps(jobs::OwnedLedger& ledger, Ask ask, CallEnded call_ended, std::function<std::int64_t()> now_seconds,
              std::int64_t believed_after = kNoRecordBelievedAfterSeconds)
        : ledger_(ledger),
          ask_(std::move(ask)),
          call_ended_(std::move(call_ended)),
          now_(std::move(now_seconds)),
          started_(now_()),
          believed_after_(believed_after) {}

    // A turn of `ai` began or ended: its sweep starts at the next tick (never inside the caller), or once the ask under
    // way is answered, so that no ssh is left behind and no job loses its place; an ask that has taken kAskMost is
    // dropped.
    void turn_edge(const std::string& ai) { kicked_.insert(ai); }
    // Where a session of `ai`'s stands, at each poll: a turn_edge when it is not where it was, whatever moved it (a
    // prompt or a message opens a turn outside the poll). A session first seen is one only with a turn open.
    void turn_seen(const std::string& ai, const std::string& session, std::uint64_t open_turn, std::uint64_t next_turn) {
        const std::pair<std::uint64_t, std::uint64_t> now{open_turn, next_turn};
        const auto [it, first] = turns_.try_emplace(session, now);
        if (first ? open_turn != 0 : it->second != now) turn_edge(ai);
        it->second = now;
    }
    void tick();
    // left_running_lines with what the machines said (v1 reconcile_summary's words), and a line for each job the sweeps
    // found ended that no summary has named yet (the newest kEndedKept).
    [[nodiscard]] std::vector<std::string> lines(const std::string& ai) const;
    // The AI was given a summary with these lines: the ended ones among them are done with.
    void told(const std::string& ai, const std::vector<std::string>& lines);
    static constexpr std::size_t kEndedKept = 32;
    // No sweep for `seconds`, then again for every AI whose jobs were being asked about; answers still on their way are
    // dropped (an upgrade that finds other work, and may be tried again soon).
    void pause(std::int64_t seconds);
    [[nodiscard]] const broker::ssh_job::JobSweeper* sweeper(const std::string& ai) const;

private:
    struct Said {
        std::map<std::string, std::string> states;  // by own id, of jobs still on the ledger
        std::vector<std::string> ended;             // whole lines
    };
    broker::ssh_job::JobSweeper& for_ai(const std::string& ai);
    [[nodiscard]] bool held(const std::string& ai, const std::string& own_id) const;
    void note(const std::string& ai, const jobs::OwnedEntry& job, const broker::ssh_job::MachineAnswer& said);
    bool ask(const std::string& ai, const broker::ssh_job::SweepAsk& ask);

    jobs::OwnedLedger& ledger_;
    Ask ask_;
    CallEnded call_ended_;
    std::function<std::int64_t()> now_;
    std::int64_t started_;
    std::int64_t believed_after_;
    static constexpr std::int64_t kAskMost = 120;
    std::set<std::string> kicked_;
    std::map<std::string, std::int64_t> asked_at_;  // by AI, its last ask
    std::int64_t paused_until_ = 0;
    std::map<std::string, Said> said_;
    std::map<std::string, std::pair<std::uint64_t, std::uint64_t>> turns_;  // per session: its open turn, its next
    // Shared so that an answer that comes after pause() or a removal finds nothing.
    std::map<std::string, std::shared_ptr<broker::ssh_job::JobSweeper>> sweepers_;
};

}  // namespace nexus::app::engine
