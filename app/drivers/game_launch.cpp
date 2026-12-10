#include "game_launch.h"

#include <algorithm>
#include <set>
#include <sstream>

#if !defined(_WIN32)
#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace nexus::app::drivers {

namespace {

// codex 0.153.4 `codex features list`: every feature that gives the model a tool or reaches past the game.
constexpr std::string_view kCodexFeaturesOff[] = {
    "shell_tool", "unified_exec", "apps", "plugins", "hooks", "browser_use", "browser_use_external",
    "in_app_browser", "computer_use", "image_generation", "view_image", "multi_agent", "tool_suggest",
    "skill_search", "skill_mcp_dependency_install", "memories", "sleep_tool", "goals", "remote_plugin",
    "workspace_dependencies", "shell_snapshot",
};

// claude 2.1.341's built-in plugins (system/init "plugins", source "<name>@builtin"). They load whatever the setting
// sources say; enabledPlugins in --settings turns each off. A new built-in in a later version shows in the start-up
// check, which then refuses the session until it is listed here.
constexpr std::string_view kClaudeBuiltinPlugins[] = {
    "cc-plugin-agents-md", "cc-plugin-telemetry", "cc-plugin-privacy", "cc-plugin-plugin-authoring", "cc-plugin-verbs",
};

// codex 0.153.4's bundled system skills (skills/list, scope "system"), each turned off by name in config.toml. As with
// claude's plugins, one added later fails the start-up check closed.
constexpr std::string_view kCodexSystemSkills[] = {
    "imagegen", "openai-docs", "plugin-creator", "review-agent", "skill-creator", "skill-installer",
};

bool is_abs(std::string_view p) { return !p.empty() && p.front() == '/'; }

// TOML basic string: quotes, backslashes and control characters escaped.
std::string toml_str(std::string_view s) {
    std::string out = "\"";
    for (const char c : s) {
        const auto u = static_cast<unsigned char>(c);
        if (c == '"') out += "\\\"";
        else if (c == '\\') out += "\\\\";
        else if (c == '\n') out += "\\n";
        else if (c == '\t') out += "\\t";
        else if (u < 0x20 || u == 0x7f) {
            static const char* hex = "0123456789ABCDEF";
            out += "\\u00";
            out.push_back(hex[u >> 4]);
            out.push_back(hex[u & 15]);
        } else {
            out.push_back(c);
        }
    }
    out += "\"";
    return out;
}

std::string claude_mcp_json(const GameLaunchOptions& o) {
    JsonValue::Object headers;
    headers["Authorization"] = "Bearer " + o.mcp_bearer;
    JsonValue::Object game;
    game["type"] = "http";
    game["url"] = o.mcp_url;
    game["headers"] = JsonValue(std::move(headers));
    JsonValue::Object servers;
    servers[std::string(kGameMcpServer)] = JsonValue(std::move(game));
    JsonValue::Object root;
    root["mcpServers"] = JsonValue(std::move(servers));
    return JsonValue(std::move(root)).dump() + "\n";
}

std::string claude_settings_json() {
    JsonValue::Object plugins;
    for (const auto p : kClaudeBuiltinPlugins) plugins[std::string(p) + "@builtin"] = false;
    JsonValue::Object root;
    root["enabledPlugins"] = JsonValue(std::move(plugins));
    root["disableAllHooks"] = true;
    return JsonValue(std::move(root)).dump() + "\n";
}

std::string codex_config_toml(const GameLaunchOptions& o) {
    std::ostringstream os;
    if (!o.system_prompt.empty()) os << "developer_instructions = " << toml_str(o.system_prompt) << "\n";
    os << "\n[mcp_servers." << kGameMcpServer << "]\n"
       << "url = " << toml_str(o.mcp_url) << "\n"
       << "http_headers = { \"Authorization\" = " << toml_str("Bearer " + o.mcp_bearer) << " }\n"
       << "enabled_tools = [";
    for (std::size_t i = 0; i < o.tools.size(); ++i) os << (i ? ", " : "") << toml_str(o.tools[i]);
    os << "]\n";
    for (const auto& t : o.tools) {
        os << "\n[mcp_servers." << kGameMcpServer << ".tools." << t << "]\n"
           << "approval_mode = \"approve\"\n";
    }
    for (const auto sk : kCodexSystemSkills) {
        os << "\n[[skills.config]]\nname = " << toml_str(sk) << "\nenabled = false\n";
    }
    return os.str();
}

std::string agy_settings_json() {
    // v2's render_antigravity_settings_json without mcp(*): the game's MCP tools are this agent's only tools.
    JsonValue::Array denies;
    for (const char* rule : {"read_file(*)", "write_file(*)", "command(*)", "read_url(*)", "execute_url(*)"}) {
        denies.emplace_back(rule);
    }
    JsonValue::Object perms;
    perms["deny"] = JsonValue(std::move(denies));
    JsonValue::Object root;
    root["permissions"] = JsonValue(std::move(perms));
    return JsonValue(std::move(root)).dump() + "\n";
}

std::string agy_agent_md(const GameLaunchOptions& o) {
    std::ostringstream os;
    os << "---\n"
       << "name: " << kGameAgyAgent << "\n"
       << "description: game AI\n"
       << "mainAgent: true\n"
       << "subagent: false\n"
       << "commandExecutionPolicy: \"off\"\n"
       << "inheritMcp: true\n"
       << "inheritCustomizations: false\n"
       << "eagerTools: true\n"
       << "tools:\n"
       << "  - send_message\n";
    for (const auto& t : o.tools) {
        os << "  - name: " << t << "\n"
           << "    type: mcp\n"
           << "    server: " << kGameMcpServer << "\n"
           << "    eager: true\n";
    }
    os << "---\n";
    if (!o.system_prompt.empty()) os << o.system_prompt << "\n";
    return os.str();
}

std::string agy_mcp_config_json(const GameLaunchOptions& o) {
    // verify: agy 1.5.27's strings carry "serverUrl" and "headers"; field names not yet seen on a live run.
    JsonValue::Object headers;
    headers["Authorization"] = "Bearer " + o.mcp_bearer;
    JsonValue::Object game;
    game["serverUrl"] = o.mcp_url;
    game["headers"] = JsonValue(std::move(headers));
    game["eager"] = true;
    JsonValue::Object servers;
    servers[std::string(kGameMcpServer)] = JsonValue(std::move(game));
    JsonValue::Object root;
    root["mcpServers"] = JsonValue(std::move(servers));
    return JsonValue(std::move(root)).dump() + "\n";
}

void push_flag(std::vector<std::string>& v, std::string a, std::string b) {
    v.push_back(std::move(a));
    v.push_back(std::move(b));
}

void names_of(const JsonValue* arr, std::vector<std::string>& out, std::string_view field = {}) {
    if (!arr) return;
    const auto* a = arr->as_array();
    if (!a) return;
    for (const auto& e : *a) {
        if (const auto* s = e.as_string()) {
            out.push_back(*s);
        } else if (!field.empty()) {
            if (auto n = e.get_str(field)) out.push_back(*n);
        }
    }
}

} // namespace

bool valid_game_tool_name(std::string_view name) {
    if (name.empty() || name.size() > 64) return false;
    return std::all_of(name.begin(), name.end(), [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-';
    });
}

Status build_game_launch_plan(const GameLaunchOptions& o, GameLaunchPlan& out) {
    out = GameLaunchPlan{};
    if (!is_abs(o.binary)) return Status::refused("game launch: the harness binary must be an absolute path");
    if (!is_abs(o.session_dir)) return Status::refused("game launch: the session directory must be an absolute path");
    if (o.mcp_url.rfind("http://127.0.0.1:", 0) != 0) {
        return Status::refused("game launch: the game MCP server must be on http://127.0.0.1");
    }
    if (o.mcp_bearer.size() < 32) return Status::refused("game launch: the MCP bearer must be at least 32 characters");
    if (o.tools.empty()) return Status::refused("game launch: a game AI needs at least one registered tool");
    std::set<std::string> seen;
    for (const auto& t : o.tools) {
        if (!valid_game_tool_name(t)) {
            return Status::refused("game launch: tool name '" + t + "' is not 1..64 of [A-Za-z0-9_-]");
        }
        if (!seen.insert(t).second) return Status::refused("game launch: tool '" + t + "' is registered twice");
    }

    const std::string home = o.session_dir + "/home";
    out.spec.harness = o.harness;
    out.spec.env = build_process_env(o.harness, home, o.base_env, /*admin=*/false, o.claude_token_fd);
    out.dirs = {"home", "home/tmp"};
    auto& argv = out.spec.argv;

    switch (o.harness) {
        case Harness::Claude: {
            out.dirs.push_back("home/.claude");
            out.dirs.push_back("work");
            out.spec.cwd = o.session_dir + "/work";
            out.files.push_back({"home/game-mcp.json", claude_mcp_json(o)});
            out.files.push_back({"home/game-settings.json", claude_settings_json()});
            std::string allowed;
            for (const auto& t : o.tools) {
                const std::string full = "mcp__" + std::string(kGameMcpServer) + "__" + t;
                out.expected_tools.push_back(full);
                allowed += (allowed.empty() ? "" : ",") + full;
            }
            argv = {o.binary, "--print", "--verbose", "--input-format", "stream-json", "--output-format",
                    "stream-json", "--include-partial-messages"};
            push_flag(argv, "--tools", "");
            argv.push_back("--restricted");
            argv.push_back("--strict-mcp-config");
            push_flag(argv, "--mcp-config", home + "/game-mcp.json");
            push_flag(argv, "--setting-sources", "");
            push_flag(argv, "--settings", home + "/game-settings.json");
            argv.push_back("--disable-slash-commands");
            push_flag(argv, "--permission-mode", "dontAsk");
            push_flag(argv, "--permission-prompts", "none");
            push_flag(argv, "--allowedTools", allowed);
            if (!o.model.empty()) push_flag(argv, "--model", o.model);
            if (!o.effort.empty()) push_flag(argv, "--effort", o.effort);
            if (!o.system_prompt.empty()) push_flag(argv, "--append-system-prompt", o.system_prompt);
            if (!o.resume_session.empty()) push_flag(argv, "--resume", o.resume_session);
            out.spec.env["CLAUDE_CODE_DISABLE_NONESSENTIAL_TRAFFIC"] = "1";
            // claude 2.1.341: empties system/init "agents" (claude, Explore, general-purpose, Plan, statusline-setup).
            // Not with CLAUDE_CODE_DISABLE_EXPLORE_PLAN_AGENTS: the two together bring all five back.
            out.spec.env["CLAUDE_AGENT_SDK_DISABLE_BUILTIN_AGENTS"] = "1";
            out.spec.env["DISABLE_AUTOUPDATER"] = "1";
            if (!o.claude_token_fd.has_value()) {
                return Status::refused("game launch: claude takes its token on a descriptor; none was given");
            }
            return Status::ok();
        }
        case Harness::Codex: {
            out.dirs.push_back("home/.codex");
            out.dirs.push_back("work");
            out.spec.cwd = o.session_dir + "/work";
            out.files.push_back({"home/.codex/config.toml", codex_config_toml(o)});
            out.token_file = "home/.codex/auth.json";
            out.expected_tools = o.tools;
            argv = {o.binary, "app-server", "--stdio", "--strict-config"};
            push_flag(argv, "-c", "forced_login_method=\"chatgpt\"");
            push_flag(argv, "-c", "cli_auth_credentials_store=\"file\"");
            push_flag(argv, "-c", "project_doc_max_bytes=0");
            push_flag(argv, "-c", "approval_policy=\"never\"");
            push_flag(argv, "-c", "sandbox_mode=\"read-only\"");
            push_flag(argv, "-c", "web_search=\"disabled\"");
            push_flag(argv, "-c", "check_for_update_on_startup=false");
            for (const auto f : kCodexFeaturesOff) push_flag(argv, "--disable", std::string(f));
            if (!o.model.empty()) push_flag(argv, "-c", "model=" + JsonValue(o.model).dump());
            if (!o.effort.empty()) push_flag(argv, "-c", "model_reasoning_effort=" + JsonValue(o.effort).dump());
            if (o.claude_token_fd.has_value()) return Status::refused("game launch: a token fd is claude's only");
            return Status::ok();
        }
        case Harness::Antigravity: {
            const std::string data = home + "/.gemini";
            out.dirs.push_back("home/.gemini");
            out.dirs.push_back("home/.gemini/antigravity-cli");
            out.dirs.push_back("home/room");
            out.dirs.push_back("home/room/.agents");
            out.dirs.push_back("home/room/.agents/agents");
            out.dirs.push_back("home/room/.agents/agents/" + std::string(kGameAgyAgent));
            out.spec.cwd = home + "/room";
            out.files.push_back({"home/.gemini/antigravity-cli/settings.json", agy_settings_json()});
            out.files.push_back({"home/room/.agents/agents/" + std::string(kGameAgyAgent) + "/agent.md",
                                 agy_agent_md(o)});
            out.files.push_back({"home/room/.agents/mcp_config.json", agy_mcp_config_json(o)});
            out.token_file = "home/.gemini/antigravity-cli/antigravity-oauth-token";
            out.expected_tools = o.tools;
            out.expected_tools.push_back("send_message"); // the agent's reply channel, not a capability
            argv = {o.binary, "acp", "--disable-telemetry", "--gemini-dir", data, "--cli_dir_name=.", "--agent",
                    std::string(kGameAgyAgent), "--sandbox", "--include-default-customizations=false"};
            if (o.claude_token_fd.has_value()) return Status::refused("game launch: a token fd is claude's only");
            return Status::ok();
        }
        case Harness::Grok:
        case Harness::Muse:
        case Harness::Mock:
            break;
    }
    return Status::refused(std::string("game launch: harness ") + std::string(harness_name(o.harness)) +
                           " has no game-only mode (claude, codex and antigravity do)");
}

Status write_game_files(const std::string& session_dir, const GameLaunchPlan& plan) {
#if !defined(_WIN32)
    const int root = ::open(session_dir.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (root < 0) return Status::failed("game launch: cannot open session directory: errno " + std::to_string(errno));
    struct stat rs{};
    if (::fstat(root, &rs) != 0 || rs.st_uid != ::getuid() || (rs.st_mode & 0077u) != 0) {
        ::close(root);
        return Status::refused("game launch: the session directory must be owned by this user and mode 0700");
    }
    for (const auto& d : plan.dirs) {
        if (d.find("..") != std::string::npos) {
            ::close(root);
            return Status::refused("game launch: relative path with '..'");
        }
        if (::mkdirat(root, d.c_str(), 0700) != 0 && errno != EEXIST) {
            const int err = errno;
            ::close(root);
            return Status::failed("game launch: mkdir " + d + ": errno " + std::to_string(err));
        }
    }
    for (const auto& f : plan.files) {
        if (f.relpath.find("..") != std::string::npos) {
            ::close(root);
            return Status::refused("game launch: relative path with '..'");
        }
        const int fd = ::openat(root, f.relpath.c_str(), O_CREAT | O_TRUNC | O_WRONLY | O_NOFOLLOW | O_CLOEXEC, 0600);
        if (fd < 0) {
            const int err = errno;
            ::close(root);
            return Status::failed("game launch: cannot write " + f.relpath + ": errno " + std::to_string(err));
        }
        (void)::fchmod(fd, 0600);
        std::size_t off = 0;
        while (off < f.content.size()) {
            const ssize_t n = ::write(fd, f.content.data() + off, f.content.size() - off);
            if (n < 0) {
                if (errno == EINTR) continue;
                const int err = errno;
                ::close(fd);
                ::close(root);
                return Status::failed("game launch: write " + f.relpath + ": errno " + std::to_string(err));
            }
            off += static_cast<std::size_t>(n);
        }
        ::close(fd);
    }
    ::close(root);
    return Status::ok();
#else
    (void)session_dir;
    (void)plan;
    return Status::refused("game launch: Windows has no game-only mode yet (no Windows wall)");
#endif
}

bool parse_claude_init_tools(const JsonValue& line, GameToolReport& out) {
    if (line.get_str("type") != std::optional<std::string>("system") ||
        line.get_str("subtype") != std::optional<std::string>("init")) {
        return false;
    }
    out.seen = true;
    names_of(line.get("tools"), out.tools);
    if (const auto* servers = line.get("mcp_servers"); servers && servers->as_array()) {
        for (const auto& s : *servers->as_array()) {
            const auto name = s.get_str("name");
            if (!name) continue;
            out.mcp_servers.push_back(*name);
            const auto status = s.get_str("status");
            if (status && *status != "connected") out.extras.push_back("mcp server " + *name + " is " + *status);
        }
    }
    names_of(line.get("agents"), out.agents, "name");
    std::vector<std::string> extra;
    names_of(line.get("skills"), extra, "name");
    names_of(line.get("plugins"), extra, "name");
    names_of(line.get("slash_commands"), extra, "name");
    for (auto& e : extra) out.extras.push_back(std::move(e));
    return true;
}

bool parse_codex_mcp_status(const JsonValue& result, GameToolReport& out) {
    const auto* data = result.get("data");
    if (!data || !data->as_array()) return false;
    out.seen = true;
    for (const auto& s : *data->as_array()) {
        const auto name = s.get_str("name");
        if (!name) continue;
        out.mcp_servers.push_back(*name);
        if (const auto* tools = s.get("tools"); tools && tools->as_object()) {
            for (const auto& [t, _] : *tools->as_object()) out.tools.push_back(t);
        }
    }
    return true;
}

bool parse_codex_skills(const JsonValue& result, GameToolReport& out) {
    const auto* data = result.get("data");
    if (!data || !data->as_array()) return false;
    for (const auto& entry : *data->as_array()) {
        // skills/list answers per cwd: {cwd, skills: [...]} (codex 0.153.4); a bare skill object is counted too.
        // A skill counts unless it says enabled: false (a missing field counts: fail closed).
        auto count = [&](const JsonValue& sk) {
            if (sk.get_bool("enabled") == std::optional<bool>(false)) return;
            out.extras.push_back("skill " + sk.get_str("name").value_or("?"));
        };
        if (const auto* skills = entry.get("skills"); skills && skills->as_array()) {
            for (const auto& sk : *skills->as_array()) count(sk);
        } else if (entry.get("name")) {
            count(entry);
        }
    }
    return true;
}

Status check_game_tools(Harness harness, const GameToolReport& report, const std::vector<std::string>& expected) {
    const std::string who(harness_name(harness));
    if (!report.seen) {
        return Status::refused("game tools check: " + who +
                               " reported no toolbox at start, so its tools cannot be proved to be the game's only");
    }
    const std::set<std::string> want(expected.begin(), expected.end());
    const std::set<std::string> got(report.tools.begin(), report.tools.end());
    std::string why;
    for (const auto& t : got) {
        if (!want.count(t)) why += (why.empty() ? "" : "; ") + ("unexpected tool " + t);
    }
    for (const auto& t : want) {
        if (!got.count(t)) why += (why.empty() ? "" : "; ") + ("missing game tool " + t);
    }
    for (const auto& s : report.mcp_servers) {
        if (s != kGameMcpServer) why += (why.empty() ? "" : "; ") + ("unexpected MCP server " + s);
    }
    for (const auto& e : report.extras) why += (why.empty() ? "" : "; ") + ("unexpected " + e);
    for (const auto& a : report.agents) why += (why.empty() ? "" : "; ") + ("unexpected agent " + a);
    if (!why.empty()) return Status::refused("game tools check: " + who + ": " + why);
    return Status::ok();
}

} // namespace nexus::app::drivers
