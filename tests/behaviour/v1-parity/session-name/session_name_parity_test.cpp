// v1 parity, card session-name: v1's nexus_bus_status `name` (an AI names the session it is in, kept lowercase) and
// `show sessions` (every open tab: ID, AI, tab name, address, model, effort; 32 a page, paged with after), driven
// through v2's MCP surface with the fixture tests/fixtures/v1-parity/session-name/cases.json, whose README cites the
// v1 source of each case (main 01058c7a). Every answer is compared exactly: its isError and its whole text.
//
// Expected to fail on v2 until the port lands: v2's nexus_bus_status takes who, pending and show only, bridged to
// nova-bus, and has no session directory. The port supplies make_surface() (v2_session_seam.h); until then the default
// below is v2's McpServer as built, which holds no sessions.
//
// Usage: v1_parity_session_name_test [cases.json]. Exit 0 when every check passes, 1 otherwise, 2 if the fixture
// cannot be read.
#include "tests/behaviour/v1-parity/session-name/v2_session_seam.h"

#include "app/broker/json.h"
#include "app/broker/mcp_server.h"
#include "../common/v1_check.h"

#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

namespace nexus::v1parity {

#if !defined(NEXUS_V1_PARITY_SESSION_SEAM)
namespace {
// v2 as it is: the MCP broker with its bridged tools, a synthetic owner, nothing seeded (it has nowhere to put it).
class BrokerAsBuilt final : public Surface {
public:
    BrokerAsBuilt() : server_(config()) {}
    std::string handle_json(const app::broker::CallerContext& caller, std::string_view request) override {
        return server_.handle_json(caller, request);
    }

private:
    static app::broker::BrokerConfig config() {
        app::broker::BrokerConfig cfg;
        cfg.directory.owner = "owner-x";
        cfg.enforce_peer_uid = false;
        return cfg;
    }
    app::broker::McpServer server_;
};
}  // namespace

std::unique_ptr<Surface> make_surface(const Seed&) { return std::make_unique<BrokerAsBuilt>(); }
#endif

}  // namespace nexus::v1parity

namespace {

using nexus::app::broker::CallerContext;
using nexus::app::broker::JsonValue;
using nexus::app::broker::dump_json;
using nexus::app::broker::parse_json;
namespace parity = nexus::v1parity;

std::string shown(const std::string& text) {
    std::string out;
    for (char c : text) {
        if (c == '\n') out += "\\n";
        else if (c == '\t') out += "\\t";
        else out += c;
    }
    return out.size() > 600 ? out.substr(0, 600) + "...(" + std::to_string(text.size()) + " bytes)" : out;
}

// One counted check of a case: where names the step, what says how it differs from v1.
bool expect(bool ok, const std::string& where, const std::string& what) { return CHECK_V1(ok, where + ": " + what); }

std::string str(const JsonValue& obj, const char* key) {
    std::string out;
    obj.get_string(key, out);
    return out;
}

parity::Seed seed_of(const JsonValue& seed) {
    parity::Seed out;
    if (const JsonValue* ais = seed.find("ais"))
        for (const auto& ai : ais->array_val) out.ais.push_back(ai.string_val);
    if (const JsonValue* catalog = seed.find("catalog")) out.catalog_json = dump_json(*catalog);
    if (const JsonValue* sessions = seed.find("sessions"))
        for (const auto& s : sessions->array_val) {
            parity::SeedSession one;
            std::int64_t id = 0;
            s.get_int("id", id);
            one.id = static_cast<std::uint64_t>(id);
            one.ai = str(s, "ai");
            one.name = str(s, "name");
            one.harness_name = str(s, "harness_name");
            one.prompt_name = str(s, "prompt_name");
            if (const JsonValue* prompts = s.find("prompts"))
                for (const auto& p : prompts->array_val) one.prompts.push_back(p.string_val);
            one.model = str(s, "model");
            one.effort = str(s, "effort");
            out.sessions.push_back(std::move(one));
        }
    return out;
}

CallerContext caller_of(const JsonValue& caller) {
    CallerContext c;
    c.ai_name = str(caller, "ai");
    c.owner = "owner-x";
    c.workspace_org = "example-org";
    std::int64_t session = 0;
    caller.get_int("session", session);
    c.session_id = std::to_string(session);
    return c;
}

// One tools/call: its isError and first text, or false with why when the reply is no tool result.
bool call(parity::Surface& surface, const CallerContext& caller, int id, const JsonValue& args, bool& is_error,
          std::string& text, std::string& why) {
    JsonValue request = JsonValue::make_object();
    request.set("jsonrpc", JsonValue::make_string("2.0"));
    request.set("id", JsonValue::make_int(id));
    request.set("method", JsonValue::make_string("tools/call"));
    JsonValue params = JsonValue::make_object();
    params.set("name", JsonValue::make_string("nexus_bus_status"));
    params.set("arguments", args);
    request.set("params", std::move(params));
    const std::string reply = surface.handle_json(caller, dump_json(request));
    JsonValue doc;
    if (!parse_json(reply, doc, why)) {
        why = "reply is not JSON (" + why + "): " + shown(reply);
        return false;
    }
    const JsonValue* result = doc.find("result");
    if (result == nullptr) {
        why = "no tool result: " + shown(reply);
        return false;
    }
    is_error = false;
    result->get_bool("isError", is_error);
    const JsonValue* content = result->find("content");
    text.clear();
    if (content != nullptr && content->is_array() && !content->array_val.empty())
        content->array_val[0].get_string("text", text);
    return true;
}

// tools/list: nexus_bus_status takes name and show sessions, with v1's arguments and words.
void check_surface(const JsonValue& surface) {
    const std::string where = "surface";
    v1p::Case kase(where);
    auto server = parity::make_surface(parity::Seed{});
    CallerContext caller;
    caller.ai_name = "bea";
    caller.owner = "owner-x";
    caller.workspace_org = "example-org";
    caller.session_id = "4";
    const std::string reply = server->handle_json(caller, R"({"jsonrpc":"2.0","id":1,"method":"tools/list"})");
    JsonValue doc;
    std::string why;
    const bool parsed = parse_json(reply, doc, why);
    const JsonValue* result = parsed ? doc.find("result") : nullptr;
    const JsonValue* tools = result != nullptr ? result->find("tools") : nullptr;
    const JsonValue* tool = nullptr;
    if (tools != nullptr)
        for (const auto& t : tools->array_val)
            if (str(t, "name") == "nexus_bus_status") tool = &t;
    if (!expect(tool != nullptr, where,
                parsed ? "tools/list has no nexus_bus_status" : "tools/list reply is not JSON: " + why))
        return;
    const JsonValue* schema = tool->find("inputSchema");
    const JsonValue* props = schema != nullptr ? schema->find("properties") : nullptr;
    const JsonValue* action = props != nullptr ? props->find("action") : nullptr;
    const JsonValue* actions = action != nullptr ? action->find("enum") : nullptr;
    for (const auto& want : surface.find("action_enum_includes")->array_val) {
        bool found = false;
        if (actions != nullptr)
            for (const auto& a : actions->array_val) found = found || a.string_val == want.string_val;
        expect(found, where, "action enum lacks \"" + want.string_val + "\"");
    }
    for (const auto& want : surface.find("properties_include")->array_val) {
        expect(props != nullptr && props->find(want.string_val) != nullptr, where,
               "inputSchema lacks property \"" + want.string_val + "\"");
    }
    const JsonValue* after = props != nullptr ? props->find("after") : nullptr;
    expect(after != nullptr && str(*after, "pattern") == str(surface, "after_pattern"), where,
           "after's pattern is not " + str(surface, "after_pattern"));
    expect(after != nullptr && str(*after, "description") == str(surface, "after_description"), where,
           "after's description is not \"" + str(surface, "after_description") + "\"");
    const std::string description = str(*tool, "description");
    for (const auto& want : surface.find("description_includes")->array_val) {
        expect(description.find(want.string_val) != std::string::npos, where, "description lacks: " + want.string_val);
    }
}

void check_case(const JsonValue& c) {
    const std::string id = str(c, "id");
    v1p::Case kase(id);
    auto surface = parity::make_surface(seed_of(*c.find("seed")));
    const CallerContext caller = caller_of(*c.find("caller"));
    int step = 0;
    for (const auto& s : c.find("steps")->array_val) {
        ++step;
        const std::string where = id + " step " + std::to_string(step) + " " + shown(dump_json(*s.find("args")));
        bool want_error = false;
        s.get_bool("is_error", want_error);
        const std::string want = str(s, "text");
        bool got_error = false;
        std::string got, why;
        if (!call(*surface, caller, 100 + step, *s.find("args"), got_error, got, why)) {
            expect(false, where, why);
            continue;
        }
        expect(got_error == want_error && got == want, where, std::string("\n  want isError=") + (want_error ? "true" : "false") + " text=" + shown(want) +
                            "\n  got  isError=" + (got_error ? "true" : "false") + " text=" + shown(got));
    }
}

}  // namespace

int main(int argc, char** argv) {
    v1p::card("v1_parity_session_name");
    // name and show sessions are not v1s (row 1.6).
    static const char kWhy[] = "name and show sessions are not v1s";
    const std::map<std::string, std::string> kExpectedFail = {
        {"surface", kWhy},
        {"show-all", kWhy},
        {"show-one-ai", kWhy},
        {"show-own-ai", kWhy},
        {"show-after", kWhy},
        {"show-after-with-name", kWhy},
        {"show-after-past-end", kWhy},
        {"show-ai-without-tabs", kWhy},
        {"show-unknown-ai", kWhy},
        {"show-not-nexus-ai", kWhy},
        {"show-bad-name", kWhy},
        {"show-bad-after", kWhy},
        {"show-empty-after", kWhy},
        {"show-long-after", kWhy},
        {"show-extra-key", kWhy},
        {"after-on-other-action", kWhy},
        {"after-on-name", kWhy},
        {"page-first", kWhy},
        {"page-second", kWhy},
        {"page-exactly-32", kWhy},
        {"page-walk", kWhy},
        {"name-lowercase", kWhy},
        {"name-first-line-trimmed", kWhy},
        {"name-cut-48", kWhy},
        {"name-exactly-48", kWhy},
        {"name-cut-utf8", kWhy},
        {"name-ascii-only-lowered", kWhy},
        {"name-inner-tab", kWhy},
        {"name-clear-refused", kWhy},
        {"name-renamed", kWhy},
        {"name-blank", kWhy},
        {"name-missing-text", kWhy},
        {"name-extra-key", kWhy},
        {"name-1024", kWhy},
        {"name-1025", kWhy},
    };
    v1p::expected_fail(kExpectedFail);
#if defined(NEXUS_V1_PARITY_FIXTURE)
    std::string path = NEXUS_V1_PARITY_FIXTURE;
#else
    std::string path = "tests/fixtures/v1-parity/session-name/cases.json";
#endif
    if (argc > 1) path = argv[1];
    std::ifstream in(path, std::ios::binary);
    std::stringstream text;
    text << in.rdbuf();
    JsonValue fixture;
    std::string why;
    SETUP(in && parse_json(text.str(), fixture, why) && fixture.find("cases") != nullptr &&
              fixture.find("surface") != nullptr,
          "cannot read the fixture " + path + ": " + why);
    check_surface(*fixture.find("surface"));
    const auto& cases = fixture.find("cases")->array_val;
    for (const auto& c : cases) check_case(c);
    std::printf("v1 parity session-name: %zu cases\n", cases.size());
    return v1p::finish();
}
