// v1 parity, PORTS row 38 (v1 1.0.67, PR #1322): each session-menu dot is drawn in its session's cursor colour:
// the scanner's blue at work (busy or in its tools), the cursor's red when down or idle and exhausted, grey otherwise (stopped, link lost, no
// state held). Fixture: tests/fixtures/v1-parity/row-38/cases.json (README cites main 01058c7a's source lines).
//
// Drives v2's home for the row, scripts/views/workspace.star render_workspace, through the views host, with the session
// menu open on an AI tab, and reads each row's dot colour from the rendered tree.
//
// The v2 session-menu contract:
//   state.tabs        [{"id": <ai>, "kind": "ai", "name": <Ai>, "surface_id": ""}], state.active_tab = <ai>
//   state.tab_menus   {<ai>: "session_menu"}
//   state.link        "connected" | "lost"
//   state.sessions    {<ai>: [{"id", "label", "activity" (idle|busy|working|down|null), "credits_out", "shown"}]}
//   output            a node keyed "ws.session_menu.dot.<id>" (key at the node or in its props) with its colour in
//                     color | fill | background | ink, as "#rrggbb[aa]" or "oklch(L C H)".

#include "views_host.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

namespace {

using namespace nexus::views;
using detail::JsonArray;
using detail::JsonObject;
using detail::JsonValue;
namespace fs = std::filesystem;

int g_failures = 0;

void fail(const std::string& msg) {
    std::cerr << "FAIL: " << msg << "\n";
    ++g_failures;
}

std::string quote(const std::string& s) {
    std::string out = "\"";
    for (char c : s) {
        if (c == '"' || c == '\\') out += '\\';
        out += c;
    }
    return out + "\"";
}

std::string dump(const JsonValue& v) {
    if (v.is_null()) return "null";
    if (v.is_bool()) return v.as_bool_or(false) ? "true" : "false";
    if (v.is_int()) return std::to_string(v.as_int_or(0));
    if (const auto* d = std::get_if<double>(&v.data)) {
        std::ostringstream os;
        os << *d;
        return os.str();
    }
    if (const auto* s = v.as_string()) return quote(*s);
    std::string out;
    if (const auto* a = v.as_array()) {
        out = "[";
        for (std::size_t i = 0; i < a->size(); ++i) out += (i ? "," : "") + dump((*a)[i]);
        return out + "]";
    }
    out = "{";
    bool first = true;
    for (const auto& [k, x] : *v.as_object()) {
        out += (first ? "" : ",") + quote(k) + ":" + dump(x);
        first = false;
    }
    return out + "}";
}

const JsonValue* field(const JsonValue& v, const std::string& name) {
    const auto* o = v.as_object();
    if (!o) return nullptr;
    auto it = o->find(name);
    return it == o->end() ? nullptr : &it->second;
}

std::string str(const JsonValue& v, const std::string& name) {
    const JsonValue* f = field(v, name);
    return f ? f->as_string_or("") : "";
}

struct Rgb {
    double r = 0, g = 0, b = 0;
};

bool parseHex(const std::string& s, Rgb& out) {
    if ((s.size() != 7 && s.size() != 9) || s[0] != '#') return false;
    auto byte = [&](std::size_t at) { return std::stoi(s.substr(at, 2), nullptr, 16) / 255.0; };
    out = {byte(1), byte(3), byte(5)};
    return true;
}

// OKLCH to sRGB, the conversion v1's cursorFill makes (prColorConvert), clamped per channel.
bool parseOklch(const std::string& s, Rgb& out) {
    double L = 0, C = 0, H = 0;
    if (std::sscanf(s.c_str(), "oklch(%lf %lf %lf)", &L, &C, &H) != 3) return false;
    const double rad = H * 3.14159265358979323846 / 180;
    const double a = C * std::cos(rad), b = C * std::sin(rad);
    const double l = std::pow(L + 0.3963377774 * a + 0.2158037573 * b, 3);
    const double m = std::pow(L - 0.1055613458 * a - 0.0638541728 * b, 3);
    const double q = std::pow(L - 0.0894841775 * a - 1.2914855480 * b, 3);
    auto enc = [](double x) {
        x = x <= 0.0031308 ? 12.92 * x : 1.055 * std::pow(x, 1 / 2.4) - 0.055;
        return std::clamp(x, 0.0, 1.0);
    };
    out = {enc(4.0767416621 * l - 3.3077115913 * m + 0.2309699292 * q),
           enc(-1.2684380046 * l + 2.6097574011 * m - 0.3413193965 * q),
           enc(-0.0041960863 * l - 0.7034186147 * m + 1.7076147010 * q)};
    return true;
}

bool parseColour(const std::string& s, Rgb& out) { return parseHex(s, out) || parseOklch(s, out); }

bool same(const Rgb& a, const Rgb& b, double tol) {
    return std::fabs(a.r - b.r) < tol && std::fabs(a.g - b.g) < tol && std::fabs(a.b - b.b) < tol;
}

// Count each dot once, whether its key lives on the node or in props.
void collectDotOrder(const JsonValue& v, std::vector<std::string>& order) {
    static const std::string prefix = "ws.session_menu.dot.";
    if (const auto* o = v.as_object()) {
        std::string key = str(v, "key");
        if (const auto* props = field(v, "props"); props && key.rfind(prefix, 0) != 0)
            key = str(*props, "key");
        if (key.rfind(prefix, 0) == 0) order.push_back(key.substr(prefix.size()));
        for (const auto& [k, x] : *o)
            if (k != "props") collectDotOrder(x, order);
    } else if (const auto* a = v.as_array()) {
        for (const auto& x : *a) collectDotOrder(x, order);
    }
}

const JsonValue* findKeyed(const JsonValue& v, const std::string& key) {
    if (const auto* o = v.as_object()) {
        if (str(v, "key") == key) return &v;
        if (const JsonValue* p = field(v, "props"); p && str(*p, "key") == key) return &v;
        for (const auto& [k, x] : *o)
            if (const JsonValue* hit = findKeyed(x, key)) return hit;
    } else if (const auto* a = v.as_array()) {
        for (const auto& x : *a)
            if (const JsonValue* hit = findKeyed(x, key)) return hit;
    }
    return nullptr;
}

std::string dotColour(const JsonValue& node) {
    for (const JsonValue* where : {&node, field(node, "props")}) {
        if (!where) continue;
        for (const char* name : {"color", "fill", "background", "ink"}) {
            const std::string c = str(*where, name);
            if (!c.empty()) return c;
        }
    }
    return "";
}

std::string readFile(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    std::ostringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

void runCase(const ViewsHost& host, const JsonValue& fixture, const JsonValue& c) {
    const std::string name = str(c, "name");
    const std::string ai = str(c, "ai");
    const double tol = [&] {
        const JsonValue* t = field(fixture, "tolerance");
        if (const auto* d = t ? std::get_if<double>(&t->data) : nullptr) return *d;
        return 0.01;
    }();
    const JsonValue& defaults = *field(fixture, "defaults_dark");
    Rgb blue{}, grey{}, red{};
    parseColour(str(c, "blue_override").empty() ? str(defaults, "blue") : str(c, "blue_override"), blue);
    parseColour(str(defaults, "grey"), grey);
    parseColour(str(defaults, "red"), red);

    JsonObject tab{{"id", JsonValue(ai)}, {"kind", JsonValue("ai")}, {"name", JsonValue(ai)},
                   {"surface_id", JsonValue("")}};
    JsonObject state{
        {"tabs", JsonValue(JsonArray{JsonValue(tab)})},
        {"active_tab", JsonValue(ai)},
        {"tab_menus", JsonValue(JsonObject{{ai, JsonValue("session_menu")}})},
        {"link", JsonValue(str(c, "link"))},
        {"sessions", JsonValue(JsonObject{{ai, *field(c, "rows")}})},
    };
    const JsonValue* layer = field(c, "theme_layer");
    const std::string args = "[" + dump(JsonValue(state)) + ",[],false,\"\"," + (layer ? dump(*layer) : "{}") + "]";
    CallOutcome out = host.call("scripts/views/workspace.star", "render_workspace", args);
    if (!out.ok) {
        fail(name + ": render_workspace failed: " + out.error);
        return;
    }
    JsonValue tree;
    std::string err;
    if (!detail::parse_json(out.result_json, tree, err)) {
        fail(name + ": render_workspace result is not JSON: " + err);
        return;
    }
    std::vector<std::string> actualOrder, expectedOrder;
    collectDotOrder(tree, actualOrder);
    for (const auto& id : *field(c, "expect_order")->as_array())
        expectedOrder.push_back(std::to_string(id.as_int_or(0)));
    if (actualOrder != expectedOrder) {
        std::string got;
        for (const auto& id : actualOrder) got += (got.empty() ? "" : ",") + id;
        fail(name + ": expected dot order " + dump(*field(c, "expect_order")) + ", got [" + got + "]");
    }
    for (const auto& [id, want] : *field(c, "expect")->as_object()) {
        const std::string key = "ws.session_menu.dot." + id;
        const std::string what = name + " row " + id + " (" + str(want, "cursor") + ")";
        const JsonValue* dot = findKeyed(tree, key);
        if (!dot) {
            fail(what + ": no node keyed " + key + " in the open session menu");
            continue;
        }
        Rgb got{};
        const std::string text = dotColour(*dot);
        if (!parseColour(text, got)) {
            fail(what + ": dot colour unreadable: '" + text + "'");
            continue;
        }
        // Keep the v1.0.67 archive intact. The current exhaustion rule supersedes
        // only its connected idle light. test_session_menu_exhaustion covers precedence.
        std::string kind = str(want, "dot");
        for (const auto& row : *field(c, "rows")->as_array()) {
            if (std::to_string(field(row, "id")->as_int_or(0)) == id &&
                str(c, "link") == "connected" && str(row, "activity") == "idle" &&
                field(row, "credits_out")->as_bool_or(false)) {
                if (kind != "grey") fail(what + ": recheck the archived idle-exhausted rule");
                kind = "red";
            }
        }
        const auto* props = field(*dot, "props");
        const auto look = kind == "blue" ? "pulse_blue" : kind;
        if (str(*dot, "type") != "cursor_pip" || !props || str(*props, "look") != look)
            fail(what + ": expected a cursor pip with look " + look);
        if (kind == "blue" && !same(got, blue, tol)) fail(what + ": want the scanner blue, got " + text);
        if (kind == "grey" && !same(got, grey, tol)) fail(what + ": want tab_style.ink grey, got " + text);
        if (kind == "red") {
            if (!(got.r > got.g + 0.2 && got.r > got.b + 0.2)) fail(what + ": want the cursor's red, got " + text);
            else if (!same(got, red, 0.02)) fail(what + ": red, but not cursor_down's default " + str(defaults, "red") + ": " + text);
        }
    }
}

} // namespace

int main(int argc, char** argv) {
    std::string root = ".";
    for (int i = 1; i + 1 < argc; ++i)
        if (std::string(argv[i]) == "--root") root = argv[i + 1];
    const fs::path cases = fs::path(root) / "tests/fixtures/v1-parity/row-38/cases.json";
    JsonValue fixture;
    std::string err;
    if (!detail::parse_json(readFile(cases), fixture, err)) {
        std::cerr << "FAIL: fixture " << cases << ": " << err << "\n";
        return 2;
    }
    ViewsHost host;
    CompileReport rep = host.load_from_directory(root, true);
    if (!rep.ok) {
        std::cerr << "FAIL: load views: " << rep.error << "\n";
        return 2;
    }
    const JsonArray& all = *field(fixture, "cases")->as_array();
    for (const auto& c : all) runCase(host, fixture, c);
    std::cout << (g_failures ? "FAIL" : "PASS") << ": v1 parity row 38, " << all.size() << " cases, " << g_failures
              << " failures\n";
    return g_failures ? 1 : 0;
}
