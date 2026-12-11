#pragma once

// Game-only launch mode: a harness CLI whose only tools are the game's, served over loopback HTTP MCP by the
// embedding host (app/embed). Every built-in tool is off by flags, only the game MCP server is configured, and
// check_game_tools() refuses a session whose harness reports any tool beyond the game's. The flags are the harness
// layer of the guard; the OS wall and the egress proxy (applied through the embed library's launch hook) back it.
//
// Secrets: the MCP bearer goes only into 0600 config files in the session's private directory, never argv or env.
// The provider token is never part of a GameLaunchPlan: claude takes it on a file descriptor
// (CLAUDE_CODE_OAUTH_TOKEN_FILE_DESCRIPTOR), codex and agy from the 0600 file token_file names, which the caller
// writes from its wiped buffer and removes, with the whole directory, at stop.
//
// What the check cannot see: codex reports no list of its built-in tools (only its MCP servers' tools and its skills),
// so for codex the guarantee that no built-in tool is reachable rests on the disabled features and, above all, on the
// OS wall; the start-up check holds only the MCP and skill part for codex.
//
// Verified against claude 2.1.341 (`claude --help`, and a system/init with `--tools ""` reporting tools []),
// codex-cli 0.153.4 (`codex features list`, `codex app-server generate-json-schema`: mcpServerStatus/list,
// skills/list) and agy 1.5.27 (`agy acp --help`). Marked "verify" where only the binary's strings were read.

#include "json.h"
#include "status.h"
#include "wall_spec.h"

#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace nexus::app::drivers {

inline constexpr std::string_view kGameMcpServer = "game";
inline constexpr std::string_view kGameAgyAgent = "game-ai";

struct GameLaunchOptions {
    Harness harness = Harness::Claude;     // Claude, Codex or Antigravity
    std::string binary;                    // absolute path of the pinned CLI
    std::string session_dir;               // absolute, private (0700), made and wiped by the caller
    std::string mcp_url;                   // http://127.0.0.1:<port>/mcp
    std::string mcp_bearer;                // per-session bearer; written to 0600 files only
    std::vector<std::string> tools;        // the registered game tool names, as the MCP server lists them
    std::string model;
    std::string effort;
    std::string system_prompt;             // appended to the harness's own
    std::string resume_session;
    std::optional<int> claude_token_fd;    // claude: the child's end of the token socketpair
    std::map<std::string, std::string> base_env;
};

// A file the caller writes (0600, parents 0700, O_NOFOLLOW) under session_dir before spawning.
struct GameFile {
    std::string relpath;
    std::string content;
};

struct GameLaunchPlan {
    HarnessLaunchSpec spec;                // unwrapped: the embed library's launch hook applies the wall
    std::vector<GameFile> files;           // config files (hold the MCP bearer; no provider token)
    std::string token_file;                // codex/agy: relpath under session_dir for the native token file
    std::vector<std::string> expected_tools; // as the harness names them (claude: mcp__game__<t>)
    std::vector<std::string> dirs;         // relpaths to create 0700 (homes, tmp)
};

// Tool names a game may register: 1..64 of [A-Za-z0-9_-], so they are safe in flags, TOML and agent files.
bool valid_game_tool_name(std::string_view name);

Status build_game_launch_plan(const GameLaunchOptions& opts, GameLaunchPlan& out);

// Writes the plan's dirs and files under session_dir (POSIX: 0700 directories, 0600 files, no symlinks followed).
Status write_game_files(const std::string& session_dir, const GameLaunchPlan& plan);

// What the harness reported of its toolbox at start, gathered by the embed session from the native stream.
struct GameToolReport {
    bool seen = false;                     // the report arrived
    std::vector<std::string> tools;        // claude: system/init tools; codex: MCP tools of every server; agy: the
                                           // tools its session reported (verify)
    std::vector<std::string> mcp_servers;  // server names reported
    std::vector<std::string> extras;       // skills, plugins, slash commands: anything beyond tools
    std::vector<std::string> agents;       // subagents the harness offers (claude: system/init "agents"). A game AI is
                                           // allowed none: any agent refuses the session.
};

// claude: parse a stream-json `system`/`init` line. Returns false when the line is not one.
bool parse_claude_init_tools(const JsonValue& line, GameToolReport& out);
// codex: fold an `mcpServerStatus/list` result and a `skills/list` result into one report.
bool parse_codex_mcp_status(const JsonValue& result, GameToolReport& out);
bool parse_codex_skills(const JsonValue& result, GameToolReport& out);

// The start-up gate: ok only when the report arrived and names exactly the expected tools, only the game MCP server,
// and nothing else. The refusal names every unexpected or missing tool.
Status check_game_tools(Harness harness, const GameToolReport& report, const std::vector<std::string>& expected);

} // namespace nexus::app::drivers
