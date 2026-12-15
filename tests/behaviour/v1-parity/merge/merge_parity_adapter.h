// The seam between the v1-parity test of /merge (merge_parity_test.cpp) and v2. v1's /merge is the person's command,
// not an MCP tool: the AI meets it only through nexus_bus_status (action name, show sessions) and the opening it is
// sent. So the test drives v2's MCP surface (McpServer::handle_json) for what the AI sends and reads, and this
// interface for the rest: the words and choices (pure), the state machine (run), and a world of sessions in which the
// person types /merge (World). The fixture's README (tests/fixtures/v1-parity/merge/README.md) defines every op.
//
// The port implements make_merge_parity_adapter() in a library target named nexus_merge_parity_adapter; the test's
// CMakeLists.txt links it when it exists. Until then the test runs with no adapter, and every case that needs one
// fails as "no v2 surface", which is the point: it says what v2 is missing.
#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "app/broker/json.h"
#include "app/broker/mcp_server.h"
#include "app/broker/traits.h"

namespace nexus::v1parity::merge {

using app::broker::JsonValue;

// Sessions on one server, as the hub cases need them: the AIs "ada" and "bea" on harness claude with the ranking v1
// ships (policy/rules/config.json "merge"), a clock that moves only when told, no process and no network.
class World {
public:
    virtual ~World() = default;
    // One hub step (README, "hub steps"), with every session named by its id. `observed` gets what the step reads
    // (open's and bind's {"id"}, prompt's {"accepted"}, observe's session view, last_send, stopped, phase, ledger,
    // sends_count, session_count). False, with `why`, when v2 cannot carry the step out.
    virtual bool step(const JsonValue& step, JsonValue& observed, std::string& why) = 0;
    // The MCP server the AI in `session` talks to, and the caller it binds that session's AI as. Null: none.
    virtual app::broker::McpServer* mcp(std::uint64_t session, app::broker::CallerContext& caller) = 0;
};

class Adapter {
public:
    virtual ~Adapter() = default;
    // kind "format" (input.fn names the function) or "choice": the output object the README gives for it.
    virtual bool pure(const std::string& kind, const JsonValue& input, JsonValue& output, std::string& why) = 0;
    // kind "run": the machine made from `input` ({sources, fresh}), each of `steps` applied in order, and the state
    // after each in `observed` (README, "run steps").
    virtual bool run(const JsonValue& input, const JsonValue& steps, std::vector<JsonValue>& observed,
                     std::string& why) = 0;
    // A new world for one hub or mcp case.
    virtual std::unique_ptr<World> world() = 0;
};

}  // namespace nexus::v1parity::merge

#if defined(NEXUS_V2_MERGE_PARITY_ADAPTER)
// Defined by the port (target nexus_merge_parity_adapter).
std::unique_ptr<nexus::v1parity::merge::Adapter> make_merge_parity_adapter();
#endif
