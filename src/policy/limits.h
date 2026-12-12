// The server's timers and limits, which the policy owns (policy/rules/config.json "server_limits", the server policy's
// decide("server_limits"), docs/policy.md "Server timers and limits"). Glenn, 2026-11-30: "Ideally we make Nexus.app as
// small as possible, with everything in starlark and data": the binary keeps the primitives (a deadline, a count) and the
// policy says how long and how many.
//
// Every value has one named key, a default (today's value: a policy that names none behaves as the build always did) and
// a range. A value outside its range, a key this build does not know, or a value that is not a whole number is refused
// whole, never clamped: the values in use stay the last good ones, and the refusal is said (LimitsSource).
//
// Pure: no clock (time is an argument), no files, no processes. The policy is read through a function the caller gives.
#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace nexus::policy {

struct ServerLimits {
    // `nexus-server new`'s whole wait for a server to start and answer (server.cpp kNewLimitMs).
    std::uint64_t newLimitMs = 30000;
    // The longest an AI's check (a driver started with --check) may take, and how many run at once (ai_health.h).
    // 150 s: a check's steps each have 60 s (the drivers' check deadlines), and the probe outlasts them, so a slow step
    // is said by name; a probe that runs out is unknown, never not ready (Glenn, 2026-12-12: "Run out of time should be
    // longer, like 30s or 60s"; "We shouldn't be red because we are overloaded. We should just be slower.").
    std::uint64_t probeMs = 150000;
    std::uint64_t probesAtOnce = 3;
    // How often an AI not ready, and one ready, is checked again (ai_readiness.h).
    std::uint64_t notReadyRecheckMs = 30000;
    std::uint64_t readyRecheckMs = 900000;
    // How often the server checks the AIs' logins (server.cpp kLoginCheckMs).
    std::uint64_t loginCheckMs = 3600000;
    // A sign-in's deadline from its claim (sync/signin.h), and its helper's steps (server/signin_runner.cpp): the grace
    // between SIGTERM and SIGKILL, the helper's wait to say its line, and a replay's wait for an answer.
    std::uint64_t signInDeadlineMs = 600000;
    std::uint64_t signInKillGraceMs = 2000;
    std::uint64_t signInHelperMs = 2000;
    std::uint64_t signInReplayMs = 5000;
    // The bus listener (server/bus_listener.cpp): nova-bus's --exec deadline for one delivery, the restart wait after a
    // hook exits, its cap while an inbox keeps refusing, and the wait for a hook asked to release its inbox.
    std::uint64_t busDeliveryTimeoutMs = 8000;
    std::uint64_t busRetryMs = 2000;
    std::uint64_t busRefusedRetryCapMs = 30000;
    std::uint64_t busReleaseWaitMs = 5000;
    // A broken session's recovery (server/supervisor.h): how many within a window, the window, and the wait before each
    // by the number already run in the window (the last repeats). 0 recoveries turns it off.
    std::uint64_t maxRecoveries = 3;
    std::uint64_t recoveryWindowMs = 600000;
    std::vector<std::uint64_t> recoveryBackoffMs{5000, 30000, 120000};
    // Failed driver starts in a row after which none starts until the person's next prompt (supervisor.h).
    std::uint64_t maxFailedStarts = 3;
    // A driver's steps (supervisor.h Timing): from its start to its hello, from a stop to its turn's done, from closing
    // its input to SIGTERM, and from SIGTERM to SIGKILL; and the wait for the line after a hello that lacks "limit".
    // 60 s each, the outer limit for a slow step (Glenn, 2026-12-12); either passing is slowness, never a failure
    // (Supervisor::endSlow).
    std::uint64_t helloMs = 60000;
    std::uint64_t stopMs = 60000;
    std::uint64_t endGraceMs = 2000;
    std::uint64_t termGraceMs = 2000;
    std::uint64_t limitRefusalGraceMs = 1000;
    // A nexus_* tool's answer (every harness's driver; drivers/claude/src/result-cap.ts, drivers/rpc/nexus_rpc/
    // result_cap.py): one larger than toolAnswerBytes is given as its first toolHeadBytes, the path of a file in the
    // AI's work dir holding the whole of it (its first toolSpillFileBytes), and how to read it; a driver keeps its
    // newest toolSpillKeep such files, and housekeeping removes the rest once quiet (docs/housekeeping.md).
    std::uint64_t toolAnswerBytes = 65536;
    std::uint64_t toolHeadBytes = 8192;
    std::uint64_t toolSpillFileBytes = 64ull << 20;
    std::uint64_t toolSpillKeep = 32;
    // A sub-agent a driver counts that shows no step for this long is shown stalled, not live: left out of the
    // child-agents count (its pip) and named stalled in nexus_health, never ended (drivers/rpc/nexus_rpc/backends.py
    // AntigravityAgents, models/RpcChildAgents.tla Stall). Each driver reads it from NEXUS_CHILD_STALL_MS.
    std::uint64_t childStallMs = 900000;

    bool operator==(const ServerLimits&) const = default;
};

// One key of the table: its name, where it lives, and its inclusive range.
struct LimitKey {
    const char* name;
    std::uint64_t ServerLimits::* field;
    std::uint64_t low, high;
};
const std::vector<LimitKey>& limitKeys();
// The list key's name and the bounds of its length and of each element.
inline constexpr const char* kBackoffKey = "recovery_backoff_ms";
inline constexpr std::size_t kBackoffMaxLength = 16;
inline constexpr std::uint64_t kBackoffMaxMs = 3600000;

// `json`, an object of keys, on top of the defaults: an absent key keeps its default. False, with `why` naming the key
// and its range, for an unknown key, a value that is not a whole number or is out of its range, or text that is not an
// object; `out` is then untouched.
bool parseServerLimits(const std::string& json, ServerLimits& out, std::string& why);

// The environment variable each driver reads its tool-answer limits from, and its value for `limits`:
// "answer=<bytes>,head=<bytes>,file=<bytes>,keep=<count>", the head never more than the answer.
inline constexpr const char* kToolAnswerVariable = "NEXUS_TOOL_ANSWER";
std::string toolAnswerEnv(const ServerLimits& limits);
// The environment variable each driver reads child_stall_ms from, in milliseconds.
inline constexpr const char* kChildStallVariable = "NEXUS_CHILD_STALL_MS";

// What the policy answers now (a function that gives the server policy's answer to "server_limits", or why it failed).
using LimitsRead = std::function<std::string(std::string& why)>;

// The limits in use: the last good ones, read again from the policy at most each `rereadMs` of the clock the caller
// gives (and at once by reload()). A refusal never changes them. Not thread-safe: the server's one thread.
class LimitsSource {
public:
    explicit LimitsSource(LimitsRead read, std::function<void(const std::string&)> say = {},
                          std::uint64_t rereadMs = 1000)
        : read_(std::move(read)), say_(std::move(say)), rereadMs_(rereadMs) {}
    // Read now. True when the policy's answer is good (the limits in use are then it); false with `why` when refused.
    // `changed` says whether the values in use differ from before. A refusal is said once through `say`, as it stands.
    bool reload(std::string& why, bool& changed);
    // The limits in use at `now`, read again first when the last read is `rereadMs` old. Changes bump generation().
    const ServerLimits& get(std::uint64_t now);
    const ServerLimits& current() const { return limits_; }
    std::uint64_t generation() const { return generation_; }

private:
    LimitsRead read_;
    std::function<void(const std::string&)> say_;
    std::uint64_t rereadMs_;
    ServerLimits limits_{};
    std::uint64_t generation_ = 0;
    std::uint64_t nextAt_ = 0;
    bool tried_ = false;
    std::string lastWhy_{};
};

}  // namespace nexus::policy
