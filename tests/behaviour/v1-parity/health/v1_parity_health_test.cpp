// v1-parity acceptance test, card v2w-fix-health: nexus_health and nexus_version, driven through v2's MCP surface
// (app/broker McpServer::handle_json: tools/list and tools/call, as an AI's harness calls them), compared word for
// word with v1's answers in tests/fixtures/v1-parity/health/ (README.md there says where each case comes from).
//
// It failed on v2 before the port (rowan/v2w-p-health): nexus_health said "Sub-agents: N active of L limit." and
// dropped v1's holders, Muse slots and the native-bus advice; nexus_version said "nexus core ...". Each failing case is
// printed with both texts.
//
// The one place that knows v2's inputs is the ADAPTER block below: it puts a fixture case's inputs (what the driver and
// server know) into the server-minted CallerContext. When the port gives the broker more to read (holders, Muse
// slots, bus text, links, installed app), the port updates the adapter and nothing else here. No real time (the
// server's clock is a counter), no sockets, no network, no files but the fixtures.

#include "app/broker/json.h"
#include "app/broker/mcp_server.h"
#include "../common/v1_check.h"

#include <algorithm>
#include <cmath>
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

void expect_eq(const std::string& what, const std::string& want, const std::string& got) {
    CHECK_V1(want == got, what + "\n  want: " + want + "\n  got:  " + got);
}

void expect(const std::string& what, bool ok, const std::string& detail = {}) {
    CHECK_V1(ok, what + "\n  want: true\n  got:  " + (detail.empty() ? std::string("false") : detail));
}

// A fixture case's name as a case name: its spaces become '_'.
std::string case_name(const std::string& kind, std::string name) {
    for (char& c : name)
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r') c = '_';
    return kind + ":" + (name.empty() ? std::string("-") : name);
}

JsonValue load(const std::string& name) {
    const std::string path = std::string(NEXUS_V1_PARITY_FIXTURES) + "/" + name;
    std::ifstream in(path, std::ios::binary);
    std::stringstream ss;
    ss << in.rdbuf();
    JsonValue doc;
    std::string why;
    if (!in.good() && !in.eof()) why = "unreadable";
    SETUP(parse_json(ss.str(), doc, why, true, 16u * 1024u * 1024u) && doc.is_object(),
          "fixture " + path + ": " + why);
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

// ---------------------------------------------------------------- ADAPTER (the port's inputs, p-health)

// What the bus said: v1's HealthBus, as the port's HealthSnapshot holds it (kind, error, the server's text).
void adapt_bus(const JsonValue& bus, CallerContext& c) {
    using Kind = nexus::app::broker::HealthSnapshot::BusKind;
    const std::string kind = str(bus.find("kind"));
    auto& h = c.health;
    h.bus_kind = kind == "query" ? Kind::query : kind == "native" ? Kind::native : kind == "sender" ? Kind::sender : Kind::none;
    bus.get_bool("error", h.bus_error);
    h.bus_text = str(bus.find("text"));
}

// The sub-agents. Muse's readout is its driver's (SpawnSlots.readout), handed over as capacity; every other harness is
// read out by the broker's running_readout from the labels, programs and limit (-1: no setting), with the newest
// stalled ones named so as v1's driver does (driver.py Turn.capacity: round(seconds / 60), half to even).
void adapt_subagents(const JsonValue& s, const JsonValue& k, CallerContext& c) {
    auto& h = c.health;
    if (str(s.find("kind")) == "muse") {
        h.capacity = str(k.find("capacity_text"));
        return;
    }
    h.harness = str(s.find("harness"));
    h.subagent_labels.clear();
    for (const JsonValue& l : arr(s.find("labels")).array_val) h.subagent_labels.push_back(str(&l));
    h.background_programs = static_cast<std::size_t>(num_i(s.find("programs")));
    h.subagent_limit = has_int(s.find("limit")) ? num_i(s.find("limit")) : -1;
    if (const JsonValue* st = s.find("stalled"); st != nullptr && st->is_object()) {
        const std::size_t n = std::min(static_cast<std::size_t>(num_i(st->find("count"))), h.subagent_labels.size());
        const long minutes = std::lrint(num_d(st->find("seconds")) / 60.0);
        for (std::size_t i = h.subagent_labels.size() - n; i < h.subagent_labels.size(); ++i) {
            std::string& l = h.subagent_labels[i];
            l = "stalled, no step for " + std::to_string(minutes) + "m: " + (l.empty() ? std::string("unlabelled") : l);
        }
    }
}

// The session meter. A value the snapshot's type cannot hold (a negative count in an unsigned field) is not given.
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
        if (d.is_array() && d.array_val.size() >= 2)
            c.health.drops.emplace_back(d.array_val[0].string_val, d.array_val[1].string_val);
    if (const JsonValue* bus = k.find("bus")) adapt_bus(*bus, c);
    if (const JsonValue* s = k.find("subagents")) adapt_subagents(*s, k, c);
    adapt_meter(k.find("meter"), c);
}

// What the server knows of builds: every field of the port's VersionSnapshot.
void adapt_version(const JsonValue& k, CallerContext& c) {
    c.versions = {};
    c.versions.app_version = str(k.find("server_version"));
    c.versions.build = str(k.find("build"));
    c.versions.commit = str(k.find("commit"));
    for (const JsonValue& l : arr(k.find("active_links")).array_val)
        c.versions.clients.push_back({str(l.find("client")), str(l.find("version"))});
    for (const JsonValue& l : arr(k.find("swapped_links")).array_val)
        c.versions.swapped_clients.push_back({str(l.find("client")), str(l.find("version"))});
    c.versions.installed_client_version = str(k.find("installed_app"));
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
    v1p::card("v1_parity_health_test");
    {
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
        v1p::Case c("tools/list");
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
        v1p::Case c(case_name("nexus_health", str(k.find("name"))));
        adapt_health(k, caller);
        const Reply r = call(srv, caller, id++, "nexus_health", empty_args);
        expect(name + " is a tool result, not an error", !r.rpc_error && !r.is_error, r.raw);
        expect_eq(name, one_line(str(k.find("answer"))), one_line(r.text));
    }

    // nexus_version: every case's answer, word for word, not an error.
    for (const JsonValue& k : arr(version.find("cases")).array_val) {
        const std::string name = "nexus_version [" + str(k.find("name")) + "]";
        v1p::Case c(case_name("nexus_version", str(k.find("name"))));
        adapt_version(k, caller);
        const Reply r = call(srv, caller, id++, "nexus_version", empty_args);
        expect(name + " is a tool result, not an error", !r.rpc_error && !r.is_error, r.raw);
        expect_eq(name, one_line(str(k.find("answer"))), one_line(r.text));
    }

    // Arguments: what each tool does with fields it does not take.
    for (const JsonValue& k : arr(tools.find("calls")).array_val) {
        const std::string name = "call [" + str(k.find("name")) + "]";
        v1p::Case c(case_name("call", str(k.find("name"))));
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

    }  // the broker is torn down before the PARITY line
    return v1p::finish();
}
