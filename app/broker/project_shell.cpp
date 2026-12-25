#include "app/broker/project_shell.h"

#include <algorithm>
#include <vector>

#include "app/broker/mcp_server.h"
#include "app/broker/ssh_job.h"

namespace nexus::app::broker {

const char* const kProjectShellInterrupted =
    "[nexus: interrupted \xE2\x80\x94 the person just sent a live message; end this turn immediately with one short line "
    "or no tool calls so their message runs now]";

namespace {

constexpr std::size_t kTailBytes = 4096;  // OutputCapSpec::for_tool(project_shell)
constexpr std::size_t kLastLines = 8, kLastBytes = 1024;

// A value as Python's repr writes it, for the words that quote what was asked.
std::string repr(const JsonValue& v) {
    if (v.is_string()) return "'" + v.string_val + "'";
    const std::string text = dump_json(v);
    return text == "true" ? "True" : text == "false" ? "False" : text;
}

// A failed command's last lines, first in its answer; nothing when they are the whole output, which follows anyway.
std::string last_lines(const ProjectShellEnd& end) {
    std::string_view last = end.output;
    if (end.cut) last = last.substr(last.size() > kTailBytes ? last.size() - kTailBytes : 0);
    while (!last.empty() && last.back() == '\n') last.remove_suffix(1);
    const std::size_t all = last.size();
    std::size_t from = last.size();
    for (std::size_t lines = 0; lines < kLastLines; ++lines) {
        const std::size_t nl = from == 0 ? std::string_view::npos : last.rfind('\n', from - 1);
        if (nl == std::string_view::npos) {
            from = 0;
            break;
        }
        from = nl;
    }
    if (from != 0) ++from;
    last.remove_prefix(std::max(from, last.size() > kLastBytes ? last.size() - kLastBytes : 0));
    if (!end.cut && last.size() == all) return {};
    return "[project_shell: the output's last lines]\n" + ssh_job::utf8_replace(last) +
           "\n[project_shell: the output from its start]\n";
}

}  // namespace

const ToolSpec& project_shell_tool() {
    static const ToolSpec tool = [] {
        ToolSpec t;
        t.name = kProjectShell;
        t.description =
            "Run a shell command in your home, the assigned project, with write access: read and edit files, git "
            "commit, pull and push, build and test here. Your harness's own shell and file tools may be off in nexus; "
            "this one is not. The command is stopped, its process group with it, after timeoutSeconds (default 600; any "
            "length you want, there is no upper limit); the result then says it timed out, with the limit it had, so a "
            "build that needs longer is run again with a higher timeoutSeconds (a harness may end one tool call sooner "
            "on its own).";
        std::string why;
        (void)parse_json(
            R"J({"type":"object","properties":{"command":{"type":"string"},"timeoutSeconds":{"type":"integer","minimum":1,"description":"How long the command may run before it is stopped (default 600; no upper limit)"}},"required":["command"],"additionalProperties":false})J",
            t.input_schema, why);
        return t;
    }();
    return tool;
}

bool read_project_shell_ask(const JsonValue& args, ProjectShellAsk& out, std::string& why) {
    const JsonValue* command = args.find("command");
    if (command == nullptr || !command->is_string() || command->string_val.size() > kProjectShellCommandBytes ||
        command->string_val.find('\0') != std::string::npos ||
        command->string_val.find_first_not_of(" \t\n\v\f\r") == std::string::npos) {
        why = "Supply a nonempty project command";
        return false;
    }
    out.command = command->string_val;
    const JsonValue* asked = args.find("timeoutSeconds");
    if (asked == nullptr || asked->is_null()) return true;
    if (!asked->is_int() || asked->int_val < 1) {
        why = "timeoutSeconds is a whole number of seconds, 1 or more (any length you want; there is no upper limit). It "
              "was " + repr(*asked) + ".";
        return false;
    }
    constexpr std::uint64_t kForever = 2147483647;
    out.seconds = static_cast<std::uint64_t>(asked->int_val);
    out.timeout_ms = std::min(out.seconds, kForever) * 1000;
    return true;
}

std::string project_shell_answer(const ProjectShellAsk& ask, const ProjectShellEnd& end) {
    std::string body = ssh_job::utf8_replace(end.output);
    if (!end.after.empty()) {
        if (!body.empty() && body.back() != '\n') body += '\n';
        body += end.after;
    }
    if (end.timed_out) {
        return "Timed out after " + std::to_string(ask.seconds) +
               " s (the limit), killed: the command was stopped, its process group with it, when its timeoutSeconds ran "
               "out. Run it again with a higher timeoutSeconds if it needs longer (any length; there is no upper limit). "
               "Its output so far:\n" + body;
    }
    return "Exit " + std::to_string(end.exit_code) + "\n" + (end.exit_code != 0 ? last_lines(end) : "") + body;
}

}  // namespace nexus::app::broker
