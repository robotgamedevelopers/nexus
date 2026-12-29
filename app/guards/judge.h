// One tool call judged by the guards a seat carries, in v1.0.80's order (drivers/claude/src/wall.ts rootHooks and
// wallHooks): later work that no stop could clear (later-work.ts), the root rule (roots.ts), the kill rule, then the ssh
// identity rule. The admin's Claude is held to all four, any other Claude to the first. A shell's command is read
// (is_shell_tool), and for the root rule the paths of any other tool. A call the guards cannot judge is refused, never let through (v1: "could
// not check this call").
//
// What this reads is an argument (the process table, the allow list's text, realpath), so the judgement itself is
// pure; app/engine/admin_guard_jobs.cpp gives it the real ones off the engine's loop.
#pragma once

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "nexus_kill.h"
#include "shell_words.h"
#include "ssh_identity.h"

namespace nexus::guards {

struct GuardRules {
    bool kill = false;          // a kill that would end nexus's own processes
    bool ssh_identity = false;  // an ssh that does not prove its own key (the admin seat only)
    bool root = false;          // a command, or a tool's path, that acts on a root (roots.h)
    bool later_work = false;    // a cron or a trigger that outlives the session, and so the person's stop
};

struct ToolCall {
    std::string tool_name;
    std::optional<std::string> command;  // tool_input.command when it is text
    std::string cwd;                     // the hook's cwd ("" when the harness gave none)
    std::vector<std::pair<std::string, std::string>> paths{};  // the input's fields that name a path, those that are text
    bool durable = false;                // tool_input.durable is true
};

/** Whether the call is later work the person's stop could not clear: a durable cron, which comes back in the next session,
 *  or a remote trigger, which runs outside this machine. */
bool is_later_work(const std::string& tool_name, bool durable);

/** What the judgement reads, each only when a call needs it. */
struct JudgeReads {
    std::string home;                                  // the seat's home (the person's, for the admin)
    std::string fallback_cwd;                          // where a call with no cwd runs (the seat's directory)
    std::function<bool()> stop{};                      // ends a long line's reading for the root rule: it is refused
    std::int64_t server = 0;                           // the nexus server's pid
    std::int64_t harness = 0;                          // this seat's harness's pid
    std::function<bool(std::vector<ProcRow>&, std::string&)> table;  // false with a cause code
    // The allow list file's text; nothing when there is no file (the default list holds). False with a cause code.
    std::function<bool(std::optional<std::string>&, std::string&)> allow_text;
    RealPath realpath = spelled_realpath();
};

struct Judgement {
    enum class Kind { allow, ssh_identity, kill, unchecked, later_work, root };
    Kind kind = Kind::allow;
    std::string json;   // ssh_identity and kill: the refusal for its words (to_json); later_work: the tool; root: its words
    std::string cause;  // unchecked: why, a cause code (scripts/policy/admin_guards.star CAUSES)
};

Judgement judge_tool_call(const ToolCall& call, const GuardRules& rules, const JudgeReads& reads);

/** A judgement as one line of text and back (the async job's payload); a line that does not read is unchecked. */
std::string encode_judgement(const Judgement& j);
Judgement decode_judgement(const std::string& text);

}  // namespace nexus::guards
