#include "tests/behaviour/v1-parity/session-name/v2_session_seam.h"

#include "app/broker/mcp_server.h"
#include "app/broker/session_directory.h"

#include <utility>

namespace nexus::v1parity {
namespace {
namespace broker = app::broker;

broker::BrokerConfig seeded_config(const Seed& seed) {
    broker::SessionDirectory directory;
    directory.ais = seed.ais;
    for (const auto& session : seed.sessions) {
        auto& row = directory.sessions.emplace_back();
        row.id = session.id;
        row.ai = session.ai;
        row.name = session.name;
        row.harness_name = session.harness_name;
        row.prompt_name = session.prompt_name;
        row.prompts = session.prompts;
        row.model = session.model;
        row.effort = session.effort;
        row.catalog_json = seed.catalog_json;
    }

    broker::BrokerConfig config;
    config.directory.owner = "owner-x";
    config.enforce_peer_uid = false;
    config.session_directory = [directory = std::move(directory)](
        const broker::CallerContext& caller, const broker::JsonValue& args) mutable {
        return broker::session_directory_action(directory, caller, args);
    };
    return config;
}

class SessionSurface final : public Surface {
public:
    explicit SessionSurface(const Seed& seed) : server_(seeded_config(seed)) {}

    std::string handle_json(const broker::CallerContext& caller, std::string_view request) override {
        return server_.handle_json(caller, request);
    }

private:
    broker::McpServer server_;
};
}  // namespace

std::unique_ptr<Surface> make_surface(const Seed& seed) {
    return std::make_unique<SessionSurface>(seed);
}

}  // namespace nexus::v1parity
