// v1-parity behaviour test for the board: the one seam between the test and v2.
//
// The test (board_parity_test.cpp) drives v2 only through this interface: an AI's MCP tools/call of
// nexus_bus_status, tools/list, and where an AI's work directory is. Everything it compares is v1's user-visible
// text (tests/fixtures/v1-parity/board/cases.json). When the board lands in v2 and is reached some other way than
// one McpServer with per-call CallerContexts (a BoardHost in BrokerConfig, one broker per AI over one engine, ...),
// only make_v2_surface (board_surface.cpp) changes; the cases and the comparisons do not.
#pragma once

#include <memory>
#include <string>
#include <vector>

namespace nexus::behaviour::board {

struct Reply {
    bool rpc_ok = false;     // a JSON-RPC result (not an error object)
    bool is_error = false;   // result.isError
    std::string text;        // result.content[0].text, or the JSON-RPC error's message
    std::string raw;         // the whole reply, for the report
};

class Surface {
public:
    virtual ~Surface() = default;
    // One tools/call of nexus_bus_status as `ai`, with `arguments_json` (a JSON object). Safe to call from several
    // threads at once: the race cases do.
    virtual Reply bus_status(const std::string& ai, const std::string& arguments_json) = 0;
    // tools/list as `ai`: the raw JSON-RPC reply.
    virtual std::string tools_list(const std::string& ai) = 0;
    // The work directory nexus gives `ai`, absolute, as the server would print it.
    virtual std::string work_dir(const std::string& ai) const = 0;
};

// A fresh v2 surface whose state lives under `root` (an empty directory the test made), with these AIs configured
// and each one's work directory made.
std::unique_ptr<Surface> make_v2_surface(const std::string& root, const std::vector<std::string>& ais);

}  // namespace nexus::behaviour::board
