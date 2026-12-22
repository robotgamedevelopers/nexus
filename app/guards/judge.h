// One tool call judged by the guards a seat carries, in v1.0.80's order (drivers/claude/src/wall.ts rootHooks and
// wallHooks): the kill rule, then the ssh identity rule. nexus gives every guarded seat both (v1's wallHooks gave a
// walled seat the kill rule alone; its shell cannot read ~/.ssh, so the ssh rule there is a second line). Only a shell's command is
// read (is_shell_tool); any other call goes. A call the guards cannot judge is refused, never let through (v1: "could
// not check this call").
//
// What this reads is an argument (the process table, the allow list's text, realpath), so the judgement itself is
// pure; app/engine/admin_guard_jobs.cpp gives it the real ones off the engine's loop.
#pragma once

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

#include "nexus_kill.h"
#include "shell_words.h"
#include "ssh_identity.h"

namespace nexus::guards {

struct GuardRules {
    bool kill = false;          // a kill that would end nexus's own processes
    bool ssh_identity = false;  // an ssh that does not prove its own key (the admin seat only)
};

struct ToolCall {
    std::string tool_name;
    std::optional<std::string> command;  // tool_input.command when it is text
    std::string cwd;                     // the hook's cwd ("" when the harness gave none)
};

/** What the judgement reads, each only when a call needs it. */
struct JudgeReads {
    std::string home;                                  // the seat's home (the person's, for the admin)
    std::string fallback_cwd;                          // where a call with no cwd runs (the seat's directory)
    std::int64_t server = 0;                           // the nexus server's pid
    std::int64_t harness = 0;                          // this seat's harness's pid
    std::function<bool(std::vector<ProcRow>&, std::string&)> table;  // false with a cause code
    // The allow list file's text; nothing when there is no file (the default list holds). False with a cause code.
    std::function<bool(std::optional<std::string>&, std::string&)> allow_text;
    RealPath realpath = spelled_realpath();
};

struct Judgement {
    enum class Kind { allow, ssh_identity, kill, unchecked };
    Kind kind = Kind::allow;
    std::string json;   // ssh_identity and kill: the refusal for its words (to_json)
    std::string cause;  // unchecked: why, a cause code (scripts/policy/admin_guards.star CAUSES)
};

Judgement judge_tool_call(const ToolCall& call, const GuardRules& rules, const JudgeReads& reads);

/** A judgement as one line of text and back (the async job's payload); a line that does not read is unchecked. */
std::string encode_judgement(const Judgement& j);
Judgement decode_judgement(const std::string& text);

}  // namespace nexus::guards
