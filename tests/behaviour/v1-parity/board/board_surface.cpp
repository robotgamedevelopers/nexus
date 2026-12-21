// The parity fixture starts the production engine and supplies synthetic session callers to its MCP broker.
#include "board_surface.h"

#include <atomic>
#include <filesystem>
#include <map>
#include <stdexcept>

#include "app/broker/json.h"
#include "app/engine/engine.h"

namespace nexus::behaviour::board {
namespace {

namespace fs = std::filesystem;
using app::broker::CallerContext;
using app::broker::JsonValue;

class V2Surface final : public Surface {
public:
    V2Surface(const std::string& root, const std::vector<std::string>& ais)
        : work_base_((fs::path(root) / "state" / "work").string()) {
        app::engine::EngineConfig config;
        config.state_dir = (fs::path(root) / "state").string();
        config.day1_bridge_nova_clis = false;
        engine_ = std::make_unique<app::engine::UnifiedServerEngine>(std::move(config));
        if (const auto opened = engine_->open(); !opened.ok())
            throw std::runtime_error("opening board parity engine: " + opened.what);
        for (const std::string& ai : ais) {
            fs::create_directories(fs::path(work_base_) / ai);
            if (const auto added = engine_->bus().add_ai(ai); !added.ok)
                throw std::runtime_error("adding board parity AI " + ai + ": " + added.message);
            CallerContext c;
            c.ai_name = ai;
            c.owner = "parity-owner";
            c.workspace_org = "robotgamedevelopers";
            c.session_id = "parity-" + ai;
            callers_[ai] = c;
        }
    }

    Reply bus_status(const std::string& ai, const std::string& arguments_json) override {
        const std::string rpc = "{\"jsonrpc\":\"2.0\",\"id\":" + std::to_string(next_id_++) +
                                ",\"method\":\"tools/call\",\"params\":{\"name\":\"nexus_bus_status\",\"arguments\":" +
                                arguments_json + "}}";
        return decode(engine_->broker().handle_json(caller(ai), rpc));
    }

    std::string tools_list(const std::string& ai) override {
        const std::string rpc = "{\"jsonrpc\":\"2.0\",\"id\":" + std::to_string(next_id_++) + ",\"method\":\"tools/list\"}";
        return engine_->broker().handle_json(caller(ai), rpc);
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
    std::unique_ptr<app::engine::UnifiedServerEngine> engine_;
    std::atomic<long long> next_id_{1};
};

}  // namespace

std::unique_ptr<Surface> make_v2_surface(const std::string& root, const std::vector<std::string>& ais) {
    return std::make_unique<V2Surface>(root, ais);
}

}  // namespace nexus::behaviour::board
