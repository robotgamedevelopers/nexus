// v1-parity acceptance test, card "notices": nexus_bus_status notify (show kinds, on/off per kind) and the friend
// notices ("Your friends since your last turn:") delivered with the next turn. Expected outputs are v1's (main
// 01058c7a), in tests/fixtures/v1-parity/notices/ (see its README for the source of every case).
//
//   notices_parity_test <fixture dir>          (or built with NEXUS_V1_PARITY_NOTICES_DIR)
//
// notify.jsonl is driven through v2's MCP surface: McpServer::handle_json, tools/call nexus_bus_status, bound to a
// server-made caller, exactly as an AI's harness calls it. No process is spawned (the runner below refuses), no
// socket, no clock read.
//
// Replay friend readings and prompt delivery in process, comparing each observed result in fixture order.
#include "app/broker/json.h"
#include "app/broker/mcp_server.h"
#include "app/broker/bus_duty_host.h"
#include "notices_replay.h"
#include "prompt_replay.h"

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

namespace {

using nexus::app::broker::BrokerConfig;
using nexus::app::broker::CallerContext;
using nexus::app::broker::CommandOutput;
using nexus::app::broker::CommandSpec;
using nexus::app::broker::JsonKind;
using nexus::app::broker::JsonValue;
using nexus::app::broker::McpServer;
using nexus::app::broker::ProcessRunner;
using nexus::app::broker::dump_json;
using nexus::app::broker::parse_json;

int passed = 0, failed = 0;

void verdict(const std::string& file, const std::string& id, bool ok, const std::string& detail = {}) {
    (ok ? passed : failed)++;
    std::printf("%s %s/%s%s%s\n", ok ? "PASS" : "FAIL", file.c_str(), id.c_str(), detail.empty() ? "" : ": ",
                detail.c_str());
}

// Never runs anything: a notify must be answered by nexus itself, never by a bridged host binary.
class RefusingRunner final : public ProcessRunner {
public:
    std::vector<std::string> asked;
    CommandOutput run(const CommandSpec& spec, int, std::string_view) override {
        asked.push_back(spec.program);
        CommandOutput out;
        out.exit_code = 127;
        out.spawn_error = "notices_parity_test: no process runs here";
        return out;
    }
};

std::vector<JsonValue> read_jsonl(const std::string& path) {
    std::vector<JsonValue> out;
    std::ifstream in(path);
    std::string line;
    while (std::getline(in, line)) {
        if (line.empty()) continue;
        JsonValue v;
        std::string why;
        if (!parse_json(line, v, why, true, 16u * 1024u * 1024u)) {
            std::fprintf(stderr, "bad fixture line in %s: %s\n", path.c_str(), why.c_str());
            std::exit(2);
        }
        out.push_back(std::move(v));
    }
    if (out.empty()) {
        std::fprintf(stderr, "no cases in %s\n", path.c_str());
        std::exit(2);
    }
    return out;
}

bool same(const JsonValue& a, const JsonValue& b) {
    if (a.is_number() && b.is_number()) return a.as_double() == b.as_double();
    if (a.kind != b.kind) return false;
    switch (a.kind) {
    case JsonKind::null_v: return true;
    case JsonKind::bool_v: return a.bool_val == b.bool_val;
    case JsonKind::string_v: return a.string_val == b.string_val;
    case JsonKind::array_v:
        if (a.array_val.size() != b.array_val.size()) return false;
        for (std::size_t i = 0; i < a.array_val.size(); ++i)
            if (!same(a.array_val[i], b.array_val[i])) return false;
        return true;
    case JsonKind::object_v:
        if (a.object_val.size() != b.object_val.size()) return false;
        for (const auto& [k, v] : a.object_val) {
            const JsonValue* o = b.find(k);
            if (o == nullptr || !same(v, *o)) return false;
        }
        return true;
    default: return false;
    }
}

CallerContext caller_for(const std::string& ai) {
    CallerContext c;
    c.ai_name = ai;
    c.owner = "tester";
    c.workspace_org = "example-org";
    c.session_id = "s-" + ai;
    return c;
}

namespace bus = nexus::app::bus;

// Only the store survives restart_server. Rebuild the bus, host, and MCP server together.
struct NotifyServer {
    bus::ManualClock clock;
    bus::BuiltinSecretScanner scanner;
    bus::NullWakeSink sink;
    bus::BusEngine engine;
    nexus::app::broker::BusDutyHost host;
    McpServer server;

    NotifyServer(bus::MemoryStoreBackend& store, RefusingRunner& runner)
        : engine(store, clock, scanner, sink), host(engine, clock), server(config(runner)) {}

    BrokerConfig config(RefusingRunner& runner) {
        BrokerConfig cfg;
        cfg.process_runner = &runner;
        cfg.directory.owner = "tester";
        cfg.directory.enable_host_nova_bridge = false;
        cfg.peer_bus_host = &host;
        cfg.duty_host = &host;
        cfg.clock_ms = [this] { return clock.now_ms(); };
        return cfg;
    }
};

void run_notify(const std::string& dir) {
    RefusingRunner runner;
    bus::MemoryStoreBackend store;
    auto server = std::make_unique<NotifyServer>(store, runner);
    if (!server->engine.init_home("0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a4").ok ||
        !server->engine.add_ai("bo").ok || !server->engine.add_ai("cy").ok) {
        verdict("notify", "setup", false, "could not initialize bus");
        return;
    }
    int rpc_id = 1;
    for (const auto& c : read_jsonl(dir + "/notify.jsonl")) {
        std::string id, op, ai;
        c.get_string("id", id);
        c.get_string("caller", ai);
        if (c.get_string("op", op) && op == "restart_server") {
            server.reset();
            server = std::make_unique<NotifyServer>(store, runner);
            continue;
        }
        const JsonValue* args = c.find("arguments");
        const JsonValue* expect = c.find("expect");
        const std::string rpc = "{\"jsonrpc\":\"2.0\",\"id\":" + std::to_string(rpc_id++) +
                                ",\"method\":\"tools/call\",\"params\":{\"name\":\"nexus_bus_status\",\"arguments\":" +
                                dump_json(*args) + "}}";
        const std::string reply = server->server.handle_json(caller_for(ai), rpc);
        JsonValue doc;
        std::string why;
        const JsonValue* result = parse_json(reply, doc, why) ? doc.find("result") : nullptr;
        bool is_error = true;
        std::string text;
        if (result != nullptr) {
            result->get_bool("isError", is_error);
            const JsonValue* content = result->find("content");
            if (content != nullptr && content->is_array() && !content->array_val.empty())
                content->array_val[0].get_string("text", text);
        } else {
            // A JSON-RPC error (schema refusal before the tool): an error, its message the text.
            const JsonValue* err = doc.find("error");
            if (err != nullptr) err->get_string("message", text);
        }
        bool want_error = false;
        expect->get_bool("is_error", want_error);
        const JsonValue* want_text = expect->find("text");
        bool ok = is_error == want_error;
        if (want_text != nullptr && want_text->is_string()) ok = ok && text == want_text->string_val;
        std::string detail;
        if (!ok) {
            detail = "got isError=" + std::string(is_error ? "true" : "false") + " text=" + dump_json(JsonValue::make_string(text));
            if (want_text != nullptr && want_text->is_string())
                detail += " want isError=" + std::string(want_error ? "true" : "false") + " text=" + dump_json(*want_text);
        }
        verdict("notify", id, ok, detail);
    }
    // Verify that status is attached to the caller, then read the public line from a different AI.
    const auto check = [&](const char* id, const char* caller, const char* arguments, bool error, const char* match) {
        const auto rpc = "{\"jsonrpc\":\"2.0\",\"id\":" + std::to_string(rpc_id++) +
                         ",\"method\":\"tools/call\",\"params\":{\"name\":\"nexus_bus_status\",\"arguments\":" +
                         arguments + "}}";
        const auto reply = server->server.handle_json(caller_for(caller), rpc);
        JsonValue doc;
        std::string why, text;
        bool failed_call = false;
        const auto* result = parse_json(reply, doc, why) ? doc.find("result") : nullptr;
        const auto* content = result ? result->find("content") : nullptr;
        const bool ok = content && content->is_array() && !content->array_val.empty() &&
                        content->array_val.front().get_string("text", text) &&
                        result->get_bool("isError", failed_call) && failed_call == error &&
                        text.find(match) != std::string::npos;
        verdict("status", id, ok, ok ? "" : reply);
    };
    check("one-line", "bo", R"({"action":"status","text":"Fixing\tthe CI"})", false, "Fixing the CI.");
    check("preserve-text", "bo", R"({"action":"status","taking":"busy"})", false, "Fixing the CI; busy for new work.");
    check("reject-mixed", "bo", R"({"action":"status","taking":"clear","on":"goal"})", true, "notify");
    check("named-who", "cy", R"({"action":"who","name":"bo"})", false, "bo\tsays\tFixing the CI\tbusy for new work");
    check("clear", "bo", R"({"action":"status","taking":"clear"})", false, "nothing said.");
    if (!runner.asked.empty()) verdict("notify", "never-bridged-to-a-host-binary", false,
                                       "asked to run " + runner.asked.front());
    else verdict("notify", "never-bridged-to-a-host-binary", true);
}

using Replay = bool (*)(const JsonValue&, std::vector<JsonValue>&, std::string&);

void run_replayed(const std::string& dir, const std::string& file, Replay replay) {
    for (const auto& c : read_jsonl(dir + "/" + file + ".jsonl")) {
        std::string id;
        c.get_string("id", id);
        // The expectations, in step order (notes.jsonl), or the case's own (prompt.jsonl).
        std::vector<const JsonValue*> wants;
        if (const JsonValue* steps = c.find("steps"); steps != nullptr) {
            for (const auto& s : steps->array_val)
                if (const JsonValue* e = s.find("expect"); e != nullptr) wants.push_back(e);
        } else if (const JsonValue* e = c.find("expect"); e != nullptr) {
            wants.push_back(e);
        }
        std::vector<JsonValue> got;
        std::string why;
        if (!replay(c, got, why)) {
            verdict(file, id, false, why);
            continue;
        }
        if (got.size() != wants.size()) {
            verdict(file, id, false, "got " + std::to_string(got.size()) + " results, want " + std::to_string(wants.size()));
            continue;
        }
        std::string detail;
        for (std::size_t i = 0; i < wants.size() && detail.empty(); ++i)
            if (!same(*wants[i], got[i]))
                detail = "result " + std::to_string(i) + ": got " + dump_json(got[i]) + " want " + dump_json(*wants[i]);
        verdict(file, id, detail.empty(), detail);
    }
}

} // namespace

int main(int argc, char** argv) {
#if defined(NEXUS_V1_PARITY_NOTICES_DIR)
    std::string dir = NEXUS_V1_PARITY_NOTICES_DIR;
#else
    std::string dir;
#endif
    if (argc > 1) dir = argv[1];
    if (dir.empty()) {
        std::fprintf(stderr, "usage: notices_parity_test <tests/fixtures/v1-parity/notices>\n");
        return 2;
    }
    run_notify(dir);
    run_replayed(dir, "notes", replay_notes);
    run_replayed(dir, "prompt", replay_prompt);
    std::printf("notices v1 parity: %d passed, %d failed\n", passed, failed);
    return failed == 0 ? 0 : 1;
}
