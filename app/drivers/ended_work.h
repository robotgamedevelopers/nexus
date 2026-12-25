// What a driver started, and what became of it when the driver ended: v1.0.80's src/server/driver_jobs.h (the process
// tree, whom an end signals, one line for the AI per process) and the notice src/server/supervisor.cpp keeps of it
// (noteEndedWork, endedWorkSeen, releaseEndedWork, endedWorkBlock). Pure: no OS, no clock, no store. The process table
// it reads is the ProcessHost's (child_process.h); models/AppEndedWork.tla is its model.
//
// Why a tree and not only the driver's process group: the driver leads a group of its own, but its harness starts each
// background shell in a group of that shell's own, so a signal to the driver's group never reaches it, and it runs on,
// reparented to init. So the manager follows the driver's descendants by parent id, keeps each one while it lives (the
// same pid and start time), and ends the group each background job leads when the driver ends. Never by name, and
// never a process it did not see the harness start. The limit: one both started and orphaned between two looks is
// never seen.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace nexus::app::drivers {

// How often the running drivers' trees are looked at (v1 kJobRefreshMs), the time from SIGTERM to SIGKILL for a job
// (v1 Timing::termGrace), and from that kill to the look that says whether it went (v1 kKillLookMs).
inline constexpr std::uint64_t kJobRefreshMs = 2'000;
inline constexpr std::uint64_t kJobTermGraceMs = 2'000;
inline constexpr std::uint64_t kKillLookMs = 100;
// The most lines a notice keeps, and the most jobs seen to finish on their own (v1 kMaxEndedWork).
inline constexpr std::size_t kMaxEndedWork = 16;

// One process: its id, its parent's, its group's, when it started (any unit that tells a reused pid from the process
// before it) and its short name.
struct JobRow {
    std::int64_t pid = 0;
    std::int64_t ppid = 0;
    std::int64_t pgid = 0;
    std::uint64_t start = 0;
    std::string name;
    // A background job: at some look it led a group of its own with its parent in the driver's group. Kept while it lives.
    bool job = false;
};
using Tracked = std::vector<JobRow>;

// The tree after a look at `table`: every process of `before` that still runs, and every process descending from `root`
// or from one of those. `root` itself is never in it. Ordered by pid. With `root_held` false the driver has exited and
// been collected, so its pid may be another program's by now: nothing descends from it, and only what was followed
// before, and its own descendants, are found.
Tracked track(const Tracked& before, const std::vector<JobRow>& table, std::int64_t root, bool root_held = true);

// What a driver's end signals beyond the driver's own group: the group of each background job. Not a program that left
// its job's group (a daemon), nor nexus's own program or anything below one: a group holding one is ended member by
// member around it. `targets`: the processes hit.
struct EndPlan {
    std::vector<std::int64_t> pids;
    std::vector<std::int64_t> groups;
    Tracked targets;
};
EndPlan plan_end(const Tracked& tracked, std::int64_t root);
bool nexus_program(const JobRow& r);

// The same plan less what a look before this one already dealt with (`known`: asked, or left running on purpose).
EndPlan plan_late(const Tracked& tracked, std::int64_t root, const Tracked& known);

// Of `targets`, the ones still running (the same pid and start) in `table`, with their rows as they are there.
Tracked still_running(const Tracked& targets, const std::vector<JobRow>& table);
// "3 processes: zsh (2), sleep", for the log. Empty for none.
std::string describe_ended(const Tracked& ended);
// "zsh (pid 102)": how a line names its process, and how a later line about it finds it.
std::string job_key(const JobRow& r);
// One line per process, never more than the evidence says: asked to stop (outcome unknown), finished on its own before
// the end, or left running. `before`: jobs seen running and then gone; `after`: the look at the end.
std::vector<std::string> ended_work_lines(const Tracked& before, const Tracked& after, const EndPlan& plan,
                                          std::int64_t root, const std::string& at);

// The words of a later read: gone, or still there after its SIGKILL; and those for a driver no server saw end.
std::string gone_line(const std::string& key, const std::string& asked, const std::string& at);
std::string stuck_line(const std::string& key, const std::string& asked, const std::string& at);
std::string unseen_end_line();
// The sub-agents and tasks a harness reported, when its driver ends: its end is the only observation of them.
std::vector<std::string> child_lines(const std::vector<std::string>& labels, std::size_t count, bool by_nexus,
                                     const std::string& at);

// The notice of ended work one session owes its AI, in the session's record: written at the front of its next prompt,
// and kept until the driver speaks of the turn that carried it, or the AI releases it (nexus_own).
struct EndedWorkNotice {
    std::vector<std::string> lines;
    std::uint64_t id = 0;       // ended-work-<id>; 0: none
    std::uint64_t turn = 0;     // the turn that carried it, not yet confirmed; 0: to be written
    std::uint8_t repeat = 0;    // why it is written again: 1 nexus restarted, 2 its driver ended
    std::vector<std::string> later;  // newer evidence, seen while it was in flight

    bool empty() const { return lines.empty() && later.empty(); }
    bool owed() const { return !lines.empty() && turn == 0; }

    // Adds lines (a new notice takes `next_turn` for its id); past kMaxEndedWork the oldest are counted in a first line.
    void note(std::vector<std::string> added, std::uint64_t next_turn);
    // The driver that was given it ended, or nexus restarted, before it was confirmed: it is written again.
    void resend(std::uint8_t why);
    // Evidence of what became of its processes, by job_key: in place of the line about each, or beside a notice in flight.
    void seen(std::vector<std::pair<std::string, std::string>> evidence, std::uint64_t next_turn);
    // The driver spoke of the turn that carried it. What was seen meanwhile is the next notice.
    void confirm(std::uint64_t next_turn);
    // The AI took it off by its id: its lines go into `carried`. False for any other id.
    bool release(std::uint64_t notice, std::vector<std::string>& carried, std::uint64_t next_turn);
    // As the AI will be sent it next: newer evidence over the line it supersedes.
    std::vector<std::string> shown() const;
    // What goes at the front of a prompt. Empty when nothing is owed.
    std::string block() const;

    // As nexus_own list shows it, a line each; its release's answer, with the lines taken off; and the words for an id
    // that names none.
    std::vector<std::string> listed(const std::string& conversation) const;
    static std::string released(const std::string& number, const std::string& conversation,
                                const std::vector<std::string>& carried);
    static std::string none_waits(const std::string& number);
    // The number of an id ended-work-<number>; 0 when it is none.
    static std::uint64_t number_of(const std::string& number);

    bool operator==(const EndedWorkNotice& o) const {
        return lines == o.lines && id == o.id && turn == o.turn && repeat == o.repeat && later == o.later;
    }
};

// One running driver's processes, followed so far. In memory; handed over with the driver in a swap.
struct DriverJobs {
    Tracked tracked;
    // Jobs seen running and then gone since the last prompt or steer went to the driver: until then its harness was alive
    // to tell the AI of them itself (v1 clears them at each write).
    Tracked finished;
    void look(const std::vector<JobRow>& table, std::int64_t root, bool root_held = true);
};

}  // namespace nexus::app::drivers
