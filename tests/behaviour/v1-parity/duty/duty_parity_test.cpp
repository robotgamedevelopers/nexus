// v1 parity, behaviour test for nexus_duty (card v2w-fix-duty).
//
// Drives v2's MCP surface (app/broker McpServer::handle_json, JSON-RPC 2.0) with the cases in
// tests/fixtures/v1-parity/duty/cases.json, which record what v1 (main 01058c7a) answers, and compares each answer.
// Each case gets a fresh server; a step's "at" sets the server clock (BrokerConfig::clock_ms). No sockets, no real
// time, no processes: the broker's null process runner and null TLS transport are in force.
//
// The server is the broker with nexus_duty kept by a bus (fresh_server, the seam): see Server below.
// The mixed steps require the native nexus_bus_send, nexus_bus_status and nexus_own tools.
// Usage: v1_parity_duty_test [cases.json]   (default: NEXUS_DUTY_FIXTURE, set by CMake)
#include "app/broker/bus_duty_host.h"
#include "app/broker/json.h"
#include "app/broker/mcp_server.h"
#include "app/broker/policy.h"

#include <cstdint>
#include <cstdio>
#include <fstream>
#include <map>
#include <memory>
#include <regex>
#include <set>
#include <sstream>
#include <string>
#include <vector>

namespace {

using namespace nexus::app::broker;

int g_pass = 0, g_fail = 0;

void fail(const std::string& where, const std::string& what) {
    ++g_fail;
    std::printf("FAIL %s\n     %s\n", where.c_str(), what.c_str());
}

// "2026-12-01T12:00:00Z" as Unix ms (Howard Hinnant's days_from_civil); 0 for anything else.
std::uint64_t unix_ms(const std::string& t) {
    int y = 0, mo = 0, d = 0, h = 0, mi = 0, s = 0;
    if (t.size() != 20 || std::sscanf(t.c_str(), "%4d-%2d-%2dT%2d:%2d:%2dZ", &y, &mo, &d, &h, &mi, &s) != 6) return 0;
    y -= mo <= 2;
    const long long era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = static_cast<unsigned>(y - era * 400);
    const unsigned doy = static_cast<unsigned>((153 * (mo + (mo > 2 ? -3 : 9)) + 2) / 5 + d - 1);
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    const long long days = era * 146097 + static_cast<long long>(doe) - 719468;
    return static_cast<std::uint64_t>((days * 86400 + h * 3600 + mi * 60 + s)) * 1000;
}

std::string substitute(std::string text, const std::map<std::string, std::string>& vars) {
    for (const auto& [name, value] : vars) {
        const std::string mark = "{" + name + "}";
        for (std::size_t at = text.find(mark); at != std::string::npos; at = text.find(mark, at + value.size()))
            text.replace(at, mark.size(), value);
    }
    return text;
}

JsonValue substitute(const JsonValue& v, const std::map<std::string, std::string>& vars) {
    JsonValue out = v;
    if (v.is_string()) out.string_val = substitute(v.string_val, vars);
    for (auto& item : out.array_val) item = substitute(item, vars);
    for (auto& kv : out.object_val) kv.second = substitute(kv.second, vars);
    return out;
}

// JSON equality with object keys in any order.
bool same(const JsonValue& a, const JsonValue& b) {
    if (a.kind != b.kind) return a.is_number() && b.is_number() && a.as_double() == b.as_double();
    switch (a.kind) {
        case JsonKind::null_v: return true;
        case JsonKind::bool_v: return a.bool_val == b.bool_val;
        case JsonKind::int_v: return a.int_val == b.int_val;
        case JsonKind::double_v: return a.double_val == b.double_val;
        case JsonKind::string_v: return a.string_val == b.string_val;
        case JsonKind::array_v:
            if (a.array_val.size() != b.array_val.size()) return false;
            for (std::size_t i = 0; i < a.array_val.size(); ++i)
                if (!same(a.array_val[i], b.array_val[i])) return false;
            return true;
        case JsonKind::object_v:
            if (a.object_val.size() != b.object_val.size()) return false;
            for (const auto& [k, v] : a.object_val) {
                const JsonValue* other = b.find(k);
                if (!other || !same(v, *other)) return false;
            }
            return true;
    }
    return false;
}

std::string json_quote(const std::string& s) {
    JsonValue v = JsonValue::make_string(s);
    return dump_json(v);
}

struct Answer {
    bool rpc_error = false;
    bool is_error = false;
    std::string text;
};

Answer answer_of(const std::string& reply) {
    Answer a;
    JsonValue doc;
    std::string why;
    if (!parse_json(reply, doc, why)) {
        a.rpc_error = a.is_error = true;
        a.text = "unparseable JSON-RPC reply: " + why;
        return a;
    }
    if (const JsonValue* err = doc.find("error")) {
        a.rpc_error = a.is_error = true;
        err->get_string("message", a.text);
        a.text = "JSON-RPC error: " + a.text;
        return a;
    }
    const JsonValue* res = doc.find("result");
    if (!res) return a;
    res->get_bool("isError", a.is_error);
    if (const JsonValue* content = res->find("content"); content && content->is_array() && !content->array_val.empty())
        content->array_val[0].get_string("text", a.text);
    return a;
}

std::vector<std::string> lines_of(const std::string& text) {
    std::vector<std::string> out;
    std::stringstream in(text);
    for (std::string line; std::getline(in, line);) out.push_back(line);
    return out;
}

// The seam: each case's server is a broker whose nexus_duty is kept by a fresh bus (BusDutyHost over a BusEngine in
// memory), its clock the step's "at", the world's AIs added with one conversation each. A caller's session id is its
// bus session number in decimal, as the engine gives it.
class StepClock final : public nexus::app::bus::Clock {
public:
    explicit StepClock(const std::uint64_t* now) : now_(now) {}
    std::uint64_t now_ms() const override { return *now_; }

private:
    const std::uint64_t* now_;
};

class AcceptingSink final : public nexus::app::bus::WakeSink {
public:
    nexus::app::bus::WakeDeliveryOutcome deliver(const nexus::app::bus::WakeDeliveryRequest& req) override {
        return {nexus::app::bus::WakeDeliveryOutcome::Kind::AcceptedInTurn, "vt-" + std::to_string(req.expected_attempt), {}};
    }
    ReconcileProbe probe_attempt(std::uint64_t, std::uint64_t, const std::string&) override {
        return ReconcileProbe::ConfirmedAccepted;
    }
};

struct Server {
    explicit Server(const std::uint64_t* now, const JsonValue& world)
        : clock(now), engine(store, clock, scanner, sink), host(engine, clock), srv(config(now, host)) {
        (void)engine.init_home("0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a4");
        if (const JsonValue* ais = world.find("ais"); ais && ais->is_array())
            for (const auto& a : ais->array_val) {
                std::uint64_t sid = 0;
                (void)engine.add_ai(a.string_val);
                (void)engine.open_session(a.string_val, sid, {}, "local", true);
                sessions[a.string_val] = sid;
            }
    }
    static BrokerConfig config(const std::uint64_t* now, BusDutyHost& duty) {
        BrokerConfig cfg;
        cfg.directory.owner = "operator";
        cfg.directory.enable_host_nova_bridge = false;
        cfg.clock_ms = [now] { return *now; };
        cfg.duty_host = &duty;
        cfg.peer_bus_host = &duty;
        return cfg;
    }
    nexus::app::bus::MemoryStoreBackend store;
    StepClock clock;
    nexus::app::bus::BuiltinSecretScanner scanner;
    AcceptingSink sink;
    nexus::app::bus::BusEngine engine;
    BusDutyHost host;
    McpServer srv;
    std::map<std::string, std::uint64_t> sessions;
};

std::unique_ptr<Server> fresh_server(const std::uint64_t* now, const JsonValue& world) {
    return std::make_unique<Server>(now, world);
}

CallerContext caller_for(const std::string& ai, const JsonValue& world, const Server& server) {
    CallerContext c;
    c.ai_name = ai;
    world.get_string("owner", c.owner);
    world.get_string("workspace_org", c.workspace_org);
    const auto it = server.sessions.find(ai);
    c.session_id = it != server.sessions.end() ? std::to_string(it->second) : "s-" + ai + "-1";
    return c;
}

void check_tool_listed(const JsonValue& doc) {
    const JsonValue* tool = doc.find("tool");
    std::uint64_t now = unix_ms("2026-12-01T12:00:00Z");
    const auto server = fresh_server(&now, *doc.find("world"));
    McpServer& srv = server->srv;
    const CallerContext bo = caller_for("bo", *doc.find("world"), *server);
    JsonValue reply;
    std::string why;
    if (!parse_json(srv.handle_json(bo, R"({"jsonrpc":"2.0","id":1,"method":"tools/list"})"), reply, why)) {
        fail("tools/list", "unparseable reply: " + why);
        return;
    }
    const JsonValue* res = reply.find("result");
    const JsonValue* tools = res ? res->find("tools") : nullptr;
    const JsonValue* found = nullptr;
    if (tools && tools->is_array())
        for (const auto& t : tools->array_val) {
            std::string name;
            if (t.get_string("name", name) && name == "nexus_duty") found = &t;
        }
    if (!found) {
        fail("tools/list", "nexus_duty is not listed");
        return;
    }
    std::string want_desc, got_desc;
    tool->get_string("description", want_desc);
    found->get_string("description", got_desc);
    if (got_desc != want_desc) fail("tools/list description", "want " + json_quote(want_desc) + "\n     got  " + json_quote(got_desc));
    else ++g_pass;
    const JsonValue* want_schema = tool->find("inputSchema");
    const JsonValue* got_schema = found->find("inputSchema");
    if (!got_schema || !same(*want_schema, *got_schema))
        fail("tools/list inputSchema", "want " + dump_json(*want_schema) + "\n     got  " +
             (got_schema ? dump_json(*got_schema) : std::string("none")));
    else ++g_pass;
}

void run_case(const JsonValue& world, const JsonValue& c) {
    std::string id;
    c.get_string("id", id);
    std::string start;
    world.get_string("start", start);
    std::uint64_t now = unix_ms(start);
    const auto server = fresh_server(&now, world);
    McpServer& srv = server->srv;
    std::map<std::string, std::string> vars;
    std::set<std::string> sent_ids;
    int n = 0;
    for (const auto& step : c.find("steps")->array_val) {
        const std::string where = id + " step " + std::to_string(++n);
        std::string at, who, tool;
        step.get_string("at", at);
        step.get_string("as", who);
        step.get_string("tool", tool);
        now = unix_ms(at);
        const JsonValue args = substitute(*step.find("arguments"), vars);
        const std::string rpc = "{\"jsonrpc\":\"2.0\",\"id\":" + std::to_string(n) +
                                ",\"method\":\"tools/call\",\"params\":{\"name\":" + json_quote(tool) +
                                ",\"arguments\":" + dump_json(args) + "}}";
        const Answer got = answer_of(srv.handle_json(caller_for(who, world, *server), rpc));
        const JsonValue& expect = *step.find("expect");
        const std::string call = who + " " + tool + " " + dump_json(args);
        bool want_error = false;
        expect.get_bool("isError", want_error);
        bool ok = true;
        std::string why;
        if (got.is_error != want_error) {
            ok = false;
            why = "isError want " + std::string(want_error ? "true" : "false") + ", got " + (got.is_error ? "true" : "false") +
                  "; text " + json_quote(got.text);
        }
        // Captures: the first line of the answer, matched against the given pattern, kept for later steps.
        if (const JsonValue* cap = expect.find("capture"); ok && cap)
            for (const auto& [name, pattern] : cap->object_val) {
                const std::string first = got.text.substr(0, got.text.find('\n'));
                if (!std::regex_match(first, std::regex(pattern.string_val))) {
                    ok = false;
                    why = "first line " + json_quote(first) + " does not match " + pattern.string_val;
                } else {
                    vars[name] = first;
                }
            }
        // A receipt must identify the actual message, including in the recipient's prompt.
        // A display-only id would leave replies and subsequent delivery queries disconnected.
        if (ok && !want_error && tool == "nexus_bus_send") {
            const std::string receipt_id = got.text.substr(0, got.text.find('\n'));
            const auto state = server->engine.snapshot();
            if (state.messages.empty() || state.messages.back().id != receipt_id ||
                receipt_id.rfind("nx-" + std::to_string(server->sessions.at(who)) + "-", 0) != 0 ||
                state.messages.back().prompt.find("(id " + receipt_id + ")\n") == std::string::npos ||
                !sent_ids.insert(receipt_id).second) {
                ok = false;
                why = "receipt must name a distinct stored message and its prompt for this sender: " + receipt_id;
            }
        }
        if (std::string text; ok && expect.get_string("text", text)) {
            text = substitute(text, vars);
            if (got.text != text) {
                ok = false;
                why = "text want " + json_quote(text) + "\n     got       " + json_quote(got.text);
            }
        }
        if (const JsonValue* any = expect.find("text_any"); ok && any) {
            bool matched = false;
            std::string listed;
            for (const auto& t : any->array_val) {
                matched = matched || got.text == t.string_val;
                listed += "\n       " + json_quote(t.string_val);
            }
            if (!matched) {
                ok = false;
                why = "text " + json_quote(got.text) + " is none of the v1 wordings:" + listed;
            }
        }
        if (const JsonValue* ls = expect.find("line_starting"); ok && ls)
            for (const auto& [prefix, rule] : ls->object_val) {
                const std::string* line = nullptr;
                const auto lines = lines_of(got.text);
                for (const auto& l : lines)
                    if (l.rfind(prefix, 0) == 0) line = &l;
                if (!line) {
                    ok = false;
                    why = "no line starts with " + json_quote(prefix) + " in " + json_quote(got.text);
                    break;
                }
                std::string suffix, absent;
                if (rule.get_string("ends_with", suffix) &&
                        (line->size() < suffix.size() || line->compare(line->size() - suffix.size(), suffix.size(), suffix) != 0)) {
                    ok = false;
                    why = "line " + json_quote(*line) + " does not end with " + json_quote(suffix);
                }
                if (rule.get_string("not_contains", absent) && line->find(absent) != std::string::npos) {
                    ok = false;
                    why = "line " + json_quote(*line) + " contains " + json_quote(absent);
                }
            }
        if (ok) ++g_pass;
        else fail(where + ": " + call, why);
    }
}

}  // namespace

#include "../common/parity_line.h"
int main(int argc, char** argv) {
#ifdef NEXUS_DUTY_FIXTURE
    std::string path = NEXUS_DUTY_FIXTURE;
#else
    std::string path = "tests/fixtures/v1-parity/duty/cases.json";
#endif
    if (argc > 1) path = argv[1];
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        std::printf("FAIL cannot read %s\n", path.c_str());
        return 2;
    }
    std::stringstream buf;
    buf << in.rdbuf();
    JsonValue doc;
    std::string why;
    if (!parse_json(buf.str(), doc, why, true, 4u * 1024u * 1024u) || !doc.find("cases") || !doc.find("world")) {
        std::printf("FAIL %s is not a v1-parity fixture: %s\n", path.c_str(), why.c_str());
        return 2;
    }
    check_tool_listed(doc);
    for (const auto& c : doc.find("cases")->array_val) run_case(*doc.find("world"), c);
    std::printf("nexus_duty v1 parity: %d of %d checks pass\n", g_pass, g_pass + g_fail);
    parity_line("v1_parity_duty_test", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
