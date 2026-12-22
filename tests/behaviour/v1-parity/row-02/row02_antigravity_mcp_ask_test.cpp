// v1-parity acceptance, PORTS row 2 (v1.0.72, PR #1773): Antigravity's account settings ask, never deny, mcp(*), so
// agy 1.5.30+ asks nexus over ACP (session/request_permission) for every MCP call and nexus's own answer is the wall.
// Fixture: tests/fixtures/v1-parity/row-02/ (README cites main 01058c7a source lines for each case).
//
// Checks, in order:
//   A. render_antigravity_settings_json() equals v1's settings.json as JSON (settings.v1.json).
//   B. write_antigravity_room() writes that same settings.json under <home>/.gemini/antigravity-cli/.
//   C. agy's rule order (deny before ask) over the v2 rules gives each rule case its v1 verdict: every mcp(...) call
//      "ask", agy's own tools "deny".
//   D. nexus's answer to each recorded session/request_permission (v1 project_tools.permission) - only when v2 has
//      an answerer: build with -DROW02_ACP_PERMISSION_HEADER="<header>" declaring
//        nexus::app::drivers::JsonValue nexus::app::drivers::answer_acp_permission(
//            const JsonValue& params, std::string_view session, const std::vector<std::string>& tools);
//      Without it D reports MISSING and counts as a failure (v2 at 2542e007f has no ACP permission answerer).
#include "json.h"
#include "wall_spec.h"

#ifdef ROW02_ACP_PERMISSION_HEADER
#include ROW02_ACP_PERMISSION_HEADER
#endif

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <random>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#ifndef ROW02_FIXTURE_DIR
#error "ROW02_FIXTURE_DIR must name tests/fixtures/v1-parity/row-02"
#endif

using namespace nexus::app::drivers;
namespace fs = std::filesystem;

namespace {

int g_failures = 0;
int g_passes = 0;

void report(bool ok, const std::string& what, const std::string& detail = "") {
    std::printf("  %s %s%s%s\n", ok ? "PASS" : "FAIL", what.c_str(), detail.empty() ? "" : ": ", detail.c_str());
    if (ok) ++g_passes;
    else ++g_failures;
}

std::string read_file(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    std::ostringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

bool load_json(const fs::path& p, JsonValue& out) {
    const std::string text = read_file(p);
    if (text.empty()) return false;
    return parse_json(text, out).is_ok();
}

// agy's rule pattern: '*' is any run of characters, every other character itself (v1's test used fnmatchcase; the
// fixture's patterns hold no '?' or '[').
bool glob(std::string_view pat, std::string_view s) {
    std::size_t p = 0, i = 0, star = std::string_view::npos, mark = 0;
    while (i < s.size()) {
        if (p < pat.size() && pat[p] == '*') { star = p++; mark = i; }
        else if (p < pat.size() && pat[p] == s[i]) { ++p; ++i; }
        else if (star != std::string_view::npos) { p = star + 1; i = ++mark; }
        else return false;
    }
    while (p < pat.size() && pat[p] == '*') ++p;
    return p == pat.size();
}

bool rule_matches(std::string_view rule, std::string_view kind, std::string_view target) {
    if (rule.size() < kind.size() + 2 || rule.substr(0, kind.size()) != kind || rule[kind.size()] != '(' ||
        rule.back() != ')') {
        return false;
    }
    return glob(rule.substr(kind.size() + 1, rule.size() - kind.size() - 2), target);
}

bool any_match(const JsonValue* rules, std::string_view kind, std::string_view target) {
    if (!rules || !rules->as_array()) return false;
    for (const auto& r : *rules->as_array()) {
        if (r.as_string() && rule_matches(*r.as_string(), kind, target)) return true;
    }
    return false;
}

// What agy 1.5.30+ does with a call under the account rules: deny rules first, then ask, else its own default.
std::string verdict(const JsonValue& perms, std::string_view kind, std::string_view target) {
    if (any_match(perms.get("deny"), kind, target)) return "deny";
    if (any_match(perms.get("ask"), kind, target)) return "ask";
    return "default";
}

void check_settings_text(const JsonValue& expected) {
    JsonValue got;
    const std::string text = render_antigravity_settings_json();
    const bool parsed = parse_json(text, got).is_ok();
    report(parsed, "A0 render_antigravity_settings_json parses");
    report(!text.empty() && text.back() == '\n', "A1 settings.json ends with a newline (v1: json.dumps(...) + \"\\n\")");
    if (!parsed) return;
    report(got == expected, "A2 settings equal v1's (deny agy's own five tools, ask mcp(*), useG1Credits)",
           got == expected ? "" : "got " + got.dump());
    const JsonValue* perms = got.get("permissions");
    report(perms && !any_match(perms->get("deny"), "mcp", "nexus_project/project_shell"),
           "A3 no deny rule covers mcp(nexus_project/project_shell)");
    report(perms && perms->get("ask") && *perms->get("ask") == *expected.get("permissions")->get("ask"),
           "A4 ask is exactly [\"mcp(*)\"]");
    report(perms && perms->get("allow") == nullptr, "A5 no allow rules");
}

void check_room_file(const JsonValue& expected) {
    std::mt19937_64 rng{std::random_device{}()};
    const fs::path home = fs::temp_directory_path() / ("v1-parity-row02-" + std::to_string(rng()));
    fs::create_directories(home);
    AntigravityRoomConfig room;
    room.home_dir = home.string();
    room.project_dir = "/tmp/row02-example-project";
    room.instructions = "Example standing rule for row 2.";
    room.include_project_tools = true;
    const Status st = write_antigravity_room(room);
    report(st.is_ok(), "B0 write_antigravity_room succeeds");
    JsonValue got;
    const bool ok = st.is_ok() && load_json(home / ".gemini/antigravity-cli/settings.json", got);
    report(ok && got == expected, "B1 the room's .gemini/antigravity-cli/settings.json equals v1's",
           ok ? (got == expected ? "" : "got " + got.dump()) : "unreadable");
    std::error_code ec;
    fs::remove_all(home, ec);
}

void check_rule_cases(const JsonValue& cases) {
    JsonValue got;
    if (!parse_json(render_antigravity_settings_json(), got).is_ok() || !got.get("permissions")) {
        report(false, "C rule cases", "v2 settings unreadable");
        return;
    }
    const JsonValue& perms = *got.get("permissions");
    for (const auto& c : *cases.get("rule_cases")->as_array()) {
        const std::string kind = c.get_str("kind").value_or("");
        const std::string target = c.get_str("target").value_or("");
        const std::string want = c.get_str("expect").value_or("");
        const std::string have = verdict(perms, kind, target);
        report(have == want, "C " + kind + "(" + target + ") is " + want, have == want ? "" : "v2 gives " + have);
    }
}

void check_permission_cases(const JsonValue& cases) {
#ifdef ROW02_ACP_PERMISSION_HEADER
    for (const auto& c : *cases.get("permission_cases")->as_array()) {
        std::vector<std::string> tools;
        for (const auto& t : *c.get("tools")->as_array()) tools.push_back(*t.as_string());
        const JsonValue have = answer_acp_permission(*c.get("params"), c.get_str("session").value_or(""), tools);
        const JsonValue& want = *c.get("expect");
        report(have == want, "D " + c.get_str("id").value_or("?") + " -> " + want.dump(),
               have == want ? "" : "v2 gives " + have.dump());
    }
#else
    const std::size_t n = cases.get("permission_cases")->as_array()->size();
    std::printf("  MISSING D: v2 has no ACP session/request_permission answerer (v1 project_tools.permission); "
                "%zu cases not run\n", n);
    ++g_failures;
#endif
}

} // namespace

#include "../common/parity_line.h"
int main() {
    const fs::path dir = ROW02_FIXTURE_DIR;
    JsonValue settings_v1, cases;
    if (!load_json(dir / "settings.v1.json", settings_v1) || !load_json(dir / "cases.json", cases) ||
        !cases.get("rule_cases") || !cases.get("permission_cases")) {
        std::printf("FAIL: fixture unreadable under %s\n", dir.string().c_str());
        return 2;
    }
    std::printf("v1-parity row 2 (PR #1773): Antigravity asks nexus for every MCP call\n");
    check_settings_text(settings_v1);
    check_room_file(settings_v1);
    check_rule_cases(cases);
    check_permission_cases(cases);
    std::printf("%s: %d failure(s)\n", g_failures ? "FAIL" : "PASS", g_failures);
    parity_line("v1_parity_row02", g_passes, g_failures);
    return g_failures ? 1 : 0;
}
