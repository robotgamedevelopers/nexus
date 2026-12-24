// No kill by pattern reaches nexus's own processes: v1.0.80's rule (drivers/claude/src/nexus-kill.ts, change
// b49725b23), ported to v2 with v1's cases as its tests (app/guards/tests/guards_test.cpp).
//
// What is nexus's own: the server, every process it started (each AI's harness, bus hook, service), and everything
// those started, except what the asking AI's own harness started (its shells and their children), which stays the AI's
// to end. A `pkill`, `killall` or `kill` (a pid, a group, `-1`, or pids fed by pgrep) that would select one of them is
// refused, naming them. A command run on another machine (`ssh host pkill ...`) is that machine's business.
//
// v1 ran in a node driver between the server and Claude, and left out its harness's children; v2 starts the harness
// itself, so the pid given here is the harness's own (the admin's Claude process): its descendants are the AI's, and
// the harness itself is nexus's (`pkill claude` is refused, as in v1).
//
// This file decides; its words are scripts/policy/admin_guards.star kill_words(). Pure: the process table is an
// argument, read only for a command that kills; a pattern is a POSIX extended regular expression, as pkill's own.
#pragma once

#include <cstdint>
#include <functional>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "shell_words.h"

namespace nexus::guards {

/** One process: `name` is the one pkill and killall match (ucomm on macOS, comm on Linux), `args` its command line. */
struct ProcRow {
    std::int64_t pid = 0;
    std::int64_t ppid = 0;
    std::string name;
    std::string args;
};

/** The pids of nexus's own processes: `server` and its descendants, less the strict descendants of `harness`. */
std::set<std::int64_t> nexus_own_pids(const std::vector<ProcRow>& table, std::int64_t server, std::int64_t harness);

struct KillRefusal {
    std::vector<std::string> shown;  // the kill's words (too_deep: the whole command)
    std::vector<ProcRow> hits;       // the nexus processes it would end, in table order
    bool too_deep = false;           // its substitutions nest past kMaxNestingDepth: refused unread, no table read
};

/**
 * Why a shell command is refused because a kill in it would reach nexus's own processes, or nothing. `table` is
 * called only when the command has a kill.
 */
std::optional<KillRefusal> nexus_kill_refusal(const std::string& command,
                                              const std::function<std::vector<ProcRow>()>& table,
                                              std::int64_t server, std::int64_t harness,
                                              int max_depth = kMaxNestingDepth);

/** The refusal as JSON for scripts/policy/admin_guards.star kill_words(): {"shown": [...], "hits": [{pid, args}]}. */
std::string to_json(const KillRefusal& refusal);

}  // namespace nexus::guards
