// nexus application: nexus-tools, the folded catalog verb (was the Go helper in tools/toolkit).
#pragma once

#include <string>
#include <string_view>

namespace nexus::app::toolkit {

struct CallResult {
    bool ok = false;
    std::string text;
};

// One nexus_tools call. action/tool/name are the request fields; full is the whole answer.
CallResult call_fields(std::string_view action, std::string_view tool, std::string_view name, bool full);

// mcp-call body, at most 4096 bytes, the same refusal as the Go helper on a bad request.
CallResult call_json(std::string_view raw);

// CLI: argv is mcp-call, stdin_data is at most the first 4097 bytes. Writes the answer or one error line.
int mcp_main(int argc, char** argv, std::string_view stdin_data, std::string& stdout_text, std::string& stderr_text);

}  // namespace nexus::app::toolkit
