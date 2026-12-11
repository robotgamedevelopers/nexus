// nexus application: nexus-tools, the folded catalog verb (was the Go helper in tools/toolkit).
#pragma once

#include <string>
#include <string_view>
#include <vector>

namespace nexus::app::toolkit {

struct CallResult {
    bool ok = false;
    std::string text;
};

struct HostCommand {
    std::string program;
    std::vector<std::string> argv;
    std::vector<std::string> env;
    std::string cwd;
    int timeout_seconds = 10;
};

struct HostOutput {
    int exit_code = -1;
    bool timed_out = false;
    std::string combined_output;
    std::string error;
};

// Host execution interface for standalone nexus-tools (fleet ansible preview and nexus-sandbox diagnostics).
// The in-process broker passes nullptr so those operations stay strictly fail-closed.
class HostRunner {
public:
    virtual ~HostRunner() = default;
    virtual bool executable_path(std::string& out, std::string& error) const = 0;
    virtual bool make_temp_dir(std::string_view prefix, std::string& out, std::string& error) const = 0;
    virtual void remove_dir(const std::string& path) const = 0;
    virtual HostOutput run(const HostCommand& cmd) const = 0;
};

// One nexus_tools call. action/tool/name are the request fields; full is the whole answer.
// The 4-arg form passes no HostRunner and keeps fleet plan/check and sandbox check/probe/plan fail-closed.
CallResult call_fields(std::string_view action, std::string_view tool, std::string_view name, bool full);
CallResult call_fields(std::string_view action, std::string_view tool, std::string_view name, bool full,
                       const HostRunner* runner);

// mcp-call body, at most 4096 bytes, the same refusal as the Go helper on a bad request.
CallResult call_json(std::string_view raw);
CallResult call_json(std::string_view raw, const HostRunner* runner);

// CLI: argv is mcp-call, stdin_data is at most the first 4097 bytes. Writes the answer or one error line.
int mcp_main(int argc, char** argv, std::string_view stdin_data, std::string& stdout_text, std::string& stderr_text,
             const HostRunner* runner = nullptr);

}  // namespace nexus::app::toolkit
