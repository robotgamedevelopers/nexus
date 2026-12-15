// v1-parity behaviour test, card child-batch: today's v2 binding (binding.h says what each step is).
//
// Real today: the MCP surface (app/broker McpServer::handle_json, one AI bound as its caller, the broker's clock the
// rig's) and Grok's session/new (app/drivers HarnessAdapter::encode_session_open). Missing today, and said so: a
// nexus_child_batch worker seam (finish, fail, tool_call, started), a driver restart over the batch's saved state, and
// a child worker's session/new. The port fills these in here.
#include "tests/behaviour/v1-parity/child-batch/binding.h"

#include "app/broker/json.h"
#include "app/broker/mcp_server.h"
#include "app/drivers/adapters.h"

#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace nexus::v1parity::child_batch {
namespace {

namespace broker = nexus::app::broker;
namespace drivers = nexus::app::drivers;

const char* const kNoWorkerSeam =
    "missing: v2 has no Grok child-batch worker (no nexus_child_batch in app/broker/mcp_server.cpp, no child "
    "worker in app/drivers) to start, finish, fail or report a tool call";
const char* const kNoRestart =
    "missing: v2 keeps no Grok child-batch state for a restarted driver to restore";
const char* const kNoChildSession =
    "missing: v2 starts no Grok child worker, so sends no child session/new";

class V2Binding final : public Binding {
public:
    std::string open(const Rig& rig) override {
        rig_ = rig;
        now_ms_ = static_cast<std::uint64_t>(rig.clock_start * 1000.0);
        start_server();
        return {};
    }

    std::string mcp(const std::string& request, std::string& response) override {
        if (!server_) return "missing: open() was not called";
        response = server_->handle_json(caller_, request);
        return {};
    }

    std::string started(std::vector<std::string>& ids) override {
        ids.clear();
        return kNoWorkerSeam;
    }
    std::string finish(const std::string&, const std::string&) override { return kNoWorkerSeam; }
    std::string fail(const std::string&, const std::string&) override { return kNoWorkerSeam; }
    std::string tool_call(const std::string&, const std::string&) override { return kNoWorkerSeam; }

    std::string advance(double seconds) override {
        now_ms_ += static_cast<std::uint64_t>(seconds * 1000.0);
        return {};
    }

    std::string restart(bool& swept_old_workers) override {
        swept_old_workers = false;
        return kNoRestart;
    }
    std::string spoil(const std::string&) override { return kNoRestart; }

    std::string parent_session_new(const std::string& cwd, const std::string& mcp_json,
                                   std::string& params_json) override {
        // v2's encode_session_open takes no command for the project tools, only whether to include them.
        const bool include_mcp = mcp_json != "null";
        const drivers::HarnessAdapter adapter(drivers::Harness::Grok);
        const std::string line = adapter.encode_session_open(2, cwd, "", include_mcp);
        broker::JsonValue doc;
        std::string why;
        if (!broker::parse_json(line, doc, why)) return "v2's session/new is not JSON: " + why;
        std::string method;
        if (!doc.get_string("method", method) || method != "session/new")
            return "v2 sent " + method + ", not session/new";
        const broker::JsonValue* params = doc.find("params");
        if (params == nullptr || !params->is_object()) return "v2's session/new has no params object";
        params_json = broker::dump_json(*params);
        return {};
    }

    std::string child_session_new(const std::string&, const std::string&, std::string& params_json) override {
        params_json.clear();
        return kNoChildSession;
    }

private:
    void start_server() {
        broker::BrokerConfig cfg;
        cfg.directory.owner = "fixture-owner";
        cfg.directory.enable_host_nova_bridge = false;
        cfg.clock_ms = [this]() { return now_ms_; };
        server_ = std::make_unique<broker::McpServer>(std::move(cfg));
        caller_ = broker::CallerContext{};
        caller_.ai_name = "fixture-ai";
        caller_.owner = "fixture-owner";
        caller_.workspace_org = "robotgamedevelopers";
        caller_.session_id = rig_.conversation;
    }

    Rig rig_;
    std::uint64_t now_ms_ = 0;
    std::unique_ptr<broker::McpServer> server_;
    broker::CallerContext caller_;
};

}  // namespace

std::unique_ptr<Binding> make_v2_binding() { return std::make_unique<V2Binding>(); }

}  // namespace nexus::v1parity::child_batch
