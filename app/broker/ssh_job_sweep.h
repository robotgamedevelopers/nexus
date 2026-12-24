#pragma once

// Row 1.19, part 2 of "remote jobs settled when an AI returns and their output bounded": the sweep of an AI's automatic
// nexus_ssh declarations on the owned-work ledger, ported from v1.0.80 (drivers/rpc/nexus_rpc/broker_tools.py:1647-1806:
// SWEEP_EVERY, SWEEP_LONGEST, SWEEP_MOST, sweep_ssh_jobs, job_state, job_ended, JobSweeper; drivers/claude/src/broker.ts;
// v1 b7ceed2eb, #2101). Model: app/models/JobSweep.tla, bound to this code by app/tests/ssh_job_sweep_walk.cpp.
//
// A declaration nexus made for a nexus_ssh job (jobs::OwnedLedger::note_ssh_job_started) is released once the job is
// done with, whether or not the AI waits on it (docs/coming-back.md "Jobs on other machines"). The sweep runs at each
// turn's start and end (kick), and again while any such declaration stays held: kSweepEverySeconds after a sweep at
// whose end fewer were held than at the last one's, twice the last wait after one with no fewer, up to
// kSweepLongestSeconds; it stops when none is held. Each sweep asks at most kSweepMost declarations, one at a time, a
// wait of no seconds on each job's machine, and one try a machine: a machine that does not answer keeps its other jobs
// held, unasked, until the next sweep. Released: a job its machine says exited (a wrapper gone without an exit is one),
// and one it has no record of (collected over a day ago, or run as another login than the AI reaches it as now): asked
// again, it would be refused the same way for ever (2026-12-18: 18 jobs run as one login, asked as another every sweep
// for 16 hours, 2,579 refused waits). A job still running, and one on a machine not reached, stay held.
//
// v1 took the ledger's first 32 every sweep, its ledger holding 32 at most. v2's ledger has no count, so the sweep goes
// round: declarations never asked first, in the order they were made, then the one asked longest ago.
//
// Time is an argument; nothing here runs a program or waits. An ask goes out through AskFn and its answer comes back
// later through answer(), on the engine's loop: the engine (app/engine/job_ledger.h JobSweeps) asks as the AI's own
// nexus_ssh wait of no seconds does, and kicks a sweep at each turn's start and end.

#include "jobs/jobs.h"

#include <cstdint>
#include <functional>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace nexus::app::broker::ssh_job {

// v1 SWEEP_EVERY, SWEEP_LONGEST, SWEEP_MOST.
inline constexpr std::int64_t kSweepEverySeconds = 600;
inline constexpr std::int64_t kSweepLongestSeconds = 4 * 3600;
inline constexpr std::size_t kSweepMost = 32;

// What a job's machine said to a wait of no seconds (v1 job_state): exited (with its code, or "killed": the wrapper
// died before it wrote one), still running, no record of it, or no answer (ssh did not reach it, the call ran out, or
// the script refused: v1 reads each as the machine not reached).
enum class MachineSays { exited, running, unknown, unreached };
const char* machine_says_name(MachineSays says);

struct MachineAnswer {
    MachineSays says = MachineSays::unreached;
    std::string exit;  // with exited: the code's word as the script printed it (at most 16 bytes), or "killed"
};

// Reads what the remote job script printed to a wait (ssh_job::job_command's): the first of its own lines among the
// first eight, or, past those (a login shell that says more), the first that names `job`. `code` is ssh's exit code, none
// when the call's deadline cut it.
MachineAnswer read_machine_answer(std::optional<int> code, std::string_view output, std::string_view job = {});

// Whether the sweep is done with the job (v1 job_ended): exited, or unknown to its machine.
bool done_with(MachineSays says);

// One ask: a wait of no seconds on `job` on `host`, for the declaration `own_id`. Its answer names its ticket.
struct SweepAsk {
    std::uint64_t ticket = 0;
    std::string own_id;
    std::string host;
    std::string job;
};

enum class SweepPhase { idle, asking, waiting };
const char* sweep_phase_name(SweepPhase phase);

struct SweepSettings {
    std::int64_t every = kSweepEverySeconds;
    std::int64_t longest = kSweepLongestSeconds;
    std::size_t most = kSweepMost;
};

class JobSweeper {
public:
    // Sends an ask; false when it could not go (the coordinator refused it): the sweeper reads that as no answer.
    using AskFn = std::function<bool(const SweepAsk&)>;

    JobSweeper(jobs::OwnedLedger& ledger, std::string owner, AskFn ask, SweepSettings settings = {});

    // A turn's start or end: a sweep now, in place of any under way or waiting (its ask's answer will be stale).
    void kick(std::int64_t now);
    // The engine's tick: the next sweep, when it is due. True when one started.
    bool tick(std::int64_t now);
    // The answer to an ask. False, and nothing changed, for any ticket but the ask under way's.
    bool answer(std::uint64_t ticket, const MachineAnswer& said, std::int64_t now);
    // The AI's driver ends: no sweep until the next kick.
    void close();

    SweepPhase phase() const { return phase_; }
    std::int64_t due() const { return due_; }  // with waiting
    std::int64_t wait_seconds() const { return wait_; }
    int before() const { return before_; }  // -1: no sweep has ended since the kick
    bool quiet() const { return quiet_; }
    const std::optional<SweepAsk>& asking() const { return asking_; }
    // The ask under way is of a declaration still on the ledger (false: the AI released it meanwhile).
    bool asking_live() const;
    // This sweep's declarations still to ask (own ids), and the machines that did not answer it.
    std::vector<std::string> todo() const;
    const std::set<std::string>& unreached() const { return unreached_; }
    // The ask order of the held declarations (own ids): those never asked, in the order they were made; then the
    // rest, the one asked longest ago first.
    std::vector<std::string> fresh() const;
    std::vector<std::string> asked_order() const;

    // The walk's reversed faults (app/tests/ssh_job_sweep_walk.cpp --faulty-*), each of which JobSweepTrace.tla must
    // reject: a job its machine has no record of held; a stale answer acted on; every wait kSweepEverySeconds.
    struct Faults {
        bool unknown_held = false;
        bool stale_acts = false;
        bool no_backoff = false;
    };
    void set_faults_for_test(Faults faults) { faults_ = faults; }

private:
    struct Todo {
        std::string own_id;
        std::string host;
        std::string job;
    };

    std::vector<jobs::OwnedEntry> held_ssh() const;
    bool on_ledger(const std::string& own_id) const;
    void start(std::int64_t now);
    void go(std::int64_t now);
    void take(const SweepAsk& ask, const MachineAnswer& said, bool live);

    jobs::OwnedLedger& ledger_;
    std::string owner_;
    AskFn ask_;
    SweepSettings settings_;
    Faults faults_;

    SweepPhase phase_ = SweepPhase::idle;
    std::int64_t due_ = 0;
    std::int64_t wait_ = 0;
    int before_ = -1;
    bool quiet_ = false;
    std::vector<Todo> todo_;
    std::size_t next_ = 0;
    std::set<std::string> unreached_;
    std::optional<SweepAsk> asking_;
    std::uint64_t tickets_ = 0;
    std::vector<std::string> asked_;     // own ids in the order last asked, oldest first (may name released ones)
    std::vector<SweepAsk> sent_faulty_;  // with stale_acts only: every ask sent
};

}  // namespace nexus::app::broker::ssh_job
