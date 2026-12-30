// project_shell: the shell of an AI whose harness has none in nexus (Muse, Grok, Antigravity), as v1.0.80 serves it
// (drivers/rpc/nexus_rpc/project_tools.py; the schema is tools.json's). This is the tool's face: what it is listed as,
// what a call may ask, and the words of its answers. app/engine/project_shell.h runs the command.
#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <string_view>

#include "app/broker/json.h"
#include "app/broker/traits.h"

namespace nexus::app::broker {

struct ToolSpec;
struct BrokerInfraResult;

inline constexpr const char* kProjectShell = "project_shell";
// tools.json's timeoutArg: the seconds a command may run when the call names none, and how much longer nexus waits for
// the runner than the command may run.
inline constexpr std::uint64_t kProjectShellSeconds = 600;
inline constexpr std::uint64_t kProjectShellMarginSeconds = 60;
inline constexpr std::size_t kProjectShellCommandBytes = 131072;

const ToolSpec& project_shell_tool();

struct ProjectShellAsk {
    std::string command;
    std::uint64_t seconds = kProjectShellSeconds;       // what the answer says of its limit
    std::uint64_t timeout_ms = kProjectShellSeconds * 1000;  // held to what a clock can count (68 years)
};

// The call's arguments, or false with the words to answer.
bool read_project_shell_ask(const JsonValue& args, ProjectShellAsk& out, std::string& why);

// How a command ended, as the answer says it. `output` is what it printed as the runner holds it: whole, or its first
// 12,288 and last 4,096 bytes with the marker between.
struct ProjectShellEnd {
    int exit_code = 0;  // -N: ended by signal N
    bool timed_out = false;
    std::string output;
    bool cut = false;
    std::string after;  // a line of nexus's own, last
};

std::string project_shell_answer(const ProjectShellAsk& ask, const ProjectShellEnd& end);

// What a call is answered when the person's message, or the harness's own cancel, ended it: this tool's, and nexus_ssh's and
// nexus_github's (v1 broker_tools.py INTERRUPTED_TEXT).
extern const char* const kProjectShellInterrupted;

// Who runs it. Every call is on the broker's owner thread; `answer` is called at most once, there too, and not at all
// when the call's connection has closed.
class ProjectShellHost {
public:
    using Answer = std::function<void(const BrokerInfraResult&)>;
    virtual ~ProjectShellHost() = default;
    // Whether this caller's session is served the tool: only then is it listed, and its call known.
    [[nodiscard]] virtual bool serves(const CallerContext& caller) const = 0;
    // `request`: the call's id on its connection, by which the harness may cancel it.
    virtual void call(const CallerContext& caller, const std::string& request, const JsonValue& args, Answer answer) = 0;
    // MCP's notifications/cancelled: the harness gave the call up, one of this tool or a nexus_ssh or nexus_github one. One
    // not running is nothing.
    virtual void cancel(const CallerContext& caller, const std::string& request) = 0;
};

}  // namespace nexus::app::broker
