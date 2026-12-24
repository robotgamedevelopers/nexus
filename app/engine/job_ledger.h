// One owned-work ledger (rows 1.9, 1.12, 1.19): what an AI declared it owns and its nexus_ssh jobs on other machines, in
// the engine's store (jobs::OwnedLedger over A2OwnedStore), as v1.0.80 keeps it in the server's (src/sync/hub.cpp,
// docs/coming-back.md "Jobs on other machines"). The broker's nexus_own and nexus_ssh write it through EngineOwnedLedger;
// JobSweeps asks the machines about its jobs and releases the ones done with. Model: app/engine/models/JobLedger.tla,
// bound by app/tests/job_ledger_walk.cpp.
//
// A run's job is on the ledger, committed, before ssh is started, and comes off when a call or a sweep finds it ended.
// (v1 declares it when the call's reply says it still runs, so a server that dies during the call forgets it.) A machine
// has no record of a job whose script has not begun, so a sweep asks nothing about one whose call is open, and does not
// believe "no record" of one declared less than kNoRecordBelievedAfterSeconds ago.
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
#include <set>
#include <string>
#include <vector>

namespace nexus::app::engine {

class EngineOwnedLedger final : public broker::OwnedWorkLedger {
public:
    explicit EngineOwnedLedger(jobs::OwnedLedger& ledger) : ledger_(ledger) {}

    bool declare(const std::string& ai_name, const std::string& what, const std::string& until,
                 const std::string& how_to_stop, std::string& out_id, std::string& why) override;
    bool release(const std::string& ai_name, const std::string& id, std::string& why) override;
    std::vector<broker::OwnedWorkItem> list(const std::string& ai_name) const override;
    bool ssh_job_started(const std::string& ai_name, const std::string& host, const std::string& job_id,
                         const std::string& command, std::string& why) override;
    void ssh_job_finished(const std::string& ai_name, const std::string& host, const std::string& job_id) override;
    std::shared_ptr<void> ssh_job_call(const std::string& ai_name, const std::string& host,
                                       const std::string& job_id) override;
    [[nodiscard]] bool in_flight(const std::string& ai_name, const std::string& host, const std::string& job_id) const;

private:
    // Shared with the calls, which may outlive this.
    struct Calls {
        std::mutex mu;
        std::multiset<std::string> open;
    };
    jobs::OwnedLedger& ledger_;
    std::shared_ptr<Calls> calls_ = std::make_shared<Calls>();
};

// How long after its declaration a machine's "no record of it" is not believed: ssh whose call has ended (the server
// stopped, the connection cut) may still be starting the script there.
inline constexpr std::int64_t kNoRecordBelievedAfterSeconds = 120;

// What `ai` left running, one line each in v1's words (src/sync/ledger.cpp renderLedger): for its return summary and
// nexus_own list.
std::vector<std::string> left_running_lines(const jobs::OwnedLedger& ledger, const std::string& ai);

// A sweeper per AI (broker::ssh_job::JobSweeper), kicked at each turn's start and end and ticked with the engine.
class JobSweeps {
public:
    using Answer = std::function<void(const broker::ssh_job::MachineAnswer&)>;
    // Asks `host` about `job` as `ai`. True: `answer` is called once, later. False: it could not be asked.
    using Ask = std::function<bool(const std::string& ai, const std::string& host, const std::string& job, Answer answer)>;

    // `in_flight`: whether the call that started a job is still open; its machine is not asked then. `now_seconds` is the
    // ledger's clock.
    using InFlight = std::function<bool(const std::string& ai, const std::string& host, const std::string& job)>;
    JobSweeps(jobs::OwnedLedger& ledger, Ask ask, InFlight in_flight, std::function<std::int64_t()> now_seconds,
              std::int64_t believed_after = kNoRecordBelievedAfterSeconds)
        : ledger_(ledger),
          ask_(std::move(ask)),
          in_flight_(std::move(in_flight)),
          now_(std::move(now_seconds)),
          believed_after_(believed_after) {}

    // A turn of `ai` began or ended: its sweep starts at the next tick (never inside the caller).
    void turn_edge(const std::string& ai) { kicked_.insert(ai); }
    void tick();
    // No sweep until the next turn edge; answers still on their way are dropped.
    void close();
    [[nodiscard]] const broker::ssh_job::JobSweeper* sweeper(const std::string& ai) const;

private:
    broker::ssh_job::JobSweeper& for_ai(const std::string& ai);
    bool ask(const std::string& ai, const broker::ssh_job::SweepAsk& ask);

    jobs::OwnedLedger& ledger_;
    Ask ask_;
    InFlight in_flight_;
    std::function<std::int64_t()> now_;
    std::int64_t believed_after_;
    std::set<std::string> kicked_;
    // Shared so that an answer that comes after close() or a removal finds nothing.
    std::map<std::string, std::shared_ptr<broker::ssh_job::JobSweeper>> sweepers_;
};

}  // namespace nexus::app::engine
