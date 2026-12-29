// Drive the real broker, runner and ledger. Only the clock, worker processes and orphan sweep are controlled.
#include "tests/behaviour/v1-parity/child-batch/binding.h"

#include "app/broker/batch_grok_tool.h"
#include "app/drivers/adapters.h"

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace nexus::v1parity::child_batch {
namespace {

namespace broker = nexus::app::broker;
namespace drivers = nexus::app::drivers;
namespace batch = drivers::grok_batch;

struct Workers final : batch::GrokWorkerHost {
    std::vector<std::string> started;
    std::set<std::string> live;

    void start(const batch::BatchTask& task) override {
        started.push_back(task.id);
        live.insert(task.id);
    }
    void terminate(const std::string& id) override { live.erase(id); }
};

std::string parse_command(const std::string& json, std::optional<batch::McpCommand>& mcp) {
    drivers::JsonValue value;
    if (!drivers::parse_json(json, value).is_ok()) return "invalid MCP command JSON";
    if (value.is_null()) return {};
    const auto command = value.get_str("command");
    const auto* args = value.get("args");
    if (!command || !args || !args->as_array()) return "missing MCP command or args";
    mcp.emplace();
    mcp->command = *command;
    for (const auto& arg : *args->as_array()) {
        if (!arg.as_string()) return "invalid MCP argument";
        mcp->args.push_back(*arg.as_string());
    }
    return {};
}

std::string read_session_new(const std::string& line, std::string& params_json) {
    drivers::JsonValue doc;
    if (!drivers::parse_json(line, doc).is_ok()) return "v2's session/new is not JSON";
    if (doc.get_str("method") != "session/new") return "v2 did not send session/new";
    const auto* params = doc.get("params");
    if (!params || !params->is_object()) return "v2's session/new has no params object";
    params_json = params->dump();
    return {};
}

class V2Binding final : public Binding {
public:
    std::string open(const Rig& rig) override {
        rig_ = rig;
        now_ = rig.clock_start;
        start_server();
        return {};
    }

    std::string mcp(const std::string& request, std::string& response) override {
        if (!server_) return "open() was not called";
        if (runner_) caller_.health.capacity = runner_->state().health_line();
        // The fixture waits on terminal tasks. Their answers arrive through the reply callback before return.
        auto reply = std::make_shared<std::string>();
        response = server_->handle_json(caller_, request, [reply](std::string s) { *reply = std::move(s); });
        if (response.empty()) response = std::move(*reply);
        if (response.empty()) return "MCP request still pending";
        return {};
    }

    std::string started(std::vector<std::string>& ids) override {
        ids = workers_.started;
        return {};
    }
    std::string finish(const std::string& task, const std::string& result) override {
        if (!workers_.live.erase(task)) return "worker is not running: " + task;
        runner_->worker_finished(task, result);
        return {};
    }
    std::string fail(const std::string& task, const std::string& error) override {
        if (!workers_.live.erase(task)) return "worker is not running: " + task;
        runner_->worker_failed(task, error);
        return {};
    }
    std::string tool_call(const std::string& task, const std::string& title) override {
        if (!workers_.live.count(task)) return "worker is not running: " + task;
        batch::GrokWorkerSession session(rig_.home, std::nullopt, {}, {}, {}, {});
        std::vector<std::string> lines;
        const auto event = session.feed(
            R"({"jsonrpc":"2.0","method":"session/update","params":{"update":{"sessionUpdate":"tool_call","title":)" +
            drivers::JsonValue(title).dump() + "}}}", lines);
        if (event.kind != batch::GrokWorkerSession::Event::Kind::Waiting) return "worker ignored tool call";
        runner_->worker_waiting(task, event.text);
        return {};
    }
    std::string advance(double seconds) override {
        now_ += seconds;
        runner_->poll();
        return {};
    }

    std::string restart(bool& swept_old_workers) override {
        // No graceful stop. Leave the disk record and old processes in place for attach_ledger.
        start_server();
        swept_old_workers = swept_;
        return {};
    }
    std::string spoil(const std::string& how) override {
        namespace fs = std::filesystem;
        const auto path = fs::path(rig_.home) / batch::kLedgerDir / (rig_.conversation + ".json");
        if (how == "mode-0644") {
            std::error_code ec;
            fs::permissions(path, fs::perms::owner_read | fs::perms::owner_write |
                                  fs::perms::group_read | fs::perms::others_read, ec);
            if (ec) return ec.message();
        } else if (how == "not-json") {
            std::ofstream file(path, std::ios::trunc);
            file << "invalid JSON";
            file.close();
            if (!file) return "cannot spoil saved ledger";
        } else {
            return "unknown ledger fault: " + how;
        }
        return {};
    }

    std::string parent_session_new(const std::string& cwd, const std::string& mcp_json,
                                   std::string& params_json) override {
        std::optional<batch::McpCommand> mcp;
        if (auto why = parse_command(mcp_json, mcp); !why.empty()) return why;
        const drivers::HarnessAdapter adapter(drivers::Harness::Grok);
        return read_session_new(adapter.encode_session_open(2, cwd, "", mcp.has_value(), {}, {},
                                                            mcp ? &*mcp : nullptr), params_json);
    }

    std::string child_session_new(const std::string& cwd, const std::string& mcp_json,
                                  std::string& params_json) override {
        std::optional<batch::McpCommand> mcp;
        if (auto why = parse_command(mcp_json, mcp); !why.empty()) return why;
        batch::GrokWorkerSession worker(cwd, std::move(mcp), {}, {}, {}, {});
        worker.begin();
        std::vector<std::string> lines;
        worker.feed(R"({"jsonrpc":"2.0","id":1,"result":{"protocolVersion":1}})", lines);
        if (lines.size() != 1) return "expected one worker request after initialize";
        return read_session_new(lines.front(), params_json);
    }

private:
    void start_server() {
        runner_.reset();
        server_.reset();
        workers_.started.clear();
        swept_ = false;
        broker::BrokerConfig cfg;
        cfg.directory.owner = "fixture-owner";
        cfg.directory.enable_host_nova_bridge = false;
        cfg.clock_ms = [this]() { return static_cast<std::uint64_t>(now_ * 1000.0); };
        caller_ = broker::CallerContext{};
        caller_.ai_name = "fixture-ai";
        caller_.owner = "fixture-owner";
        caller_.workspace_org = "robotgamedevelopers";
        caller_.session_id = rig_.conversation;
        if (rig_.harness == "grok") {
            runner_ = std::make_unique<batch::GrokBatchRunner>(
                rig_.ceiling, &workers_, [this] { return now_; },
                [this](const std::string&) {
                    swept_ = true;
                    const int count = static_cast<int>(workers_.live.size());
                    workers_.live.clear();
                    return count;
                });
            runner_->attach_ledger(rig_.home, rig_.conversation);
        }
        broker::BatchToolHost::install(cfg, [this](const broker::CallerContext& caller) {
            return caller.ai_name == caller_.ai_name && caller.session_id == caller_.session_id
                       ? runner_.get() : nullptr;
        });
        server_ = std::make_unique<broker::McpServer>(std::move(cfg));
    }

    Rig rig_;
    double now_ = 0;
    bool swept_ = false;
    Workers workers_;
    broker::CallerContext caller_;
    std::unique_ptr<broker::McpServer> server_;
    std::unique_ptr<batch::GrokBatchRunner> runner_;
};

}  // namespace

std::unique_ptr<Binding> make_v2_binding() { return std::make_unique<V2Binding>(); }

}  // namespace nexus::v1parity::child_batch
