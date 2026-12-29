// The sweeps of the AIs' nexus_ssh jobs on other machines, and what each AI is told of them (row 1.19), as v1.0.80
// (docs/coming-back.md "Jobs on other machines"; src/sync/ledger.cpp renderLedger; drivers/rpc/nexus_rpc/broker_tools.py
// sweep_ssh_jobs, reconcile_summary). A job on the owned-work ledger (jobs::OwnedLedger) whose machine says it ended comes
// off, whether or not the AI waits for it, and the AI's next return summary says how it ended.
//
// A turn that opens with a return summary asks first, and waits for the answers for 30 s in all, as v1
// (turn_waits); one that a machine did not answer in that time goes on without. An end no summary has named yet is kept
// in the store, so a restart does not lose it.
//
// Everything here runs on the engine's loop. An ask is the AI's own `nexus_ssh wait` of no seconds, off the loop, on a
// connection of the sweeps' own: a machine that does not answer holds up only the sweep of the AI whose job it has. The
// order and the pace are broker::ssh_job::JobSweeper's (app/models/JobSweep.tla).
#pragma once

#include "app/broker/ssh_job_sweep.h"
#include "jobs/jobs.h"

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace nexus::app::engine {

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

    // The lines that name ends no summary has named yet, by AI, and where a change to one AI's is kept (none left: empty).
    using Untold = std::map<std::string, std::vector<std::string>>;
    using Keep = std::function<void(const std::string& ai, const std::vector<std::string>& lines)>;
    // `now_seconds` is the ledger's clock.
    JobSweeps(jobs::OwnedLedger& ledger, Ask ask, std::function<std::int64_t()> now_seconds, Untold untold = {}, Keep keep = {})
        : ledger_(ledger), ask_(std::move(ask)), now_(std::move(now_seconds)), keep_(std::move(keep)) {
        for (auto& [ai, lines] : untold) said_[ai].ended = std::move(lines);
    }

    // A turn of `ai` began or ended: its sweep starts at the next tick (never inside the caller), or once the ask under
    // way is answered, so that no ssh is left behind and no job loses its place; an ask that has taken kAskMost is
    // dropped.
    void turn_edge(const std::string& ai) { kicked_.insert(ai); }
    // Where a session of `ai`'s stands, at each poll: a turn_edge when it is not where it was, whatever moved it (a
    // prompt or a message opens a turn outside the poll). A session first seen is one only with a turn open.
    void turn_seen(const std::string& ai, const std::string& session, std::uint64_t open_turn, std::uint64_t next_turn) {
        const std::pair<std::uint64_t, std::uint64_t> now{open_turn, next_turn};
        const auto [it, first] = turns_.try_emplace(session, now);
        if (first ? open_turn != 0 : it->second != now) {
            turn_edge(ai);
            waits_.erase(session);
        }
        it->second = now;
    }
    // A turn of `ai`'s with a return summary is about to open in `session`: true while it is to wait for what the machines
    // say of the AI's jobs. The first ask starts a sweep. False with no job on the ledger, once each was asked, and
    // kTurnWaitsMost after the first ask.
    [[nodiscard]] bool turn_waits(const std::string& ai, const std::string& session);
    static constexpr std::int64_t kTurnWaitsMost = 30;  // v1.0.80's (docs/coming-back.md "Jobs on other machines")
    // The turn of `session` waits no longer (the person's stop came behind it).
    void stop_waiting(const std::string& session) {
        if (const auto it = waits_.find(session); it != waits_.end()) it->second.since = now_() - kTurnWaitsMost;
    }
    // The person stopped `ai`: nothing of its jobs is told any more.
    void forget(const std::string& ai);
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
        std::vector<std::string> ended;             // whole lines, as keep_ has them
    };
    broker::ssh_job::JobSweeper& for_ai(const std::string& ai);
    void keep(const std::string& ai) const { if (keep_) keep_(ai, said_.at(ai).ended); }
    [[nodiscard]] bool held(const std::string& ai, const std::string& own_id) const;
    // How a job stands, as v1's summary says it; `off`: it comes off the ledger with this answer.
    // `opens`: a turn waits for this answer.
    static std::string state_of(const jobs::OwnedEntry& job, const broker::ssh_job::MachineAnswer& said, bool off, bool opens);
    struct TurnWait {
        std::string ai;
        std::int64_t since = 0;
        std::uint64_t sweep = 0;  // of sweeps_begun_: the one it waits for
    };
    [[nodiscard]] bool still_waits(const TurnWait& wait) const;
    bool ask(const std::string& ai, const broker::ssh_job::SweepAsk& ask);

    jobs::OwnedLedger& ledger_;
    Ask ask_;
    std::function<std::int64_t()> now_;
    Keep keep_;
    static constexpr std::int64_t kAskMost = 120;
    std::set<std::string> kicked_;
    std::map<std::string, std::int64_t> asked_at_;  // by AI, its last ask
    std::int64_t paused_until_ = 0;
    std::map<std::string, TurnWait> waits_;               // by session
    std::map<std::string, std::uint64_t> sweeps_begun_;  // by AI, those kicked
    std::map<std::string, Said> said_;
    std::map<std::string, std::pair<std::uint64_t, std::uint64_t>> turns_;  // per session: its open turn, its next
    // Shared so that an answer that comes after pause() or a removal finds nothing.
    std::map<std::string, std::shared_ptr<broker::ssh_job::JobSweeper>> sweepers_;
};

}  // namespace nexus::app::engine
