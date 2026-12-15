// nexus application, layer A7: nexus_ui (app/broker/ui_tool.h), ported from v1 src/server/ui_call.cpp. The tool is
// served on the MCP surface with v1's words; the AI is the bound caller, never an argument; a change needs who asked;
// with no window it is refused saying so; and, with the Starlark host built, the window's own validator
// (game/views/theme.star) decides every change: a locked rule is refused and nothing is kept, a good one is kept with
// who, which AI and when, and undo takes it back. No real time, sockets or network.
#include "app/broker/json.h"
#include "app/broker/mcp_server.h"
#include "app/broker/ui_tool.h"

#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#if defined(NEXUS_UI_TOOL_STARLARK)
#include "starlark.h"
#endif

namespace {

using namespace nexus::app::broker;

int g_failures = 0;
int g_checks = 0;

void check(bool ok, const char* expr, int line) {
    ++g_checks;
    if (!ok) {
        ++g_failures;
        std::fprintf(stderr, "ui_tool_test.cpp:%d: FAILED: %s\n", line, expr);
    }
}
#define CHECK(x) check(static_cast<bool>(x), #x, __LINE__)

bool has(const std::string& text, const std::string& part) {
    return text.find(part) != std::string::npos;
}

std::string call_tool(McpServer& srv, const CallerContext& caller, int id, const std::string& args_json) {
    return srv.handle_json(caller, "{\"jsonrpc\":\"2.0\",\"id\":" + std::to_string(id) +
                                       ",\"method\":\"tools/call\",\"params\":{\"name\":\"nexus_ui\",\"arguments\":" +
                                       args_json + "}}");
}

std::string text_of(const std::string& reply, bool& is_error) {
    is_error = false;
    JsonValue doc;
    std::string why;
    if (!parse_json(reply, doc, why)) return "";
    const JsonValue* res = doc.find("result");
    if (res == nullptr) {
        is_error = true;
        const JsonValue* err = doc.find("error");
        std::string msg;
        if (err != nullptr) err->get_string("message", msg);
        return msg;
    }
    res->get_bool("isError", is_error);
    const JsonValue* content = res->find("content");
    std::string txt;
    if (content != nullptr && content->is_array() && !content->array_val.empty()) {
        content->array_val[0].get_string("text", txt);
    }
    return txt;
}

CallerContext emma() {
    return CallerContext{"emma", "glenn", "robotgamedevelopers", false, "sess-1", false, {}, {}, ""};
}

// A layer that records each request and answers what it is told to.
class FakeLayer final : public UiLayerHost {
public:
    std::vector<std::string> requests;
    std::string answer = R"({"ok":true,"change":"x"})";
    UiPlace place() const override { return {"studio", "/home/glenn/.nexus/client"}; }
    std::string call(const std::string& request_json) override {
        requests.push_back(request_json);
        return answer;
    }
};

class DenyAll final : public PolicyEvaluator {
public:
    PolicyDecision evaluate(const PolicyQuery&) const override {
        PolicyDecision d;
        d.allowed = false;
        d.reason = "POLICY REFUSED by Starlark rule: no ui";
        return d;
    }
};

McpServer make_server(UiLayerHost* host, const PolicyEvaluator* policy = nullptr) {
    BrokerConfig cfg;
    cfg.directory.owner = "glenn";
    cfg.ui_layer_host = host;
    cfg.policy_override = policy;
    cfg.utc_now = [] { return std::string("2026-12-15T09:30:00Z"); };
    return McpServer(std::move(cfg));
}

void test_listed_with_v1_schema() {
    McpServer srv = make_server(nullptr);
    bool found = false;
    for (const ToolSpec& t : srv.tools()) {
        if (t.name != "nexus_ui") continue;
        found = true;
        CHECK(has(t.description, "undo"));
        const JsonValue* props = t.input_schema.find("properties");
        CHECK(props != nullptr && props->find("action") && props->find("key") && props->find("value") &&
              props->find("who"));
        CHECK(props != nullptr && props->find("ai") == nullptr);
    }
    CHECK(found);
}

void test_no_window_is_refused_saying_so() {
    McpServer srv = make_server(nullptr);
    bool err = false;
    const std::string t = text_of(call_tool(srv, emma(), 1, R"({"action":"show"})"), err);
    CHECK(err);
    CHECK(has(t, "has no window, so there is no customization layer here to change"));
}

void test_v1_argument_checks_before_the_layer() {
    FakeLayer layer;
    McpServer srv = make_server(&layer);
    struct Case {
        const char* args;
        const char* says;
    };
    const Case cases[] = {
        {R"({"action":"set","key":"ui_colors.clock_ink","value":"#ffffff"})", "say who asked for the change"},
        {R"({"action":"set","key":"ui_colors.clock_ink","value":"#ffffff","who":"  "})", "say who asked"},
        {R"({"action":"set","key":"ui_colors.clock_ink","who":"Glenn"})", "set needs a value"},
        {R"({"action":"set","value":"1","who":"Glenn"})", "set needs the setting's key"},
        {R"({"action":"unset","who":"Glenn"})", "unset needs the setting's key"},
        {R"({"action":"undo","key":"tab_style","who":"Glenn"})", "undo takes no key"},
        {R"({"action":"history","key":"tab_style"})", "history takes no key"},
        {R"({"action":"edit"})", "the action is show, set, unset, undo or history"},
        {R"({"action":"show","color":"red"})", "unknown argument"},
        {R"({"action":"show","key":7})", "are strings"},
    };
    int id = 10;
    for (const Case& c : cases) {
        bool err = false;
        const std::string t = text_of(call_tool(srv, emma(), ++id, c.args), err);
        CHECK(err);
        if (!has(t, c.says)) std::fprintf(stderr, "  case %s answered: %s\n", c.args, t.c_str());
        CHECK(has(t, c.says));
    }
    // The AI is the server-bound caller: naming one is refused before any tool runs.
    bool err = false;
    (void)text_of(call_tool(srv, emma(), 40, R"({"action":"undo","who":"Glenn","ai":"muse"})"), err);
    CHECK(err);
    CHECK(layer.requests.empty());
}

void test_request_carries_caller_time_and_value() {
    FakeLayer layer;
    McpServer srv = make_server(&layer);
    bool err = false;
    const std::string t = text_of(
        call_tool(srv, emma(), 50, R"({"action":"set","key":"ui_flags.mac_mode","value":"false","who":"Glenn"})"), err);
    CHECK(!err);
    CHECK(has(t, "The window on studio (/home/glenn/.nexus/client): {\"ok\":true"));
    CHECK(layer.requests.size() == 1);
    JsonValue req;
    std::string why;
    CHECK(!layer.requests.empty() && parse_json(layer.requests[0], req, why));
    std::string s;
    CHECK(req.get_string("verb", s) && s == "set");
    CHECK(req.get_string("ai", s) && s == "emma");
    CHECK(req.get_string("who", s) && s == "Glenn");
    CHECK(req.get_string("time", s) && s == "2026-12-15T09:30:00Z");
    const JsonValue* v = req.find("value");
    CHECK(v != nullptr && v->is_bool() && !v->bool_val);  // JSON when it parses as JSON

    (void)call_tool(srv, emma(), 51, R"({"action":"set","key":"theme_mode","value":"high_contrast","who":"Glenn"})");
    CHECK(layer.requests.size() == 2 && parse_json(layer.requests[1], req, why));
    v = req.find("value");
    CHECK(v != nullptr && v->is_string() && v->string_val == "high_contrast");  // else the bare word as a string

    // show and history name no who, ai or time.
    (void)call_tool(srv, emma(), 52, R"({"action":"show","key":"tab_style"})");
    CHECK(layer.requests.size() == 3 && parse_json(layer.requests[2], req, why));
    CHECK(req.find("ai") == nullptr && req.find("who") == nullptr);
    CHECK(req.get_string("key", s) && s == "tab_style");
}

void test_refusal_keeps_the_last_good() {
    FakeLayer layer;
    layer.answer = R"({"ok":false,"why":"locked setting 'overlay_hotkey': rescue hotkey is Command-Backquote"})";
    McpServer srv = make_server(&layer);
    bool err = false;
    const std::string t = text_of(
        call_tool(srv, emma(), 60, R"({"action":"set","key":"overlay_hotkey","value":"F1","who":"Glenn"})"), err);
    CHECK(err);
    CHECK(has(t, "nexus_ui refused on studio; the window keeps the last good settings: locked setting 'overlay_hotkey'"));

    layer.answer = "not json";
    (void)text_of(call_tool(srv, emma(), 61, R"({"action":"history"})"), err);
    CHECK(err);
}

void test_policy_rule_blocks_before_the_layer() {
    FakeLayer layer;
    DenyAll deny;
    McpServer srv = make_server(&layer, &deny);
    bool err = false;
    const std::string t = text_of(call_tool(srv, emma(), 70, R"({"action":"show"})"), err);
    CHECK(err);
    CHECK(has(t, "no ui"));
    CHECK(layer.requests.empty());
}

#if defined(NEXUS_UI_TOOL_STARLARK)
std::string read_file(const char* path) {
    std::ifstream in(path, std::ios::binary);
    std::ostringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

// The whole path: MCP call -> handle_ui -> ThemeStarUiLayer -> the real game/views/theme.star.
void test_theme_star_is_the_validator() {
    nexus::starlark::CapabilityHost caps;
    nexus::starlark::StarlarkHost star(caps);
    const auto loaded = star.load_modules({{"theme.star", read_file(NEXUS_UI_THEME_STAR)}});
    CHECK(loaded.ok);
    std::string layer_json, history_json;
    int saves = 0;
    ThemeStarUiLayer layer(
        UiPlace{"studio", "the store's client.ui_layer"},
        [&](const std::string& fn, const std::string& args, std::string& out, std::string& error) {
            return star.call_into("theme.star", fn, args, out, error);
        },
        [&](std::string& l, std::string& h, std::string&) {
            l = layer_json;
            h = history_json;
            return true;
        },
        [&](const std::string& l, const std::string& h, std::string&) {
            ++saves;
            layer_json = l;
            history_json = h;
            return true;
        },
        [] { return std::uint64_t{1765791000000}; });
    McpServer srv = make_server(&layer);
    bool err = false;

    // A locked rule is refused, named, and nothing is kept.
    std::string t = text_of(
        call_tool(srv, emma(), 80, R"({"action":"set","key":"overlay_hotkey","value":"F1","who":"Glenn"})"), err);
    CHECK(err);
    CHECK(has(t, "keeps the last good settings") && has(t, "overlay_hotkey"));
    CHECK(saves == 0);
    // An invalid value is refused by the merged-theme check.
    t = text_of(call_tool(srv, emma(), 81, R"({"action":"set","key":"overlay_opacity","value":"0.05","who":"Glenn"})"),
                err);
    CHECK(err);
    CHECK(has(t, "overlay_opacity out of range"));
    CHECK(saves == 0);

    // A good change is kept, with who, which AI and when.
    t = text_of(
        call_tool(srv, emma(), 82, R"({"action":"set","key":"tab_style.selected_opacity","value":"0.75","who":"Glenn"})"),
        err);
    if (err) std::fprintf(stderr, "  set answered: %s\n", t.c_str());
    CHECK(!err);
    CHECK(has(t, "tab_style.selected_opacity: the shipped default -> 0.75."));
    CHECK(saves == 1);
    CHECK(has(layer_json, "\"selected_opacity\":0.75"));
    CHECK(has(history_json, "\"who\":\"Glenn\"") && has(history_json, "\"ai\":\"emma\"") &&
          has(history_json, "\"time\":\"2026-12-15T09:30:00Z\""));

    // show reads it back, and reads a locked rule with its reason.
    t = text_of(call_tool(srv, emma(), 83, R"({"action":"show","key":"tab_style.selected_opacity"})"), err);
    CHECK(!err && has(t, "\"value\":0.75") && has(t, "\"set_here\":true") && has(t, "\"locked\":null"));
    t = text_of(call_tool(srv, emma(), 84, R"({"action":"show","key":"overlay_hotkey"})"), err);
    CHECK(!err && has(t, "rescue hotkey is Command-Backquote"));
    t = text_of(call_tool(srv, emma(), 85, R"({"action":"history"})"), err);
    CHECK(!err && has(t, "\"op\":\"set\""));

    // undo takes it back.
    t = text_of(call_tool(srv, emma(), 86, R"({"action":"undo","who":"Glenn"})"), err);
    CHECK(!err);
    CHECK(has(t, "Undid change 0: tab_style.selected_opacity is the shipped default again."));
    CHECK(saves == 2);
    CHECK(layer_json == "{}");
    CHECK(history_json == "[]");
    t = text_of(call_tool(srv, emma(), 87, R"({"action":"undo","who":"Glenn"})"), err);
    CHECK(err && has(t, "history is empty"));
    CHECK(saves == 2);
}
#endif

}  // namespace

int main() {
    test_listed_with_v1_schema();
    test_no_window_is_refused_saying_so();
    test_v1_argument_checks_before_the_layer();
    test_request_carries_caller_time_and_value();
    test_refusal_keeps_the_last_good();
    test_policy_rule_blocks_before_the_layer();
#if defined(NEXUS_UI_TOOL_STARLARK)
    test_theme_star_is_the_validator();
#endif
    std::fprintf(stderr, "ui_tool_test: %d checks, %d failed\n", g_checks, g_failures);
    return (g_failures == 0 && g_checks > 0) ? 0 : 1;
}
