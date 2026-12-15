// v1-parity acceptance test, card v2w-fix-health: nexus_health and nexus_version, driven through v2's MCP surface
// (app/broker McpServer::handle_json: tools/list and tools/call, as an AI's harness calls them), compared word for
// word with v1's answers in tests/fixtures/v1-parity/health/ (README.md there says where each case comes from).
//
// It is expected to fail on v2 until the port lands: v2's nexus_health says "Sub-agents: N active of L limit." and
// drops v1's holders, Muse slots and the native-bus advice; v2's nexus_version says "nexus core ..." where v1 says the
// server build, the connected clients and the installed Nexus.app. Each failing case is printed with both texts.
//
// The one place that knows v2's inputs is the ADAPTER block below: it puts a fixture case's inputs (what the driver and
// server know) into the server-minted CallerContext. When the port gives the broker more to read (holders, Muse
// slots, bus text, links, installed app), the port updates the adapter and nothing else here. No real time (the
// server's clock is a counter), no sockets, no network, no files but the fixtures.

#include "app/broker/json.h"
#include "app/broker/mcp_server.h"

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#ifndef NEXUS_V1_PARITY_FIXTURES
#error "NEXUS_V1_PARITY_FIXTURES must name tests/fixtures/v1-parity/health"
#endif

namespace {

using nexus::app::broker::BrokerConfig;
using nexus::app::broker::CallerContext;
using nexus::app::broker::JsonValue;
using nexus::app::broker::McpServer;
using nexus::app::broker::SessionMeterSnapshot;
using nexus::app::broker::dump_json;
using nexus::app::broker::parse_json;

int g_failed = 0;
int g_passed = 0;

void fail(const std::string& what, const std::string& want, const std::string& got) {
    ++g_failed;
    std::fprintf(stderr, "FAIL %s\n  want: %s\n  got:  %s\n", what.c_str(), want.c_str(), got.c_str());
}

void expect_eq(const std::string& what, const std::string& want, const std::string& got) {
    if (want == got) ++g_passed;
    else fail(what, want, got);
}

void expect(const std::string& what, bool ok, const std::string& detail = {}) {
    if (ok) ++g_passed;
    else fail(what, "true", detail.empty() ? "false" : detail);
}

JsonValue load(const std::string& name) {
    const std::string path = std::string(NEXUS_V1_PARITY_FIXTURES) + "/" + name;
    std::ifstream in(path, std::ios::binary);
    std::stringstream ss;
    ss << in.rdbuf();
    JsonValue doc;
    std::string why;
    if (!in.good() && !in.eof()) why = "unreadable";
    if (!parse_json(ss.str(), doc, why, true, 16u * 1024u * 1024u) || !doc.is_object()) {
        std::fprintf(stderr, "FATAL: fixture %s: %s\n", path.c_str(), why.c_str());
        std::exit(2);
    }
    return doc;
}

std::string str(const JsonValue* v) { return v != nullptr && v->is_string() ? v->string_val : std::string(); }
bool has_int(const JsonValue* v) { return v != nullptr && v->is_int(); }
std::int64_t num_i(const JsonValue* v) { return v != nullptr && v->is_int() ? v->int_val : 0; }
double num_d(const JsonValue* v) { return v != nullptr && v->is_number() ? v->as_double() : 0.0; }
const JsonValue& arr(const JsonValue* v) {
    static const JsonValue empty = JsonValue::make_array();
    return v != nullptr && v->is_array() ? *v : empty;
}

// ---------------------------------------------------------------- ADAPTER (v2's inputs today; the port updates this)

// What the bus said, as v2's HealthSnapshot holds it today: a status word, a waiting count and a detail.
void adapt_bus(const JsonValue& bus, CallerContext& c) {
    const std::string kind = str(bus.find("kind"));
    auto& h = c.health;
    if (kind == "query") {
        std::string said = str(bus.find("text"));
        said = said.substr(0, said.find('\n'));
        bool error = false;
        bus.get_bool("error", error);
        if (error) {
            h.bus_status = "error";
            while (!said.empty() && said.back() == '.') said.pop_back();
            h.bus_detail = said;
            return;
        }
        if (said.rfind("Waiting ", 0) == 0) said = said.substr(8);
        const std::size_t at = said.find(" (");
        const std::string count = at == std::string::npos ? said : said.substr(0, at);
        h.bus_status = "delivering";
        h.bus_waiting = static_cast<std::size_t>(std::strtoull(count.c_str(), nullptr, 10));
        if (at != std::string::npos) {
            std::string where = said.substr(at + 2);
            if (!where.empty() && where.back() == ')') where.pop_back();
            h.bus_detail = where;
        }
    } else if (kind == "native" || kind == "sender") {
        h.bus_status = kind;
    } else {
        h.bus_status = "none";
    }
}

// The sub-agents, as v2 holds them today: a count and a limit (no holders, no programs, no Muse slots).
void adapt_subagents(const JsonValue& s, CallerContext& c) {
    auto& h = c.health;
    if (str(s.find("kind")) == "muse") {
        h.subagents_active = arr(s.find("holders")).array_val.size() + 1;
        h.subagents_limit = static_cast<std::size_t>(num_i(s.find("limit")));
        return;
    }
    h.subagents_active = arr(s.find("labels")).array_val.size();
    h.subagents_limit = has_int(s.find("limit")) ? static_cast<std::size_t>(num_i(s.find("limit"))) : 0;
}

// The session meter. A value v2's snapshot type cannot hold (a negative count in an unsigned field) is not given.
void adapt_meter(const JsonValue* m, CallerContext& c) {
    SessionMeterSnapshot& s = c.health.meter;
    s = SessionMeterSnapshot{};
    if (m == nullptr || !m->is_object()) return;
    if (has_int(m->find("context_used"))) s.context_used = num_i(m->find("context_used"));
    if (has_int(m->find("context_window"))) s.context_window = num_i(m->find("context_window"));
    if (const JsonValue* t = m->find("tokens"); t != nullptr && t->is_object()) {
        const auto u = [&](const char* k) {
            const std::int64_t v = num_i(t->find(k));
            return v > 0 ? static_cast<std::uint64_t>(v) : 0u;
        };
        s.has_tokens = num_i(t->find("input")) >= 0 && num_i(t->find("output")) >= 0;
        s.tokens_in = u("input");
        s.tokens_out = u("output");
        s.cached_read = u("cached_read");
        s.cached_write = u("cached_write");
    }
    if (const JsonValue* cost = m->find("cost_usd"); cost != nullptr && cost->is_number()) s.cost_usd = cost->as_double();
    for (const JsonValue& q : arr(m->find("quota")).array_val) {
        SessionMeterSnapshot::QuotaRow row;
        row.minutes = static_cast<int>(num_i(q.find("minutes")));
        row.model = str(q.find("model"));
        row.used_percent = num_d(q.find("used_percent"));
        s.quota.push_back(row);
    }
}

void adapt_health(const JsonValue& k, CallerContext& c) {
    c.health = {};
    for (const JsonValue& d : arr(k.find("drops")).array_val)
        if (d.is_array() && !d.array_val.empty()) c.health.drop_causes.push_back(d.array_val[0].string_val);
    if (const JsonValue* bus = k.find("bus")) adapt_bus(*bus, c);
    if (const JsonValue* s = k.find("subagents")) adapt_subagents(*s, c);
    adapt_meter(k.find("meter"), c);
}

// What the server knows of builds, as v2's VersionSnapshot holds it today: an application version and one client.
void adapt_version(const JsonValue& k, CallerContext& c) {
    c.versions = {};
    c.versions.app_version = str(k.find("server_version"));
    const auto& active = arr(k.find("active_links")).array_val;
    c.versions.client_version = active.empty() ? std::string() : str(active[0].find("version"));
}

// ---------------------------------------------------------------- the MCP surface, as a harness calls it

struct Reply {
    bool rpc_error = false;   // a JSON-RPC error object, not a tool result
    bool is_error = false;
    std::string text;
    std::string raw;
};

Reply call(McpServer& srv, const CallerContext& caller, int id, const std::string& tool, const JsonValue& args) {
    JsonValue params = JsonValue::make_object();
    params.set("name", JsonValue::make_string(tool));
    params.set("arguments", args);
    JsonValue req = JsonValue::make_object();
    req.set("jsonrpc", JsonValue::make_string("2.0"));
    req.set("id", JsonValue::make_int(id));
    req.set("method", JsonValue::make_string("tools/call"));
    req.set("params", std::move(params));
    Reply r;
    r.raw = srv.handle_json(caller, dump_json(req));
    JsonValue doc;
    std::string why;
    if (!parse_json(r.raw, doc, why)) return r;
    if (const JsonValue* e = doc.find("error")) {
        r.rpc_error = true;
        r.text = str(e->find("message"));
        return r;
    }
    const JsonValue* res = doc.find("result");
    if (res == nullptr) return r;
    res->get_bool("isError", r.is_error);
    const JsonValue* content = res->find("content");
    if (content != nullptr && content->is_array() && content->array_val.size() == 1)
        r.text = str(content->array_val[0].find("text"));
    else if (content != nullptr)
        r.text = "<content of " + std::to_string(content->is_array() ? content->array_val.size() : 0) + " items>";
    return r;
}

std::string one_line(const std::string& s) {
    std::string out;
    for (char ch : s) out += ch == '\n' ? std::string("\\n") : std::string(1, ch);
    return out;
}

}  // namespace

int main() {
    const JsonValue health = load("health_cases.json");
    const JsonValue version = load("version_cases.json");
    const JsonValue tools = load("tools_cases.json");

    std::uint64_t tick = 1000;
    BrokerConfig cfg;
    cfg.clock_ms = [&tick]() { return tick += 1; };
    McpServer srv(std::move(cfg));

    CallerContext caller;
    caller.ai_name = "ivo";
    caller.owner = "pat";
    caller.workspace_org = "mas-bandwidth";
    caller.session_id = "sess-v1-parity-health";
    int id = 1;

    // tools/list: each tool listed with v1's description and input schema.
    {
        const std::string raw = srv.handle_json(caller, R"({"jsonrpc":"2.0","id":0,"method":"tools/list"})");
        JsonValue doc;
        std::string why;
        const JsonValue* listed = parse_json(raw, doc, why) && doc.find("result") ? doc.find("result")->find("tools") : nullptr;
        for (const JsonValue& want : arr(tools.find("listed")).array_val) {
            const std::string name = str(want.find("name"));
            const JsonValue* got = nullptr;
            for (const JsonValue& t : arr(listed).array_val)
                if (str(t.find("name")) == name) got = &t;
            expect("tools/list names " + name, got != nullptr, raw);
            if (got == nullptr) continue;
            expect_eq("tools/list " + name + " description", str(want.find("description")), str(got->find("description")));
            expect_eq("tools/list " + name + " inputSchema", dump_json(*want.find("inputSchema")),
                      got->find("inputSchema") ? dump_json(*got->find("inputSchema")) : std::string("<none>"));
        }
    }

    // nexus_health: every case's answer, word for word, not an error.
    const JsonValue empty_args = JsonValue::make_object();
    for (const JsonValue& k : arr(health.find("cases")).array_val) {
        const std::string name = "nexus_health [" + str(k.find("name")) + "]";
        adapt_health(k, caller);
        const Reply r = call(srv, caller, id++, "nexus_health", empty_args);
        expect(name + " is a tool result, not an error", !r.rpc_error && !r.is_error, r.raw);
        expect_eq(name, one_line(str(k.find("answer"))), one_line(r.text));
    }

    // nexus_version: every case's answer, word for word, not an error.
    for (const JsonValue& k : arr(version.find("cases")).array_val) {
        const std::string name = "nexus_version [" + str(k.find("name")) + "]";
        adapt_version(k, caller);
        const Reply r = call(srv, caller, id++, "nexus_version", empty_args);
        expect(name + " is a tool result, not an error", !r.rpc_error && !r.is_error, r.raw);
        expect_eq(name, one_line(str(k.find("answer"))), one_line(r.text));
    }

    // Arguments: what each tool does with fields it does not take.
    for (const JsonValue& k : arr(tools.find("calls")).array_val) {
        const std::string name = "call [" + str(k.find("name")) + "]";
        const std::string tool = str(k.find("tool"));
        bool want_error = false;
        k.get_bool("isError", want_error);
        std::string want_text = str(k.find("text"));
        if (const JsonValue* of = k.find("answer_of_health_case")) {
            for (const JsonValue& h : arr(health.find("cases")).array_val)
                if (str(h.find("name")) == of->string_val) {
                    adapt_health(h, caller);
                    want_text = str(h.find("answer"));
                }
        }
        const Reply r = call(srv, caller, id++, tool, *k.find("arguments"));
        const bool refused = r.rpc_error || r.is_error;
        expect(name + (want_error ? " is refused" : " is answered"), refused == want_error, r.raw);
        // A null text: parity is the refusal itself, in v2's own words (the fixture's note says why).
        if (k.find("text") == nullptr || !k.find("text")->is_null()) expect_eq(name, one_line(want_text), one_line(r.text));
    }

    std::printf("v1_parity_health: %d passed, %d failed\n", g_passed, g_failed);
    return g_failed == 0 && g_passed > 0 ? 0 : 1;
}
