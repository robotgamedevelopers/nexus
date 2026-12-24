// nexus application, layer A7: nexus_ui (app/broker/ui_tool.h), ported from v1 src/server/ui_call.cpp. The tool is
// served on the MCP surface with v1's words; the AI is the bound caller, never an argument; a change needs who asked;
// with no window it is refused saying so; and, with the Starlark host built, the window's own validator
// (scripts/views/window_settings.star) decides every change: a locked rule is refused and nothing is kept, a good one is kept with
// who, which AI and when, and undo takes it back. No real time, sockets or network.
#include "app/broker/json.h"
#include "app/broker/mcp_server.h"
#include "app/broker/ui_tool.h"

#include <algorithm>
#include <array>
#include <filesystem>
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
    if (!parse_json(reply, doc, why, false, reply.size())) return "";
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
    UiPlace place() const override { return {"studio", "/home/person/.nexus/client"}; }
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
    FakeLayer layer;
    McpServer srv = make_server(&layer);
    bool found = false;
    for (const ToolSpec& t : srv.tools()) {
        if (t.name != "nexus_ui") continue;
        found = true;
        CHECK(has(t.description, "Use unset to restore a setting to its default, or undo to revert the last change."));
        CHECK(!has(t.description, "ui-layer.json"));
        const JsonValue* props = t.input_schema.find("properties");
        CHECK(props != nullptr && props->find("action") && props->find("key") && props->find("value") &&
              props->find("who"));
        CHECK(props != nullptr && props->find("ai") == nullptr);
    }
    CHECK(found);
}

void test_no_window_is_refused_saying_so() {
    McpServer srv = make_server(nullptr);
    for (const auto& tool : srv.tools()) CHECK(tool.name != "nexus_ui");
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
        {R"({"action":"set","key":"ui_colors.clock_ink","who":"Person"})", "set needs a value"},
        {R"({"action":"set","value":"1","who":"Person"})", "set needs the setting's key"},
        {R"({"action":"unset","who":"Person"})", "unset needs the setting's key"},
        {R"({"action":"undo","key":"tab_style","who":"Person"})", "undo takes no key"},
        {R"({"action":"history","key":"tab_style"})", "history takes no key"},
        {R"({"action":"edit"})", "Unknown action \"edit\": use show, set, unset, undo or history."},
        {R"({})", "Unknown action \"\": use show, set, unset, undo or history."},
        {R"({"action":"show","color":"red"})", "Unknown field \"color\"."},
        {R"({"action":"show","key":7})", "key is text."},
        {R"({"action":"show","key":null})", "key is text."},
        {R"({"action":"set","key":"overlay_opacity","value":null,"who":"Person"})", "value is text."},
        {R"({"action":"undo","who":null})", "who is text."},
    };
    int id = 10;
    for (const Case& c : cases) {
        bool err = false;
        const std::string t = text_of(call_tool(srv, emma(), ++id, c.args), err);
        CHECK(err);
        if (!has(t, c.says)) std::fprintf(stderr, "  case %s answered: %s\n", c.args, t.c_str());
        CHECK(has(t, c.says));
    }
    // The schema's limits, enforced: key and who 256 bytes, value 16384.
    const std::string k257(257, 'k'), w257(257, 'w'), v16385(16385, 'v');
    const std::pair<std::string, std::string> limits[] = {
        {R"({"action":"show","key":")" + k257 + R"("})", "key is 257 bytes; at most 256."},
        {R"({"action":"undo","who":")" + w257 + R"("})", "who is 257 bytes; at most 256."},
        {R"({"action":"set","key":"ui_colors.clock_ink","who":"Person","value":")" + v16385 + R"("})",
         "value is 16385 bytes; at most 16384."},
    };
    for (const auto& [args, says] : limits) {
        bool lerr = false;
        const std::string t = text_of(call_tool(srv, emma(), ++id, args), lerr);
        CHECK(lerr);
        CHECK(t == says);
    }
    CHECK(layer.requests.empty());
    {
        bool lerr = false;
        (void)text_of(call_tool(srv, emma(), ++id, R"({"action":"show","key":")" + std::string(256, 'k') + R"("})"), lerr);
        CHECK(!lerr);  // 256 bytes is within the limit and reaches the layer
        layer.requests.clear();
    }
    // The AI is the server-bound caller: naming one is refused before any tool runs.
    bool err = false;
    (void)text_of(call_tool(srv, emma(), 40, R"({"action":"undo","who":"Person","ai":"muse"})"), err);
    CHECK(err);
    CHECK(layer.requests.empty());
}

void test_request_carries_caller_time_and_value() {
    FakeLayer layer;
    McpServer srv = make_server(&layer);
    bool err = false;
    const std::string t = text_of(
        call_tool(srv, emma(), 50, R"({"action":"set","key":"ui_flags.mac_mode","value":"false","who":"Person"})"), err);
    CHECK(!err);
    CHECK(has(t, "The window on studio (/home/person/.nexus/client): {\"ok\":true"));
    CHECK(layer.requests.size() == 1);
    JsonValue req;
    std::string why;
    CHECK(!layer.requests.empty() && parse_json(layer.requests[0], req, why));
    std::string s;
    CHECK(req.get_string("verb", s) && s == "set");
    CHECK(req.get_string("ai", s) && s == "emma");
    CHECK(req.get_string("who", s) && s == "Person");
    CHECK(req.get_string("time", s) && s == "2026-12-15T09:30:00Z");
    const JsonValue* v = req.find("value");
    CHECK(v != nullptr && v->is_bool() && !v->bool_val);  // JSON when it parses as JSON

    (void)call_tool(srv, emma(), 51, R"({"action":"set","key":"theme_mode","value":"high_contrast","who":"Person"})");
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
        call_tool(srv, emma(), 60, R"({"action":"set","key":"overlay_hotkey","value":"F1","who":"Person"})"), err);
    CHECK(err);
    CHECK(has(t, "nexus_ui refused on studio; the window keeps the last good settings: locked setting 'overlay_hotkey'"));

    layer.answer = "not json";
    (void)text_of(call_tool(srv, emma(), 61, R"({"action":"history"})"), err);
    CHECK(err);
}

void test_missing_lock_decision_refuses_changes() {
    bool saved = false;
    ThemeStarUiLayer layer(
        {"studio", "test"},
        [](const std::string& fn, const std::string&, std::string& result, std::string&) {
            if (fn == "check_locked") result = "{}";
            else if (fn == "window_applies") result = R"({"applies":true})";
            else result = R"({"ok":true})";
            return true;
        },
        [](std::string&, bool& le, std::string&, bool& he, std::string&) {
            le = he = false;
            return true;
        },
        [&saved](const std::string&, const std::string&, std::string&) {
            saved = true;
            return true;
        });
    McpServer srv = make_server(&layer);
    bool err = false;
    const auto t = text_of(call_tool(srv, emma(), 69,
        R"({"action":"set","key":"overlay_hotkey","value":"F1","who":"Person"})"), err);
    CHECK(err && has(t, "gave no lock decision") && !saved);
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

// Every view module of the repository, as the engine loads them.
std::vector<nexus::starlark::ModuleSource> view_modules() {
    std::vector<nexus::starlark::ModuleSource> modules;
    for (const auto& entry : std::filesystem::directory_iterator(NEXUS_UI_VIEWS)) {
        if (entry.path().extension() == ".star") {
            modules.push_back({"scripts/views/" + entry.path().filename().string(), read_file(entry.path().string().c_str())});
        }
    }
    return modules;
}

// The whole path: MCP call -> handle_ui -> ThemeStarUiLayer -> the real scripts/views/window_settings.star, over an in-memory store.
struct MemStore {
    std::string layer, history;
    bool layer_exists = false, history_exists = false;
    int saves = 0;
};

ThemeStarUiLayer make_layer(nexus::starlark::StarlarkHost& star, MemStore& mem) {
    return ThemeStarUiLayer(
        UiPlace{"studio", "the store's client.ui_layer"},
        [&star](const std::string& fn, const std::string& args, std::string& out, std::string& error) {
            return star.call_into("scripts/views/window_settings.star", fn, args, out, error);
        },
        [&mem](std::string& l, bool& le, std::string& h, bool& he, std::string&) {
            l = mem.layer;
            le = mem.layer_exists;
            h = mem.history;
            he = mem.history_exists;
            return true;
        },
        [&mem](const std::string& l, const std::string& h, std::string&) {
            ++mem.saves;
            mem.layer = l;
            mem.history = h;
            mem.layer_exists = mem.history_exists = true;
            return true;
        });
}

void test_the_windows_rules_are_the_validator() {
    nexus::starlark::CapabilityHost caps;
    nexus::starlark::StarlarkHost star(caps);
    // A probe module reads theme.star's own lists, so the mirrored ones cannot drift from it.
    auto modules = view_modules();
    modules.push_back({"probe.star", "load(\"scripts/views/theme.star\", \"ALLOWED_ROOT_KEYS\", \"LOCKED_KEYS\")\n"
                                     "def roots():\n    return ALLOWED_ROOT_KEYS\n"
                                     "def locked():\n    return [[k, v] for k, v in LOCKED_KEYS.items()]\n"});
    const auto loaded = star.load_modules(modules);
    CHECK(loaded.ok);
    {
        std::string out, err;
        JsonValue roots, locked;
        std::string why;
        CHECK(star.call_into("probe.star", "roots", "[]", out, err) && parse_json(out, roots, why));
        std::vector<std::string> want;
        for (const auto& r : roots.array_val) want.push_back(r.string_val);
        CHECK(want == theme_star_settable_roots());
        CHECK(star.call_into("probe.star", "locked", "[]", out, err) && parse_json(out, locked, why));
        std::vector<std::pair<std::string, std::string>> want_locked;
        for (const auto& p : locked.array_val) want_locked.emplace_back(p.array_val[0].string_val, p.array_val[1].string_val);
        CHECK(want_locked == theme_star_locked_rules());
    }
    MemStore mem;
    ThemeStarUiLayer layer = make_layer(star, mem);
    McpServer srv = make_server(&layer);
    bool err = false;
    const std::string pre = "The window on studio (the store's client.ui_layer): ";

    // A locked rule is refused in v1's words, and nothing is kept.
    std::string t = text_of(
        call_tool(srv, emma(), 80, R"({"action":"set","key":"overlay_hotkey","value":"F1","who":"Person"})"), err);
    CHECK(err);
    CHECK(has(t, "keeps the last good settings: overlay_hotkey is locked: the hotkey is Command-backtick (AGENTS.md, \"Launch and the overlay\"). Only the "
                 "owner changes a locked rule."));
    t = text_of(call_tool(srv, emma(), 81, R"({"action":"set","key":"ui_flags","value":"{}","who":"Person"})"), err);
    CHECK(err && has(t, "ui_flags holds ui_flags.overlay_accessory, which is locked"));
    t = text_of(call_tool(srv, emma(), 181, R"({"action":"set","key":"dashboards","value":"[]","who":"Person"})"), err);
    CHECK(err && has(t, "dashboards is locked: dashboard scripts and styles belong to the trusted client profile "
                        "(docs/ui-configuration.md)"));
    t = text_of(call_tool(srv, emma(), 182, R"({"action":"unset","key":"ui_keys.rescue","who":"Person"})"), err);
    CHECK(err && has(t, "ui_keys.rescue is locked: rescue chord cannot be rebound"));
    // The 63 names, written out. Dropping one from theme.star and from theme_star_settable_roots() still fails here.
    static const char* const kAcceptedRoots[] = {
        "account_auto_label",
        "account_menu",
        "account_picker_keys",
        "account_picker_shortcuts",
        "account_shortcuts",
        "account_switch_keys",
        "centered_account_menu",
        "clear_draft_keys",
        "client_lock",
        "clock",
        "close_session",
        "command_help",
        "copy_message_keys",
        "dashboards",
        "find_bar_keys",
        "find_keys",
        "help",
        "hide_mode_keys",
        "hide_when_apps_open",
        "hold_on_enter",
        "limit_choice_keys",
        "lock_idle_minutes",
        "message_card",
        "modals",
        "model_effort_keys",
        "notification_quiet_ais",
        "output_selection_keys",
        "overlay_hotkey",
        "overlay_opacity",
        "phone",
        "prompt_commands",
        "prompt_selection_shortcuts",
        "prompt_style",
        "quote_style",
        "reload_dashboard_keys",
        "reorder_tabs",
        "repeating_keys",
        "rescue_chord",
        "session_menu_passes",
        "show_tabs",
        "sign_in_on_select",
        "sounds",
        "tab_groups",
        "tab_labels",
        "tab_navigation",
        "tab_navigation_wrap",
        "tab_reorder",
        "tab_style",
        "tab_types",
        "terminal_undo_close_kept",
        "terminal_undo_close_seconds",
        "theme_mode",
        "transcript_scroll_keys",
        "transcript_style",
        "ui_colors",
        "ui_flags",
        "ui_fonts",
        "ui_keys",
        "ui_palette",
        "ui_scroll",
        "ui_style",
        "ui_text",
        "window_keys",
    };
    std::vector<std::string> pinned;
    for (const char* name : kAcceptedRoots) pinned.emplace_back(name);
    std::vector<std::string> roots = theme_star_settable_roots();
    std::sort(roots.begin(), roots.end());
    CHECK(pinned.size() == 63 && roots == pinned);
    std::string v2Roots;
    for (const std::string& r : pinned) v2Roots += (v2Roots.empty() ? "" : ", ") + r;
    const std::string refusal = "nexus_ui refused on studio; the window keeps the last good settings: ";
    const std::string unknown = " is not a setting of the window. The window's settings are: " + v2Roots;
    t = text_of(call_tool(srv, emma(), 82, R"({"action":"set","key":"take_queue.join","value":"1","who":"Person"})"), err);
    CHECK(err && t == refusal + "\"take_queue\"" + unknown);
    t = text_of(call_tool(srv, emma(), 184, R"({"action":"show","key":"take_queue"})"), err);
    CHECK(err && t == refusal + "\"take_queue\"" + unknown);
    t = text_of(call_tool(srv, emma(), 185, R"({"action":"set","key":"process_wall","value":"{}","who":"Person"})"), err);
    CHECK(err && t == refusal + "\"process_wall\"" + unknown);
    int show_id = 186;
    for (const std::string key : {"transcript_style.scanner_motion", "ui_colors.no_such_ink"}) {
        t = text_of(call_tool(srv, emma(), show_id++, R"({"action":"show","key":")" + key + R"("})"), err);
        CHECK(!err && t == pre + R"({"ok":true,"show":{"key":")" + key +
            R"json(","locked":null,"note":"not in the config: the window's rules (scripts/views/theme.star) give its default"}})json");
    }

    // A migrated key shows its shipped default.
    t = text_of(call_tool(srv, emma(), 188, R"({"action":"show","key":"sounds.tab"})"), err);
    CHECK(!err);
    CHECK(t == pre + R"({"ok":true,"show":{"effective":"select","key":"sounds.tab","locked":null,"shipped":"select"}})");
    // Set is taken for a cue v1 would take, and refused, with the reason, for one it would not (roadmap row 4.6).
    t = text_of(call_tool(srv, emma(), 189, R"({"action":"set","key":"sounds.tab","value":"ding","who":"Person"})"), err);
    CHECK(err && has(t, "the window refuses it: sounds.tab has a value the window cannot take. Nothing changed"));
    t = text_of(call_tool(srv, emma(), 190, R"({"action":"set","key":"sounds.send.gain","value":"2","who":"Person"})"), err);
    CHECK(err && has(t, "sounds.send has a value the window cannot take"));
    // A setting nothing in the window reads yet is refused by name, alone or in a section given whole; which those are is
    // app_window_settings_test's. A lock is said first.
    int unapplied_id = 1000;
    for (const auto& [key, value, why] : {
             std::array<const char*, 3>{"ui_style.zoom_max", "2", "v2's window does not apply ui_style.zoom_max yet."},
             std::array<const char*, 3>{"tab_types", "[]", "v2's window does not apply tab_types yet."},
             std::array<const char*, 3>{"prompt_style", "{\\\"fill\\\":\\\"#101010\\\",\\\"bold\\\":true}",
                                        "v2's window does not apply prompt_style.bold yet."},
             std::array<const char*, 3>{"ui_keys", "0", "ui_keys holds ui_keys.dismiss, which is locked: "}}) {
        t = text_of(call_tool(srv, emma(), unapplied_id++, std::string(R"({"action":"set","who":"Person","key":")") + key +
                                                               R"(","value":")" + value + "\"}"), err);
        CHECK(err && has(t, refusal + why));
    }
    CHECK(mem.saves == 0 && !mem.layer_exists);

    // The validator's refusal, v1's words around it.
    t = text_of(call_tool(srv, emma(), 83, R"({"action":"set","key":"tab_style.opacity","value":"1.5","who":"Person"})"),
                err);
    CHECK(err && has(t, "the window refuses it: tab_style has a value the window cannot take") &&
          has(t, "Nothing changed; the last good setting stays"));
    CHECK(mem.saves == 0 && !mem.layer_exists);

    t = text_of(call_tool(srv, emma(), 183,
        R"({"action":"set","key":"transcript_style.scanner_motion","value":"wobbly","who":"Person"})"), err);
    CHECK(err && has(t, "transcript_style.scanner_motion must be"));
    CHECK(mem.saves == 0 && !mem.layer_exists);

    // The session menu's settings apply, each with v1's range; a bad one is refused, so it never costs the window the
    // rest of the person's layer.
    int menu_id = 2000;
    for (const auto& [key, value, why] : {std::array<const char*, 3>{"account_menu.fill", "blue", "account_menu has a value the window cannot take"},
                                          std::array<const char*, 3>{"account_menu.row_height", "12", "account_menu has a value the window cannot take"},
                                          std::array<const char*, 3>{"session_menu_passes", "5", "session_menu_passes must be a list"}}) {
        t = text_of(call_tool(srv, emma(), menu_id++, std::string(R"({"action":"set","who":"Person","key":")") + key +
                                                     R"(","value":")" + value + "\"}"), err);
        CHECK(err && has(t, why));
    }
    CHECK(mem.saves == 0 && !mem.layer_exists);

    // A good change: v1's answer, number printed as 0.8, layer and log kept as v1 kept them.
    t = text_of(call_tool(srv, emma(), 84, R"({"action":"set","key":"tab_style.opacity","value":"0.8","who":"Person"})"),
                err);
    CHECK(!err);
    CHECK(t == pre + R"({"entry":{"after":0.8,"ai":"emma","key":"tab_style.opacity","n":0,"time":"2026-12-15T09:30:00Z",)"
                     R"("verb":"set","who":"Person"},"ok":true,"text":"tab_style.opacity: the shipped default -> 0.8."})");
    CHECK(mem.saves == 1);
    CHECK(mem.layer == "{\n  \"settings\": {\n    \"tab_style\": {\n      \"opacity\": 0.8\n    }\n  },\n  \"version\": 1\n}\n");
    CHECK(mem.history == R"({"after":0.8,"ai":"emma","key":"tab_style.opacity","n":0,"time":"2026-12-15T09:30:00Z",)"
                         R"("verb":"set","who":"Person"})" "\n");
    t = text_of(call_tool(srv, emma(), 85, R"({"action":"set","key":"tab_style.selected_opacity","value":"0.75","who":"Person"})"),
                err);
    CHECK(!err && has(t, "\"n\":1"));

    // show: v1's shape, a locked key's reason readable.
    t = text_of(call_tool(srv, emma(), 86, R"({"action":"show","key":"tab_style.opacity"})"), err);
    CHECK(!err);
    CHECK(t == pre + R"({"ok":true,"show":{"effective":0.8,"key":"tab_style.opacity","locked":null,"shipped":1,"yours":0.8}})");
    t = text_of(call_tool(srv, emma(), 87, R"({"action":"show","key":"overlay_hotkey"})"), err);
    CHECK(!err && has(t, R"("locked":"overlay_hotkey is locked: the hotkey is Command-backtick (AGENTS.md, \"Launch and the overlay\").)"));
    t = text_of(call_tool(srv, emma(), 88, R"({"action":"show"})"), err);
    CHECK(!err && has(t, R"("yours":{"tab_style":{"opacity":0.8,"selected_opacity":0.75}})") &&
          has(t, R"json({"key":"overlay_hotkey","why":"the hotkey is Command-backtick (AGENTS.md, \"Launch and the overlay\")"})json") && !has(t, "\"palette\""));

    // V2 keeps the fifteen v1 locks and adds eleven more. Check both visibility and enforcement.
    CHECK(theme_star_locked_rules().size() == 26);
    int id = 200;
    for (const auto& [key, reason] : theme_star_locked_rules()) {
        JsonValue rule = JsonValue::make_object();
        rule.set("key", JsonValue::make_string(key));
        rule.set("why", JsonValue::make_string(reason));
        CHECK(has(t, ui_json(rule)));
        const auto denied = text_of(call_tool(srv, emma(), ++id,
            R"({"action":"unset","who":"Person","key":")" + key + R"("})"), err);
        CHECK(err && has(denied, key + " is locked: ") && mem.saves == 2);
    }

    // undo: v1's walk-back, each undo logged and never itself undone.
    t = text_of(call_tool(srv, emma(), 89, R"({"action":"undo","who":"Person"})"), err);
    CHECK(!err && has(t, "Undid change 1: tab_style.selected_opacity is the shipped default again.") &&
          has(t, "\"undoes\":1") && has(t, "\"n\":2"));
    t = text_of(call_tool(srv, emma(), 90, R"({"action":"undo","who":"Person"})"), err);
    CHECK(!err && has(t, "Undid change 0: tab_style.opacity is the shipped default again.") && has(t, "\"before\":0.8"));
    CHECK(mem.layer == "{\n  \"settings\": {},\n  \"version\": 1\n}\n");
    t = text_of(call_tool(srv, emma(), 91, R"({"action":"undo","who":"Person"})"), err);
    CHECK(err && has(t, "the last good settings: there is nothing to undo"));
    CHECK(mem.saves == 4);
    t = text_of(call_tool(srv, emma(), 92, R"({"action":"history"})"), err);
    CHECK(!err && has(t, "\"undoes\":0"));

    // A damaged layer refuses every verb and is left as it is.
    mem.layer = "{\"version\":2,\"settings\":{}}\n";
    t = text_of(call_tool(srv, emma(), 93, R"({"action":"history"})"), err);
    CHECK(err && has(t, "ui-layer.json is version 2; this window reads version 1"));
    CHECK(mem.layer == "{\"version\":2,\"settings\":{}}\n");

    const std::string previous_history = mem.history;
    mem.layer = "{\"version\":1,\"settings\":null}\n";
    t = text_of(call_tool(srv, emma(), 94, R"({"action":"history"})"), err);
    CHECK(err && has(t, "ui-layer.json's settings must be an object"));
    CHECK(mem.layer == "{\"version\":1,\"settings\":null}\n" && mem.history == previous_history && mem.saves == 4);

    mem.layer = "{\"version\":1}\n";
    t = text_of(call_tool(srv, emma(), 95, R"({"action":"show","key":"tab_style.opacity"})"), err);
    CHECK(!err && t == pre + R"({"ok":true,"show":{"effective":1,"key":"tab_style.opacity","locked":null,"shipped":1}})");
    CHECK(mem.layer == "{\"version\":1}\n" && mem.history == previous_history && mem.saves == 4);

    t = text_of(call_tool(srv, emma(), 96, R"({"action":"set","key":"tab_style.opacity","value":"0.05","who":"Person"})"),
                err);
    CHECK(!err && has(t, R"("after":0.05)") && has(t, R"("n":4)"));
    t = text_of(call_tool(srv, emma(), 97, R"({"action":"show","key":"tab_style.opacity"})"), err);
    CHECK(!err && has(t, R"("effective":0.05)") && has(t, R"("yours":0.05)") && mem.saves == 5);

    t = text_of(call_tool(srv, emma(), 98, R"({"action":"set","key":"theme_mode","value":"high_contrast","who":"Person"})"),
                err);
    CHECK(!err && has(t, R"("after":"high_contrast")"));
    t = text_of(call_tool(srv, emma(), 99, R"({"action":"show","key":"ui_colors.background"})"), err);
    CHECK(!err && t == pre + R"({"ok":true,"show":{"effective":"#000000","key":"ui_colors.background",)"
                             R"("locked":null,"shipped":"#0c0f13"}})");

    // A layer the window cannot take, as one from elsewhere may be: nothing is set over it, as v1 checked the whole of it
    // each time, and it can be taken back from a piece at a time.
    mem.layer = "{\"settings\":{\"sounds\":{\"tab\":\"ding\"},\"message_card\":{\"radius\":65}},\"version\":1}\n";
    const int saved = mem.saves;
    t = text_of(call_tool(srv, emma(), 330, R"({"action":"set","key":"tab_style.opacity","value":"0.8","who":"Person"})"), err);
    CHECK(err && has(t, "the window refuses it: sounds.tab has a value the window cannot take") && mem.saves == saved);
    t = text_of(call_tool(srv, emma(), 331, R"({"action":"show","key":"sounds.tab"})"), err);
    CHECK(!err && has(t, R"("yours":"ding")"));
    t = text_of(call_tool(srv, emma(), 332, R"({"action":"unset","key":"sounds.tab","who":"Person"})"), err);
    CHECK(!err && mem.saves == saved + 1);
    t = text_of(call_tool(srv, emma(), 333, R"({"action":"unset","key":"message_card.radius","who":"Person"})"), err);
    CHECK(!err && mem.saves == saved + 2);
    // One that fits is never taken back to one that does not.
    mem.layer = "{\"settings\":{\"sounds\":{\"mine\":{\"gain\":0.1},\"tab\":\"mine\"}},\"version\":1}\n";
    t = text_of(call_tool(srv, emma(), 334, R"({"action":"unset","key":"sounds.mine","who":"Person"})"), err);
    CHECK(err && has(t, "sounds.tab has a value the window cannot take") && mem.saves == saved + 2);

    // A write to one key keeps settings the person already had (the half of row 4.16 this test can prove).
    mem.layer = "{\n  \"settings\": {\n    \"sounds\": {\n      \"tab\": \"send\"\n    },\n    \"ui_colors\": {\n      \"clock_ink\": \"#ffffff\"\n    }\n  },\n  \"version\": 1\n}\n";
    mem.layer_exists = true;
    mem.history.clear();
    mem.history_exists = false;
    t = text_of(call_tool(srv, emma(), 320, R"({"action":"set","key":"tab_style.opacity","value":"0.8","who":"Person"})"), err);
    CHECK(!err && has(t, "tab_style.opacity: the shipped default -> 0.8."));
    CHECK(mem.layer == "{\n  \"settings\": {\n    \"sounds\": {\n      \"tab\": \"send\"\n    },\n    \"tab_style\": {\n      \"opacity\": 0.8\n    },\n    \"ui_colors\": {\n      \"clock_ink\": \"#ffffff\"\n    }\n  },\n  \"version\": 1\n}\n");
    t = text_of(call_tool(srv, emma(), 321, R"({"action":"show","key":"sounds.tab"})"), err);
    CHECK(!err && has(t, R"("key":"sounds.tab")") && has(t, R"("yours":"send")") && has(t, R"("effective":"send")"));
    t = text_of(call_tool(srv, emma(), 322, R"({"action":"show","key":"ui_colors.clock_ink"})"), err);
    CHECK(!err && has(t, R"("key":"ui_colors.clock_ink")") && has(t, R"("yours":"#ffffff")"));

    // Unset and undo of a v1-only key still change the stored layer.
    mem.layer = "{\n  \"settings\": {\n    \"sounds\": {\n      \"tab\": \"send\"\n    }\n  },\n  \"version\": 1\n}\n";
    mem.layer_exists = true;
    mem.history.clear();
    mem.history_exists = false;
    t = text_of(call_tool(srv, emma(), 311, R"({"action":"unset","key":"sounds.tab","who":"Person"})"), err);
    CHECK(!err && has(t, R"(sounds.tab: \"send\" -> the shipped default.)"));
    CHECK(mem.layer == "{\n  \"settings\": {},\n  \"version\": 1\n}\n");

    mem.layer = "{\n  \"settings\": {\n    \"sounds\": {\n      \"tab\": \"send\"\n    }\n  },\n  \"version\": 1\n}\n";
    mem.layer_exists = true;
    mem.history = "{\"after\":\"send\",\"ai\":\"emma\",\"key\":\"sounds.tab\",\"n\":0,"
                  "\"time\":\"2026-12-15T09:30:00Z\",\"verb\":\"set\",\"who\":\"Person\"}\n";
    mem.history_exists = true;
    t = text_of(call_tool(srv, emma(), 312, R"({"action":"undo","who":"Person"})"), err);
    CHECK(!err && has(t, "Undid change 0: sounds.tab is the shipped default again."));
    CHECK(mem.layer == "{\n  \"settings\": {},\n  \"version\": 1\n}\n");
    CHECK(has(mem.history, "\"verb\":\"undo\"") && has(mem.history, "\"key\":\"sounds.tab\""));
    // Undo on a root the frame does not apply restores the earlier value.
    mem.layer = "{\n  \"settings\": {\n    \"sounds\": {\n      \"tab\": \"send\"\n    }\n  },\n  \"version\": 1\n}\n";
    mem.layer_exists = true;
    mem.history = "{\"after\":\"send\",\"ai\":\"emma\",\"before\":\"chick\",\"key\":\"sounds.tab\",\"n\":0,\"time\":\"2026-12-15T09:30:00Z\",\"verb\":\"set\",\"who\":\"Person\"}\n";
    mem.history_exists = true;
    t = text_of(call_tool(srv, emma(), 313, "{\"action\":\"undo\",\"who\":\"Person\"}"), err);
    CHECK(!err && has(t, R"(Undid change 0: sounds.tab is \"chick\" again.)"));
    CHECK(mem.layer == "{\n  \"settings\": {\n    \"sounds\": {\n      \"tab\": \"chick\"\n    }\n  },\n  \"version\": 1\n}\n");
    // A layer that fits is not broken by taking a value back: the cue "mine" goes only when nothing names it.
    const std::string mine = "{\n  \"settings\": {\n    \"sounds\": {\n      \"mine\": {\n        \"gain\": 0.1\n      },\n"
                             "      \"tab\": \"mine\"\n    }\n  },\n  \"version\": 1\n}\n";
    mem.layer = mine;
    mem.history = "{\"after\":{\"gain\":0.1},\"ai\":\"emma\",\"key\":\"sounds.mine\",\"n\":0,"
                  "\"time\":\"2026-12-15T09:30:00Z\",\"verb\":\"set\",\"who\":\"Person\"}\n";
    const std::string kept = "sounds.tab has a value the window cannot take";
    t = text_of(call_tool(srv, emma(), 314, R"({"action":"unset","key":"sounds.mine","who":"Person"})"), err);
    CHECK(err && has(t, kept) && mem.layer == mine);
    t = text_of(call_tool(srv, emma(), 315, R"({"action":"undo","who":"Person"})"), err);
    CHECK(err && has(t, kept) && mem.layer == mine);
}

// The refusal of what nothing in the window reads, from the rules themselves.
void test_not_yet() {
    nexus::starlark::CapabilityHost caps;
    nexus::starlark::StarlarkHost star(caps);
    CHECK(star.load_modules(view_modules()).ok);
    MemStore mem;
    ThemeStarUiLayer layer = make_layer(star, mem);
    McpServer srv = make_server(&layer);
    bool err = false;
    const auto said = text_of(call_tool(srv, emma(), 400, R"({"action":"set","key":"overlay_opacity","value":"0.8","who":"Person"})"), err);
    CHECK(err && said == "nexus_ui refused on studio; the window keeps the last good settings: "
                         "v2's window does not apply overlay_opacity yet.");
    CHECK(mem.saves == 0 && !mem.layer_exists);
    for (const auto& [args, want] : {
             std::array<const char*, 2>{R"(["window_keys",{"Command+J":"new_session"}])", "v2's window does not apply window_keys new_session yet."},
             std::array<const char*, 2>{R"(["limit_choice_keys",{}])", "v2's window does not apply limit_choice_keys yet."}}) {
        std::string out, error;
        CHECK(star.call_into("scripts/views/window_settings.star", "window_applies", args, out, error) && has(out, want));
    }
}

// A check that is broken takes nothing, not even back.
void test_a_broken_check_takes_nothing_back() {
    int saves = 0;
    ThemeStarUiLayer layer(
        {"studio", "test"},
        [](const std::string& fn, const std::string&, std::string& result, std::string& error) {
            if (fn == "check_layer") {
                error = "window_settings.star:1: fail";
                return false;
            }
            result = R"({"ok":true,"applies":true})";
            return true;
        },
        [](std::string& l, bool& le, std::string& h, bool& he, std::string&) {
            l = R"({"settings":{"sounds":{"tab":"send"}},"version":1})";
            h = R"({"after":"send","ai":"emma","before":"nonsense","key":"sounds.tab","n":0,"time":"t","verb":"set","who":"p"})" "\n";
            le = he = true;
            return true;
        },
        [&saves](const std::string&, const std::string&, std::string&) { return ++saves > 0; });
    for (const char* request : {R"({"verb":"undo","who":"p","ai":"a","time":"t"})",
                                R"({"verb":"unset","key":"sounds.tab","who":"p","ai":"a","time":"t"})"}) {
        CHECK(has(layer.call(request), "the window's settings cannot be checked"));
    }
    CHECK(saves == 0);
}

// v1.0.80 accepts ui_fonts.mono in the client layer. No system font lookup is needed here.
void test_set_mono_font() {
    nexus::starlark::CapabilityHost caps;
    nexus::starlark::StarlarkHost star(caps);
    CHECK(star.load_modules(view_modules()).ok);
    MemStore mem;
    ThemeStarUiLayer layer = make_layer(star, mem);
    McpServer srv = make_server(&layer);
    bool err = false;
    const auto reply = text_of(call_tool(srv, emma(), 200,
        R"({"action":"set","key":"ui_fonts.mono","value":"Menlo","who":"tester"})"), err);
    if (err) std::fprintf(stderr, "ui_fonts.mono: %s\n", reply.c_str());
    CHECK(!err && mem.saves == 1);
    JsonValue saved;
    std::string why, mono;
    const auto* settings = parse_json(mem.layer, saved, why) ? saved.find("settings") : nullptr;
    const auto* fonts = settings ? settings->find("ui_fonts") : nullptr;
    CHECK(fonts && fonts->get_string("mono", mono) && mono == "Menlo");
}

void test_large_history_is_returned_without_saving() {
    nexus::starlark::CapabilityHost caps;
    nexus::starlark::StarlarkHost star(caps);
    MemStore mem;
    mem.history_exists = true;
    const std::string fields = R"({"after":0.8,"ai":"emma","key":"overlay_opacity","time":"2026-12-15T09:30:00Z",)"
                               R"("verb":"set","who":"Person","n":)";
    constexpr std::size_t count = 10000;
    for (std::size_t i = 0; i < count; ++i) mem.history += fields + std::to_string(i) + "}\n";
    const std::string previous_history = mem.history;
    CHECK(previous_history.size() > 1024u * 1024u);

    ThemeStarUiLayer layer = make_layer(star, mem);
    McpServer srv = make_server(&layer);
    bool err = false;
    const std::string t = text_of(call_tool(srv, emma(), 100, R"({"action":"history"})"), err);
    const auto json_start = t.find(": {");
    CHECK(!err && json_start != std::string::npos);
    if (json_start != std::string::npos) {
        const std::string payload = t.substr(json_start + 2);
        JsonValue result;
        std::string why;
        CHECK(parse_json(payload, result, why, false, payload.size()));
        const JsonValue* history = result.find("history");
        CHECK(history != nullptr && history->is_array() && history->array_val.size() == count);
        if (history != nullptr && history->is_array() && history->array_val.size() == count) {
            const auto* first = history->array_val.front().find("n");
            const auto* last = history->array_val.back().find("n");
            CHECK(first != nullptr && first->is_int() && first->int_val == 0);
            CHECK(last != nullptr && last->is_int() && last->int_val == static_cast<std::int64_t>(count) - 1);
        }
    }
    CHECK(mem.history_exists && mem.history == previous_history && !mem.layer_exists && mem.saves == 0);
}

#endif

// The writer: v1's numbers and key order.
void test_ui_json_numbers() {
    JsonValue v;
    std::string why;
    CHECK(parse_json(R"({"b":0.8,"a":[1,1.0,0.1,1e300,-2.5],"c":"x\"y"})", v, why));
    CHECK(ui_json(v) == R"({"a":[1,1.0,0.1,1e+300,-2.5],"b":0.8,"c":"x\"y"})");
}

}  // namespace

int main() {
    test_listed_with_v1_schema();
    test_no_window_is_refused_saying_so();
    test_v1_argument_checks_before_the_layer();
    test_request_carries_caller_time_and_value();
    test_refusal_keeps_the_last_good();
    test_missing_lock_decision_refuses_changes();
    test_policy_rule_blocks_before_the_layer();
#if defined(NEXUS_UI_TOOL_STARLARK)
    test_the_windows_rules_are_the_validator();
    test_set_mono_font();
    test_not_yet();
    test_a_broken_check_takes_nothing_back();
    test_large_history_is_returned_without_saving();
#endif
    test_ui_json_numbers();
    std::fprintf(stderr, "ui_tool_test: %d checks, %d failed\n", g_checks, g_failures);
    return (g_failures == 0 && g_checks > 0) ? 0 : 1;
}
