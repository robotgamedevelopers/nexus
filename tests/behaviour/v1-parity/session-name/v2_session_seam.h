// v1 parity, card session-name: the one seam the behaviour test needs from v2. v1's nexus_bus_status answers `name` and
// `show sessions` from the server's own live sessions (src/sync/hub.cpp:967-1010 at main 01058c7a); the test seeds
// those sessions from tests/fixtures/v1-parity/session-name/cases.json and drives v2's MCP surface for them.
//
// v2 today has no session directory behind its MCP broker, so the default surface (session_name_parity_test.cpp) is
// v2's McpServer as built, holding nothing: every stateful case fails, as it should until the port lands. The port
// provides a CMake target `nexus_v1_parity_session_seam` (defined before tests/behaviour is added) whose source
// defines make_surface() over its real session state; the test then links it instead of the default.
#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "app/broker/traits.h"

namespace nexus::v1parity {

// One live tab session as v1's SessionInfo holds it: `name` (/name or the AI's `name` action, kept lowercase),
// `harness_name`, `prompt_name`, then `prompts` (the person's prompts, oldest first) give its tab name
// (src/sync/tab_sessions.cpp:86-103); `model` and `effort` are its own settings, empty for the harness default.
struct SeedSession {
    std::uint64_t id = 0;
    std::string ai, name, harness_name, prompt_name;
    std::vector<std::string> prompts;
    std::string model, effort;
};

// `ais`: the nexus AIs (v1's accounts registry); a session owned by any other name is never listed.
// `catalog_json`: the harness's model catalog (v1 Responder::catalog: default, order, resolved, values,
// default_efforts), empty for none; it applies to every seeded session.
struct Seed {
    std::vector<std::string> ais;
    std::string catalog_json;
    std::vector<SeedSession> sessions;
};

// The v2 MCP surface under test: one JSON-RPC 2.0 request, bound to `caller`, answered as v2 answers it.
// caller.ai_name is the calling session's AI and caller.session_id its seeded id in decimal.
class Surface {
public:
    virtual ~Surface() = default;
    virtual std::string handle_json(const app::broker::CallerContext& caller, std::string_view request) = 0;
};

std::unique_ptr<Surface> make_surface(const Seed& seed);

}  // namespace nexus::v1parity
