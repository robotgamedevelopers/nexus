// This machine's process table for the kill rule (nexus_kill.h), read natively: v1 ran `/bin/ps` twice
// (drivers/claude/src/nexus-kill.ts psTable); v2 runs no program for it. macOS: sysctl KERN_PROC_ALL for each
// process's pid, parent and name (p_comm, the name pkill and killall match, as ps's ucomm), and KERN_PROCARGS2 for its
// command line. Linux: /proc/<pid>/stat for the parent and name (comm), /proc/<pid>/cmdline for the command line.
// A command line that does not read (another login's process, a kernel thread, one that ended between reads) is its
// name, as ps shows it; a process that ended between reads has no row.
//
// It reads the operating system, so it is called off the engine's loop (app/engine/admin_guard_jobs.cpp) and its own
// test is functional (app/guards/tests/proc_table_test.cpp).
#pragma once

#include <string>
#include <vector>

#include "nexus_kill.h"

namespace nexus::guards {

/** The table, or false with why (the words' cause code `process_table`) when it cannot be read at all. */
bool read_process_table(std::vector<ProcRow>& out, std::string& why);

}  // namespace nexus::guards
