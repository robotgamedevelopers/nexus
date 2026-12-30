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
// notes.jsonl and prompt.jsonl need friend readings put in and the next turn's prompt read out, which no MCP tool
// does. They go through one replay seam the port provides: the executable NEXUS_V2_NOTICES_REPLAY names, given one
// scenario (a fixture line) on stdin, answers one JSON object {"results":[...]} with one entry per step that carries
// "expect", in order: ready -> [note], to_wake -> [ai], turn_prompt -> string, wake_message -> {sender,
// display_body, body}, conversation_entry -> string, rides_on -> true|false|"kept". Unset, every such case fails
// as missing: v2 has no friend notices today.
//
// Exit 0 only when every case matches. Expected on v2 at e7a726da4 / 2542e007f: FAIL (notify is refused as "action
// must be who, pending, or show"; no notices surface).
#include "app/broker/json.h"
#include "app/broker/mcp_server.h"
#include "../common/v1_check.h"

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <map>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

#if !defined(_WIN32)
#include <sys/wait.h>
#include <unistd.h>
#endif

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

// Each fixture case is a case of its own: <file>/<id>.
void verdict(const std::string& file, const std::string& id, bool ok, const std::string& detail = {}) {
    v1p::Case kase(file + "/" + id);
    if (CHECK_V1(ok, detail)) std::printf("PASS %s/%s\n", file.c_str(), id.c_str());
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
        SETUP(parse_json(line, v, why, true, 16u * 1024u * 1024u), "bad fixture line in " + path + ": " + why);
        out.push_back(std::move(v));
    }
    SETUP(!out.empty(), "no cases in " + path);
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

// The one place a port changes if its notify choice needs a store the server is built with: a restart is a new
// server from the same config.
std::unique_ptr<McpServer> make_server(RefusingRunner& runner) {
    BrokerConfig cfg;
    cfg.process_runner = &runner;
    cfg.directory.nova_bin_dir = "/nonexistent/notices-parity";
    cfg.clock_ms = [] { return std::uint64_t{1'796'000'000'000}; };
    return std::make_unique<McpServer>(std::move(cfg));
}

void run_notify(const std::string& dir) {
    RefusingRunner runner;
    auto server = make_server(runner);
    int rpc_id = 1;
    for (const auto& c : read_jsonl(dir + "/notify.jsonl")) {
        std::string id, op, ai;
        c.get_string("id", id);
        c.get_string("caller", ai);
        if (c.get_string("op", op) && op == "restart_server") {
            server = make_server(runner);
            continue;
        }
        const JsonValue* args = c.find("arguments");
        const JsonValue* expect = c.find("expect");
        const std::string rpc = "{\"jsonrpc\":\"2.0\",\"id\":" + std::to_string(rpc_id++) +
                                ",\"method\":\"tools/call\",\"params\":{\"name\":\"nexus_bus_status\",\"arguments\":" +
                                dump_json(*args) + "}}";
        const std::string reply = server->handle_json(caller_for(ai), rpc);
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
    if (!runner.asked.empty()) verdict("notify", "never-bridged-to-a-host-binary", false,
                                       "asked to run " + runner.asked.front());
    else verdict("notify", "never-bridged-to-a-host-binary", true);
}

// One scenario through the port's replay seam: its {"results":[...]}, or why not.
bool replay(const std::string& cmd, const JsonValue& scenario, std::vector<JsonValue>& results, std::string& why) {
#if defined(_WIN32)
    (void)cmd; (void)scenario; (void)results;
    why = "replay seam not supported on Windows";
    return false;
#else
    char dir[] = "/tmp/notices-parity-XXXXXX";
    if (::mkdtemp(dir) == nullptr) { why = "mkdtemp failed"; return false; }
    const std::string in = std::string(dir) + "/in.json", out = std::string(dir) + "/out.json";
    { std::ofstream f(in); f << dump_json(scenario) << "\n"; }
    const std::string sh = "'" + cmd + "' < '" + in + "' > '" + out + "'";
    const int status = std::system(sh.c_str());
    std::ifstream f(out);
    std::stringstream body;
    body << f.rdbuf();
    std::remove(in.c_str());
    std::remove(out.c_str());
    ::rmdir(dir);
    if (status != 0) { why = "replay exited with status " + std::to_string(status); return false; }
    JsonValue doc;
    if (!parse_json(body.str(), doc, why, true, 16u * 1024u * 1024u)) return false;
    const JsonValue* r = doc.find("results");
    if (r == nullptr || !r->is_array()) { why = "no results array"; return false; }
    results = r->array_val;
    return true;
#endif
}

void run_replayed(const std::string& dir, const std::string& file) {
    const char* seam = std::getenv("NEXUS_V2_NOTICES_REPLAY");
    for (const auto& c : read_jsonl(dir + "/" + file + ".jsonl")) {
        std::string id;
        c.get_string("id", id);
        if (seam == nullptr || *seam == '\0') {
            verdict(file, id, false, "missing: v2 has no friend-notices surface (NEXUS_V2_NOTICES_REPLAY unset)");
            continue;
        }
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
        if (!replay(seam, c, got, why)) {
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
    v1p::card("v1_parity_notices");
    // The broker built here has no bus, so notify is not answered (row 1.6).
    v1p::expected_fail({
        {"notify/show-default", "the broker built here has no bus, so notify is not answered"},
        {"notify/off-three-said-in-kind-order", "the broker built here has no bus, so notify is not answered"},
        {"notify/show-after-off", "the broker built here has no bus, so notify is not answered"},
        {"notify/on-two", "the broker built here has no bus, so notify is not answered"},
        {"notify/off-already-off-no-change", "the broker built here has no bus, so notify is not answered"},
        {"notify/on-already-on-no-change", "the broker built here has no bus, so notify is not answered"},
        {"notify/unknown-kind-refused-with-list", "the broker built here has no bus, so notify is not answered"},
        {"notify/removed-kind-human-refused", "the broker built here has no bus, so notify is not answered"},
        {"notify/one-unknown-refuses-whole-list", "the broker built here has no bus, so notify is not answered"},
        {"notify/show-unchanged-after-refusals", "the broker built here has no bus, so notify is not answered"},
        {"notify/off-every-kind", "the broker built here has no bus, so notify is not answered"},
        {"notify/on-one-from-none", "the broker built here has no bus, so notify is not answered"},
        {"notify/on-every-kind", "the broker built here has no bus, so notify is not answered"},
        {"notify/off-wake-from-others-is-a-setting", "the broker built here has no bus, so notify is not answered"},
        {"notify/on-and-off-together-refused", "the broker built here has no bus, so notify is not answered"},
        {"notify/on-with-other-action-refused", "the broker built here has no bus, so notify is not answered"},
        {"notify/show-unchanged-after-driver-refusals", "the broker built here has no bus, so notify is not answered"},
        {"notify/show-after-restart", "the broker built here has no bus, so notify is not answered"},
        {"notify/other-ai-unaffected", "the broker built here has no bus, so notify is not answered"},
    });
#if defined(NEXUS_V1_PARITY_NOTICES_DIR)
    std::string dir = NEXUS_V1_PARITY_NOTICES_DIR;
#else
    std::string dir;
#endif
    if (argc > 1) dir = argv[1];
    SETUP(!dir.empty(), "usage: notices_parity_test <tests/fixtures/v1-parity/notices>");
    run_notify(dir);
    run_replayed(dir, "notes");
    run_replayed(dir, "prompt");
    return v1p::finish();
}
