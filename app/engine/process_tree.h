// Ends a program with everything it started, by the ids of its own processes: the leader's pid as it was spawned, and
// its descendants as the process table names them (each a pid with its start time, so a number used again is never
// taken for one of them). Never by a name or a pattern. v1: drivers/rpc/nexus_rpc/driver.py harness_tree, end_tree.
//
// A process group is not enough: `setsid sleep 1000 &` leaves it. Each process found is stopped before the table is
// read again, so nothing can start another while the tree is read, and the tree is killed when a reading finds no more.
// On Linux nexus-wall-exec --subreaper makes the walled program the parent of what its children leave behind, so a
// double fork stays in the tree; on macOS such a process belongs to launchd and only its group reaches it.
//
// It reads the process table (some milliseconds): for a worker thread, never the engine's loop.
#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace nexus::app::engine {

struct ProcessId {
    std::int64_t pid = 0;
    std::int64_t ppid = 0;
    std::uint64_t started = 0;  // the system's own start time; with the pid, one process
};

// The table's rows, or false when it cannot be read.
bool read_process_ids(std::vector<ProcessId>& out);

// The descendants of `root` in `table`, nearest first; `root` itself is not one.
std::vector<ProcessId> descendants_of(const std::vector<ProcessId>& table, std::int64_t root);

// Stops, finds and kills every descendant of `leader`, which must be a child of this process not yet reaped (so its
// number is still its own). The leader is left stopped: its owner kills its group and reaps it. How many were killed.
std::size_t end_descendants(std::int64_t leader);

}  // namespace nexus::app::engine
