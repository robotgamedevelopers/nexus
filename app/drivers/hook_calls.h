#pragma once

// The admin AI's two shell guards reach Claude as v1.0.80's did: a PreToolUse hook callback registered in the stream
// control protocol's initialize request (v1: the Agent SDK's hooks option, drivers/claude/src/wall.ts rootHooks and
// wallHooks), so nothing on disk is the hook for the admin's shell to edit. Claude then asks before each tool call with
// a control_request of subtype hook_callback and waits for its control_response.
//
// This file is the drivers' part: the wire (the registration, reading a call, writing its answer) and the ledger of
// calls a session's running driver has asked and nexus has not yet answered. The judgement is the engine's, off its
// loop (app/engine/admin_guard_jobs.h); its answer comes back through DriverSessionManager::answer_hook_call. The
// ledger's life is models/HookCalls.tla, walked by tests/hook_calls_walk.cpp.

#include "json.h"

#include <cstdint>
#include <functional>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace nexus::app::drivers {

// The callback id nexus registers; a hook_callback naming another is not nexus's.
inline constexpr std::string_view kGuardHookCallbackId = "nexus_admin_guards";

// The longest request id taken (Claude's are UUIDs): the ledger keeps each until its launch ends.
inline constexpr std::size_t kMaxHookRequestIdBytes = 256;

// How long Claude waits on nexus's answer before onFailure decides (seconds): above the engine's own 20 s deadline on
// a judgement (app/engine/admin_guard_jobs.h kAdminGuardDeadlineMs), which answers a refusal first.
inline constexpr unsigned kGuardHookTimeoutSeconds = 30;

// The oldest Claude Code whose hook matcher takes onFailure ("block": an error, an answer that does not read, or no
// answer refuses the call; the default, "continue", runs it). This is the build nexus measures Claude against
// (wall_spec.h kMeasuredClaudeVersion), where the cold reader of #2306 found the field. A guarded Claude that says it
// is older, or does not say, is stopped before it runs a tool (DriverSessionManager's version gate).
inline constexpr std::string_view kGuardHookMinClaudeVersion = "2.1.322";

// Whether a Claude Code version (its init message's claude_code_version) holds the guards' hook closed.
bool claude_holds_guard_hooks(std::string_view version);

// What a launch's Claude asks nexus of before a tool call: nothing; the two tools whose work would outlive the person's
// stop, for every Claude (kLaterWorkTools); or every tool, for the admin's, which no wall holds.
enum class GuardHooks : std::uint8_t { None, LaterWork, All };
inline constexpr std::string_view kLaterWorkTools[] = {"CronCreate", "RemoteTrigger"};

// The fields of a tool's input that name where it reads or searches, in the order v1 reads them (roots.ts rootToolRefusal).
inline constexpr const char* kHookPathFields[] = {"path", "file_path", "notebook_path", "pattern", "glob", "directory", "dir"};

// One PreToolUse call Claude waits on.
struct HookCall {
    std::string request_id;
    std::string tool_name;
    std::optional<std::string> command;  // tool_input.command when it is text
    std::string cwd;
    std::vector<std::pair<std::string, std::string>> paths{};  // tool_input's fields that name a path, those that are text
    bool durable = false;                                      // tool_input.durable is true
    // The call names another callback id than nexus's: nexus registered no such hook and nothing else answers it,
    // so it is refused at once, never judged and never left waiting (fail closed).
    bool foreign = false;
};

// The deny reason of a foreign call (a cause code; no Starlark is reached for it).
inline constexpr std::string_view kForeignHookReason = "foreign_hook_callback";

// What the engine judges: the call, and whose and which launch's it is.
struct GuardCall {
    std::string session_id;
    std::string ai_name;
    std::uint64_t launch = 0;
    std::int64_t harness_pid = 0;
    std::string fallback_cwd;
    bool later_work_only = false;   // a walled seat's: judged for that alone, at once
    HookCall call;
};

// The engine's judge: called on the loop for each new call; it must answer (answer_hook_call) exactly once, later.
using GuardJudge = std::function<void(GuardCall)>;

// The hooks field of Claude's initialize request: every tool's PreToolUse goes to nexus's callback (v1 gave no
// matcher), or with LaterWork those two alone, failing closed (onFailure "block") after kGuardHookTimeoutSeconds.
JsonValue claude_guard_hooks(GuardHooks hooks = GuardHooks::All);

// A Claude control_request of subtype hook_callback: read into out, and true; one naming another callback id than
// nexus's is marked foreign. False for any other line (the line is then read as it was before).
bool take_claude_hook_callback(const JsonValue& doc, HookCall& out);

// The control_response to a hook call: an empty hook answer (the call goes on) or PreToolUse's deny with its reason.
std::string claude_hook_answer_line(std::string_view request_id, const std::optional<std::string>& deny_reason);

// The calls a session's running driver asked and nexus has not answered. A launch is one driver process; a call is
// answered at most once, only to the launch that asked, and a launch's calls end with it.
/**
 * The launch numbers of one session manager: one counter for every session and every runtime, never a runtime's own,
 * so a session's runtime replaced whole (clear_session_context) never numbers its next launch as an earlier one, whose
 * judgements may still come back (models/HookCalls.tla, Clear and the "resetcount" witness).
 */
class HookLaunchNumbers {
public:
    std::uint64_t next() { return ++last_; }
    std::uint64_t last() const { return last_; }

private:
    std::uint64_t last_ = 0;
};

class HookCallLedger {
public:
    // A deliberate fault, for the walk's reversed witnesses only (tests/hook_calls_walk.cpp): never set otherwise.
    struct Faults {
        bool answer_any_launch = false;  // answer a call to whichever launch runs now
        bool keep_old_calls = false;     // a new launch keeps the old one's unanswered calls
        bool answer_twice = false;       // an answered call stays pending
    };

    void set_faults_for_walk(Faults f) { faults_ = f; }

    // A driver launch begins; what an earlier launch asked is dropped, never answered to this one.
    void begin_launch(std::uint64_t launch);
    // The running launch ended (stopped, crashed, closed): its calls are dropped.
    void end_launch();
    // A call read from the running launch: true when it is new, to be judged. False with no launch running, or for a
    // request id this launch already asked.
    bool receive(const std::string& request_id);
    // The judgement of (launch, request_id) came back: true when its answer is to be written now, the launch that
    // asked still running and the call unanswered. The call is then answered.
    bool answer(std::uint64_t launch, const std::string& request_id);

    std::uint64_t launch() const { return launch_; }
    bool running() const { return running_; }
    const std::set<std::string>& pending() const { return pending_; }
    const std::set<std::string>& answered() const { return answered_; }

private:
    Faults faults_;
    std::uint64_t launch_ = 0;
    bool running_ = false;
    std::set<std::string> pending_;   // this launch's calls awaiting their answer
    std::set<std::string> answered_;  // this launch's calls answered
};

} // namespace nexus::app::drivers
