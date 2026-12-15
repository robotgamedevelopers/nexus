// The v2 side of the board parity test's seam (board_surface.h): one McpServer (app/broker/mcp_server.h) with every
// AI's calls bound to its own server-minted CallerContext, as the broker binds callers; work directories under
// BrokerDirectory::ai_work_root_base, which is where v2 puts an AI's own work dir (<base>/<ai>).
#include "board_surface.h"

#include <atomic>
#include <filesystem>
#include <map>

#include "app/broker/json.h"
#include "app/broker/mcp_server.h"

namespace nexus::behaviour::board {
namespace {

namespace fs = std::filesystem;
using app::broker::BrokerConfig;
using app::broker::CallerContext;
using app::broker::JsonValue;
using app::broker::McpServer;

class V2Surface final : public Surface {
public:
    V2Surface(const std::string& root, const std::vector<std::string>& ais) : work_base_((fs::path(root) / "work").string()) {
        std::error_code ec;
        for (const std::string& ai : ais) {
            fs::create_directories(fs::path(work_base_) / ai, ec);
            CallerContext c;
            c.ai_name = ai;
            c.owner = "parity-owner";
            c.workspace_org = "robotgamedevelopers";
            c.session_id = "parity-" + ai;
            callers_[ai] = c;
        }
        BrokerConfig cfg;
        cfg.directory.owner = "parity-owner";
        cfg.directory.ai_work_root_base = work_base_;
        cfg.directory.protected_trees = {(fs::path(root) / "state").string()};
        server_ = std::make_unique<McpServer>(std::move(cfg));
    }

    Reply bus_status(const std::string& ai, const std::string& arguments_json) override {
        const std::string rpc = "{\"jsonrpc\":\"2.0\",\"id\":" + std::to_string(next_id_++) +
                                ",\"method\":\"tools/call\",\"params\":{\"name\":\"nexus_bus_status\",\"arguments\":" +
                                arguments_json + "}}";
        return decode(server_->handle_json(caller(ai), rpc));
    }

    std::string tools_list(const std::string& ai) override {
        const std::string rpc = "{\"jsonrpc\":\"2.0\",\"id\":" + std::to_string(next_id_++) + ",\"method\":\"tools/list\"}";
        return server_->handle_json(caller(ai), rpc);
    }

    std::string work_dir(const std::string& ai) const override { return (fs::path(work_base_) / ai).string(); }

private:
    const CallerContext& caller(const std::string& ai) {
        static const CallerContext none;
        const auto it = callers_.find(ai);
        return it == callers_.end() ? none : it->second;
    }

    static Reply decode(const std::string& raw) {
        Reply r;
        r.raw = raw;
        JsonValue doc;
        std::string why;
        if (!app::broker::parse_json(raw, doc, why)) {
            r.text = "(reply is not JSON: " + why + ")";
            return r;
        }
        if (const JsonValue* e = doc.find("error")) {
            e->get_string("message", r.text);
            r.is_error = true;
            return r;
        }
        const JsonValue* res = doc.find("result");
        if (res == nullptr) return r;
        r.rpc_ok = true;
        res->get_bool("isError", r.is_error);
        const JsonValue* content = res->find("content");
        if (content != nullptr && content->is_array() && !content->array_val.empty())
            content->array_val[0].get_string("text", r.text);
        return r;
    }

    std::string work_base_;
    std::map<std::string, CallerContext> callers_;
    std::unique_ptr<McpServer> server_;
    std::atomic<long long> next_id_{1};
};

}  // namespace

std::unique_ptr<Surface> make_v2_surface(const std::string& root, const std::vector<std::string>& ais) {
    return std::make_unique<V2Surface>(root, ais);
}

}  // namespace nexus::behaviour::board
