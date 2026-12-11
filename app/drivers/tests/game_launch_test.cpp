// Unit tests of the game-only launch mode (game_launch.h): pure argv/env/file plans and the start-up tool check.
// No processes, sockets or clocks: write_game_files is exercised by app/embed's functional suite.

#include "game_launch.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

using namespace nexus::app::drivers;

namespace {

int g_failed = 0;

#define CHECK(cond)                                                                    \
    do {                                                                               \
        if (!(cond)) {                                                                 \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            ++g_failed;                                                                \
        }                                                                              \
    } while (0)

const std::string kBearer = "b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0";

GameLaunchOptions opts(Harness h) {
    GameLaunchOptions o;
    o.harness = h;
    o.binary = "/opt/stella/harness/cli";
    o.session_dir = "/var/stella/sessions/s1";
    o.mcp_url = "http://127.0.0.1:41234/mcp";
    o.mcp_bearer = kBearer;
    o.tools = {"get_unit", "list_zones"};
    o.model = "opus";
    o.effort = "high";
    o.system_prompt = "You command the fleet.";
    if (h == Harness::Claude) o.claude_token_fd = 3;
    o.base_env = {{"PATH", "/usr/bin:/bin"},
                  {"ANTHROPIC_API_KEY", "sk-should-go"},
                  {"OPENAI_API_KEY", "sk-should-go-too"},
                  {"SSH_AUTH_SOCK", "/tmp/agent"},
                  {"GITHUB_TOKEN", "ghp_should_go"}};
    return o;
}

bool has(const std::vector<std::string>& v, const std::string& s) { return std::find(v.begin(), v.end(), s) != v.end(); }

std::string after(const std::vector<std::string>& v, const std::string& flag) {
    for (std::size_t i = 0; i + 1 < v.size(); ++i) {
        if (v[i] == flag) return v[i + 1];
    }
    return "<absent>";
}

bool secret_free(const GameLaunchPlan& p) {
    for (const auto& a : p.spec.argv) {
        if (a.find(kBearer) != std::string::npos) return false;
    }
    for (const auto& [k, v] : p.spec.env) {
        if (k.find("KEY") != std::string::npos || k.find("TOKEN") != std::string::npos) {
            if (k != "CLAUDE_CODE_OAUTH_TOKEN_FILE_DESCRIPTOR" && k != "AGY_CLI_FORCE_FILE_TOKEN_STORAGE") return false;
        }
        if (v.find(kBearer) != std::string::npos || v.find("sk-") != std::string::npos) return false;
        if (k == "SSH_AUTH_SOCK") return false;
    }
    return true;
}

void test_claude_plan() {
    GameLaunchPlan p;
    CHECK(build_game_launch_plan(opts(Harness::Claude), p).is_ok());
    const auto& a = p.spec.argv;
    CHECK(a.front() == "/opt/stella/harness/cli");
    CHECK(after(a, "--tools").empty());
    CHECK(has(a, "--restricted"));
    CHECK(has(a, "--strict-mcp-config"));
    CHECK(has(a, "--disable-slash-commands"));
    CHECK(after(a, "--setting-sources").empty());
    CHECK(after(a, "--permission-mode") == "dontAsk");
    CHECK(after(a, "--permission-prompts") == "none");
    CHECK(after(a, "--allowedTools") == "mcp__game__get_unit,mcp__game__list_zones");
    CHECK(after(a, "--mcp-config") == "/var/stella/sessions/s1/home/game-mcp.json");
    CHECK(!has(a, "--bare")); // --bare reads only API keys, never OAuth
    CHECK(!has(a, "--dangerously-skip-permissions"));
    CHECK(p.spec.env.at("CLAUDE_CODE_OAUTH_TOKEN_FILE_DESCRIPTOR") == "3");
    CHECK(p.spec.env.at("HOME") == "/var/stella/sessions/s1/home");
    CHECK(p.spec.env.at("CLAUDE_CONFIG_DIR") == "/var/stella/sessions/s1/home/.claude");
    CHECK(p.spec.env.at("CLAUDE_CODE_DISABLE_NONESSENTIAL_TRAFFIC") == "1");
    CHECK(p.spec.env.at("CLAUDE_AGENT_SDK_DISABLE_BUILTIN_AGENTS") == "1");
    CHECK(p.spec.env.count("CLAUDE_CODE_DISABLE_EXPLORE_PLAN_AGENTS") == 0);
    CHECK(secret_free(p));
    CHECK(p.token_file.empty()); // claude's token goes by descriptor only
    CHECK(p.files.size() == 2);
    CHECK(p.files[0].content.find("\"Authorization\":\"Bearer " + kBearer + "\"") != std::string::npos);
    CHECK(after(a, "--settings") == "/var/stella/sessions/s1/home/game-settings.json");
    CHECK(p.files[1].content.find("\"cc-plugin-verbs@builtin\":false") != std::string::npos);
    CHECK(p.files[0].content.find("\"type\":\"http\"") != std::string::npos);
    CHECK((p.expected_tools == std::vector<std::string>{"mcp__game__get_unit", "mcp__game__list_zones"}));

    auto o = opts(Harness::Claude);
    o.claude_token_fd.reset();
    CHECK(!build_game_launch_plan(o, p).is_ok());
}

void test_codex_plan() {
    GameLaunchPlan p;
    CHECK(build_game_launch_plan(opts(Harness::Codex), p).is_ok());
    const auto& a = p.spec.argv;
    CHECK(a[1] == "app-server" && a[2] == "--stdio");
    CHECK(has(a, "--strict-config"));
    CHECK(has(a, "approval_policy=\"never\""));
    CHECK(has(a, "sandbox_mode=\"read-only\""));
    CHECK(has(a, "web_search=\"disabled\""));
    for (const char* f : {"shell_tool", "unified_exec", "apps", "plugins", "hooks", "browser_use", "computer_use",
                          "multi_agent", "memories", "view_image", "image_generation"}) {
        bool found = false;
        for (std::size_t i = 0; i + 1 < a.size(); ++i) found = found || (a[i] == "--disable" && a[i + 1] == f);
        CHECK(found);
    }
    CHECK(p.spec.env.at("CODEX_HOME") == "/var/stella/sessions/s1/home/.codex");
    CHECK(p.token_file == "home/.codex/auth.json");
    CHECK(secret_free(p));
    CHECK(p.files.size() == 1 && p.files[0].relpath == "home/.codex/config.toml");
    const auto& toml = p.files[0].content;
    CHECK(toml.find("[mcp_servers.game]") != std::string::npos);
    CHECK(toml.find("enabled_tools = [\"get_unit\", \"list_zones\"]") != std::string::npos);
    CHECK(toml.find("[mcp_servers.game.tools.list_zones]") != std::string::npos);
    CHECK(toml.find("\"Bearer " + kBearer + "\"") != std::string::npos);
    CHECK(toml.find("developer_instructions = \"You command the fleet.\"") != std::string::npos);
    CHECK(toml.find("[[skills.config]]\nname = \"skill-installer\"\nenabled = false") != std::string::npos);
    CHECK(!has(a, "-c") || after(a, "-c") != "");
}

void test_agy_plan() {
    GameLaunchPlan p;
    CHECK(build_game_launch_plan(opts(Harness::Antigravity), p).is_ok());
    const auto& a = p.spec.argv;
    CHECK(a[1] == "acp");
    CHECK(after(a, "--agent") == "game-ai");
    CHECK(has(a, "--sandbox") && has(a, "--disable-telemetry"));
    CHECK(!has(a, "--dangerously-skip-permissions"));
    CHECK(p.token_file == "home/.gemini/antigravity-cli/antigravity-oauth-token");
    CHECK(secret_free(p));
    std::string agent, settings;
    for (const auto& f : p.files) {
        if (f.relpath.find("agent.md") != std::string::npos) agent = f.content;
        if (f.relpath.find("settings.json") != std::string::npos) settings = f.content;
    }
    CHECK(agent.find("commandExecutionPolicy: \"off\"") != std::string::npos);
    CHECK(agent.find("inheritCustomizations: false") != std::string::npos);
    CHECK(agent.find("- name: get_unit") != std::string::npos);
    CHECK(settings.find("command(*)") != std::string::npos);
    CHECK(settings.find("mcp(*)") == std::string::npos);
    CHECK(has(p.expected_tools, "send_message"));
}

void test_refusals() {
    GameLaunchPlan p;
    auto o = opts(Harness::Claude);
    o.mcp_url = "http://0.0.0.0:1/mcp";
    CHECK(!build_game_launch_plan(o, p).is_ok());
    o = opts(Harness::Claude);
    o.tools = {"get unit"};
    CHECK(!build_game_launch_plan(o, p).is_ok());
    o.tools = {"a", "a"};
    CHECK(!build_game_launch_plan(o, p).is_ok());
    o.tools = {};
    CHECK(!build_game_launch_plan(o, p).is_ok());
    o = opts(Harness::Claude);
    o.mcp_bearer = "short";
    CHECK(!build_game_launch_plan(o, p).is_ok());
    o = opts(Harness::Grok);
    CHECK(!build_game_launch_plan(o, p).is_ok());
    o = opts(Harness::Codex);
    o.claude_token_fd = 3;
    CHECK(!build_game_launch_plan(o, p).is_ok());
    o = opts(Harness::Claude);
    o.binary = "claude";
    CHECK(!build_game_launch_plan(o, p).is_ok());
    CHECK(valid_game_tool_name("list_zones"));
    CHECK(!valid_game_tool_name(""));
    CHECK(!valid_game_tool_name(std::string(65, 'a')));
    CHECK(!valid_game_tool_name("a.b"));
}

JsonValue parse(const std::string& s) {
    JsonValue v;
    if (!parse_json(s, v).is_ok()) {
        std::fprintf(stderr, "bad fixture json: %s\n", s.c_str());
        std::abort();
    }
    return v;
}

void test_claude_check() {
    const std::vector<std::string> want = {"mcp__game__get_unit", "mcp__game__list_zones"};
    // The shape claude 2.1.341 reports (keys trimmed): tools [] under --tools "" with no MCP server.
    GameToolReport r;
    CHECK(parse_claude_init_tools(parse(R"({"type":"system","subtype":"init","tools":["mcp__game__get_unit",
        "mcp__game__list_zones"],"mcp_servers":[{"name":"game","status":"connected"}],"skills":[],"plugins":[],
        "slash_commands":[],"agents":[]})"), r));
    CHECK(check_game_tools(Harness::Claude, r, want).is_ok());

    // claude's built-in subagents (2.1.341 lists these unless CLAUDE_AGENT_SDK_DISABLE_BUILTIN_AGENTS=1): refused.
    GameToolReport agents;
    CHECK(parse_claude_init_tools(parse(R"({"type":"system","subtype":"init","tools":["mcp__game__get_unit",
        "mcp__game__list_zones"],"mcp_servers":[{"name":"game","status":"connected"}],"agents":["claude","Explore"]})"),
        agents));
    const Status as = check_game_tools(Harness::Claude, agents, want);
    CHECK(!as.is_ok() && as.message().find("unexpected agent Explore") != std::string::npos);
    CHECK(as.message().find("unexpected agent claude") != std::string::npos);

    GameToolReport bash;
    CHECK(parse_claude_init_tools(parse(R"({"type":"system","subtype":"init","tools":["Bash",
        "mcp__game__get_unit","mcp__game__list_zones"],"mcp_servers":[{"name":"game","status":"connected"}]})"), bash));
    const Status st = check_game_tools(Harness::Claude, bash, want);
    CHECK(!st.is_ok() && st.message().find("unexpected tool Bash") != std::string::npos);

    GameToolReport missing;
    CHECK(parse_claude_init_tools(parse(R"({"type":"system","subtype":"init","tools":[],
        "mcp_servers":[{"name":"game","status":"failed"}]})"), missing));
    const Status ms = check_game_tools(Harness::Claude, missing, want);
    CHECK(!ms.is_ok() && ms.message().find("missing game tool mcp__game__get_unit") != std::string::npos);
    CHECK(ms.message().find("game is failed") != std::string::npos);

    GameToolReport other;
    CHECK(parse_claude_init_tools(parse(R"({"type":"system","subtype":"init","tools":["mcp__game__get_unit",
        "mcp__game__list_zones"],"mcp_servers":[{"name":"game","status":"connected"},{"name":"fs","status":"connected"}],
        "skills":["deploy"]})"), other));
    const Status os = check_game_tools(Harness::Claude, other, want);
    CHECK(!os.is_ok() && os.message().find("unexpected MCP server fs") != std::string::npos);
    CHECK(os.message().find("unexpected deploy") != std::string::npos);

    GameToolReport not_init;
    CHECK(!parse_claude_init_tools(parse(R"({"type":"assistant"})"), not_init));
    CHECK(!check_game_tools(Harness::Claude, not_init, want).is_ok()); // unseen: fail closed
}

void test_codex_check() {
    const std::vector<std::string> want = {"get_unit", "list_zones"};
    GameToolReport r;
    CHECK(parse_codex_mcp_status(parse(R"({"data":[{"name":"game","authStatus":"bearerToken","resources":[],
        "resourceTemplates":[],"tools":{"get_unit":{},"list_zones":{}}}],"nextCursor":null})"), r));
    CHECK(parse_codex_skills(parse(R"({"data":[{"cwd":"/w","skills":[],"errors":[]}]})"), r));
    CHECK(check_game_tools(Harness::Codex, r, want).is_ok());

    GameToolReport s;
    CHECK(parse_codex_mcp_status(parse(R"({"data":[{"name":"game","tools":{"get_unit":{},"list_zones":{}}}]})"), s));
    CHECK(parse_codex_skills(parse(R"({"data":[{"cwd":"/w","skills":[{"name":"pdf"}]}]})"), s));
    CHECK(!check_game_tools(Harness::Codex, s, want).is_ok()); // no enabled field: counted

    GameToolReport off;
    CHECK(parse_codex_mcp_status(parse(R"({"data":[{"name":"game","tools":{"get_unit":{},"list_zones":{}}}]})"), off));
    CHECK(parse_codex_skills(parse(R"({"data":[{"cwd":"/w","skills":[{"name":"imagegen","enabled":false,
        "scope":"system"}]}]})"), off));
    CHECK(check_game_tools(Harness::Codex, off, want).is_ok());

    GameToolReport none;
    CHECK(!check_game_tools(Harness::Antigravity, none, want).is_ok());
}

} // namespace

int main() {
    test_claude_plan();
    test_codex_plan();
    test_agy_plan();
    test_refusals();
    test_claude_check();
    test_codex_check();
    if (g_failed) {
        std::fprintf(stderr, "game_launch_test: %d check(s) failed\n", g_failed);
        return 1;
    }
    std::printf("game_launch_test: ok\n");
    return 0;
}
