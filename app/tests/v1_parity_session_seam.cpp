// The v1-parity session-name fixture's seam (tests/behaviour/v1-parity/session-name/v2_session_seam.h): v2's McpServer
// with its SessionDirectoryHost over the fixture's seed, as the engine's host gives it. Started from the compat
// reviewer's scratch adapter (amd-2:/srv/v2w/compat-p-session-name/seam/seam.cpp).
//
// What the host owns, and this seam leaves as the engine leaves it today (for Stella): the tab name is the session's
// own name only (v1's fallbacks to the harness's name, the prompt's name and the first prompt are engine work), and the
// model and effort are the session's raw settings (v1's catalog words, "default (high)", are engine work). The cases
// that pin those fail here on purpose until the engine provides them.
#include "tests/behaviour/v1-parity/session-name/v2_session_seam.h"

#include "app/broker/mcp_server.h"
#include "app/broker/session_directory.h"

#include <algorithm>

namespace nexus::v1parity {
namespace {

using namespace nexus::app::broker;

class SeedHost final : public SessionDirectoryHost {
public:
    explicit SeedHost(Seed seed) : seed_(std::move(seed)) {}
    std::vector<SessionListing> open_sessions() const override {
        std::vector<SessionListing> out;
        for (const auto& s : seed_.sessions) out.push_back(SessionListing{s.id, s.ai, s.name, s.model, s.effort});
        return out;
    }
    bool is_nexus_ai(std::string_view name) const override {
        return std::find(seed_.ais.begin(), seed_.ais.end(), name) != seed_.ais.end();
    }
    bool name_session(const std::string& ai, const std::string& session_id, const std::string& name,
                      std::string& why) override {
        for (auto& s : seed_.sessions)
            if (s.ai == ai && std::to_string(s.id) == session_id) {
                s.name = name;
                return true;
            }
        why = "not your open session";
        return false;
    }

private:
    Seed seed_;
};

class PortSurface final : public Surface {
public:
    explicit PortSurface(const Seed& seed) : host_(seed), server_(config(&host_)) {}
    std::string handle_json(const CallerContext& caller, std::string_view request) override {
        return server_.handle_json(caller, request);
    }

private:
    static BrokerConfig config(SessionDirectoryHost* host) {
        BrokerConfig cfg;
        cfg.directory.owner = "owner-x";
        cfg.enforce_peer_uid = false;
        cfg.session_directory = host;
        return cfg;
    }
    SeedHost host_;
    McpServer server_;
};

}  // namespace

std::unique_ptr<Surface> make_surface(const Seed& seed) { return std::make_unique<PortSurface>(seed); }

}  // namespace nexus::v1parity
