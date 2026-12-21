#include "app/broker/batch_grok_tool.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

namespace broker = nexus::app::broker;
namespace drivers = nexus::app::drivers;
namespace batch = drivers::grok_batch;

#define CHECK(expr) do { if (!(expr)) { std::fprintf(stderr, "line %d: %s\n", __LINE__, #expr); std::exit(1); } } while (false)

std::vector<std::string> fake_worker(std::string_view line) {
    drivers::JsonValue request;
    CHECK(drivers::parse_json(line, request).is_ok());
    const auto method = request.get_str("method");
    const auto* id = request.get("id");
    if (method == "session/cancel") return {};
    CHECK(id);
    const std::string prefix = R"({"jsonrpc":"2.0","id":)" + id->dump() + R"(,"result":)";
    if (method == "initialize") return {prefix + "{}}"};
    if (method == "session/new") return {prefix + R"({"sessionId":"mock-worker"}})"};
    CHECK(method == "session/prompt");
    return {
        R"({"jsonrpc":"2.0","method":"session/update","params":{"sessionId":"mock-worker","update":{"sessionUpdate":"agent_message_chunk","content":{"type":"text","text":"worker answer"}}}})",
        prefix + R"({"stopReason":"end_turn"}})",
    };
}

std::string call(broker::McpServer& server, const broker::CallerContext& caller, int id, std::string args,
                 broker::McpServer::Reply reply = {}) {
    return server.handle_json(caller, R"({"jsonrpc":"2.0","id":)" + std::to_string(id) +
        R"(,"method":"tools/call","params":{"name":"nexus_child_batch","arguments":)" + args + "}}", std::move(reply));
}

std::string result_text(const std::string& json, int expected_id, bool expected_error = false) {
    broker::JsonValue response;
    std::string why;
    CHECK(broker::parse_json(json, response, why));
    std::int64_t id = 0;
    CHECK(response.get_int("id", id) && id == expected_id);
    const auto* result = response.find("result");
    bool error = !expected_error;
    CHECK(result && result->get_bool("isError", error) && error == expected_error);
    const auto* content = result->find("content");
    CHECK(content && content->is_array() && content->array_val.size() == 1);
    std::string text;
    CHECK(content->array_val.front().get_string("text", text));
    return text;
}

}  // namespace

int main() {
    drivers::MockProcessHost processes(fake_worker);
    batch::ProcessGrokWorkerHost workers(processes, {}, "/mock-room", std::nullopt, {});
    double now = 1;
    batch::GrokBatchRunner runner(1, &workers, [&now] { return now; });
    workers.bind(&runner);

    const broker::CallerContext parent{"rowan", "glenn", "robotgamedevelopers", false, "parent", false, {}, {}, "acct"};
    bool live = true;
    broker::BrokerConfig config;
    broker::BatchToolHost::install(config, [&](const broker::CallerContext& caller) -> batch::GrokBatchRunner* {
        return live && caller.session_id == parent.session_id && caller.ai_name == parent.ai_name &&
               caller.bound_account() == parent.bound_account() && caller.owner == parent.owner ? &runner : nullptr;
    });
    broker::McpServer server(std::move(config));
    constexpr auto list = R"({"jsonrpc":"2.0","id":1,"method":"tools/list"})";
    broker::JsonValue listing;
    std::string why;
    CHECK(broker::parse_json(server.handle_json(parent, list), listing, why));
    const auto* result = listing.find("result");
    const auto* tools = result ? result->find("tools") : nullptr;
    CHECK(tools && tools->is_array());
    bool listed = false;
    for (const auto& tool : tools->array_val) {
        std::string name;
        if (!tool.get_string("name", name) || name != "nexus_child_batch") continue;
        const auto* schema = tool.find("inputSchema");
        const auto* properties = schema ? schema->find("properties") : nullptr;
        const auto* tasks = properties ? properties->find("tasks") : nullptr;
        CHECK(tasks && tasks->find("items") && !tasks->find("maxItems"));
        listed = true;
    }
    CHECK(listed);
    auto child = parent;
    child.is_child = true;
    auto other = parent;
    other.account = "other-acct";
    const std::string submit = R"({"action":"submit","tasks":[{"id":"first","prompt":"solve"},{"id":"second","prompt":"solve"}]})";
    CHECK(call(server, child, 2, submit).find("unknown tool: nexus_child_batch") != std::string::npos);
    CHECK(call(server, other, 3, submit).find("unknown tool: nexus_child_batch") != std::string::npos);
    CHECK(processes.spawned_specs().empty());

    CHECK(result_text(call(server, parent, 4, submit), 4).find("2 accepted") != std::string::npos);
    CHECK(result_text(call(server, parent, 5, R"({"action":"status","task_id":"second"})"), 5)
              .find("second [queued]") != std::string::npos);
    CHECK(processes.spawned_specs().size() == 1);

    std::vector<std::string> finished;
    std::vector<std::string> timed_out;
    CHECK(call(server, parent, 6, R"({"action":"wait","task_id":"first"})",
               [&](std::string reply) { finished.push_back(std::move(reply)); }).empty());
    CHECK(call(server, parent, 7, R"({"action":"wait","task_id":"first","timeoutSeconds":1})",
               [&](std::string reply) { timed_out.push_back(std::move(reply)); }).empty());
    CHECK(finished.empty() && timed_out.empty());
    now += 2;
    runner.poll();
    CHECK(timed_out.size() == 1 && finished.empty());
    CHECK(result_text(timed_out.front(), 7).find("first [working]") != std::string::npos);
    CHECK(workers.live() == 1);

    for (int tick = 0; tick < 4 && finished.empty(); ++tick) workers.pump();
    CHECK(finished.size() == 1 && timed_out.size() == 1);
    CHECK(result_text(finished.front(), 6).find("worker answer") != std::string::npos);
    CHECK(result_text(call(server, parent, 8, R"({"action":"results","task_id":"first"})"), 8).find("worker answer") != std::string::npos);
    CHECK(processes.spawned_specs().size() == 2 && workers.live() == 1);
    CHECK(result_text(call(server, parent, 9, R"({"action":"cancel","task_id":"second"})"), 9).find("1 running stopped") != std::string::npos);
    CHECK(workers.live() == 0);

    std::string immediate;
    CHECK(call(server, parent, 10, R"({"action":"wait","task_id":"second"})",
               [&](std::string reply) { immediate = std::move(reply); }).empty());
    CHECK(result_text(immediate, 10).find("cancelled by parent") != std::string::npos);
    CHECK(!result_text(call(server, parent, 11, R"({"action":"submit","tasks":[]})"), 11, true).empty());

    // Submission size and worker concurrency are independent. Exercise the MCP path as well as
    // the direct runner test, keeping one worker live and all other jobs queued.
    std::string many = R"({"action":"submit","tasks":[)";
    for (int i = 0; i < 1500; ++i) {
        if (i) many += ',';
        many += R"({"prompt":"solve"})";
    }
    many += "]}";
    CHECK(result_text(call(server, parent, 13, many), 13).find("1500 accepted, 0 refused") != std::string::npos);
    CHECK(workers.live() == 1 && runner.state().counts().queued == 1499);
    CHECK(result_text(call(server, parent, 14, R"({"action":"cancel"})"), 14).find("1 running stopped") != std::string::npos);
    CHECK(workers.live() == 0 && runner.state().counts().queued == 0);

    live = false;
    CHECK(call(server, parent, 12, R"({"action":"status"})").find("unknown tool: nexus_child_batch") != std::string::npos);
}
