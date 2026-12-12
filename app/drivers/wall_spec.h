#pragma once

#include "json.h"
#include "status.h"

#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace nexus::app::drivers {

inline constexpr std::string_view kGrokAuditedVersion = "grok 1.0.88 (2fe3608f7398)";
inline constexpr std::string_view kMeasuredClaudeVersion = "2.1.322";
inline constexpr std::uint64_t kCodexToolTimeoutSeconds = 2147483647ULL; // ~68y, never below per-tool timeout
inline constexpr unsigned kDefaultMaxSubagents = 1024;
inline constexpr unsigned kMostMaxSubagents = 1024;
inline constexpr unsigned kMuseMostCapacity = 64; // Muse 1.4.25 hard validation ceiling (63 subagents + 1 root slot)

unsigned clamp_max_subagents(unsigned n);
unsigned muse_execution_capacity(unsigned max_subagents);

struct WallOptions {
    bool admin = false;    // --no-sandbox for admin seat (main session)
    bool limited = true;   // --limit cwd for non-admin sessions
    std::string cwd;
    std::string memory_dir;
    std::vector<std::string> read_dirs;
    std::vector<std::string> write_dirs;
    std::vector<std::string> keep_out;
    std::vector<std::string> deny_write;
    std::vector<std::string> net_tcp{"443"};
    std::optional<int> dial_fd; // Linux A5 --dial-fd MCP socket descriptor
    std::string mcp_socket;     // Unix socket path when MCP project server is bridged
    std::string linux_sandbox_bin;
    std::string macos_sandbox_exec = "/usr/bin/sandbox-exec";
    bool use_linux_wall = false;
    bool use_macos_sandbox = false;
    bool external_wall_wrapper = false; // caller (e.g. sessions.cpp) applies PlatformWallEnforcer::wrap_driver
};

struct HarnessLaunchSpec {
    Harness harness = Harness::Mock;
    std::vector<std::string> argv;
    std::map<std::string, std::string> env;
    std::string cwd;
};

struct EagerToolDef {
    std::string name;
    std::string description;
};

struct AntigravityRoomConfig {
    std::string home_dir;       // isolated account home (~/.nexus/server/harness/antigravity/<acct>)
    std::string project_dir;    // assigned project directory (passed into instructions, NOT chat room)
    std::string instructions;   // committed standing instructions (HEAD^{commit} + MEMORY.md)
    std::string mcp_socket;     // optional MCP socket
    std::optional<int> dial_fd; // optional Linux --dial-fd
    std::vector<EagerToolDef> eager_tools; // overrides default nexus_project tools if non-empty
    bool include_project_tools = true;
};

// Default eager tools for nexus-worker (`re-fc59146b` fix: non-empty explicit tool defs).
std::vector<EagerToolDef> default_worker_eager_tools();

// Environment sanitization & cache pinning.
bool is_api_key_var(std::string_view name);
bool is_credential_var(std::string_view name);
std::map<std::string, std::string> scrub_api_key_vars(const std::map<std::string, std::string>& env,
                                                        std::vector<std::string>* removed = nullptr);
std::map<std::string, std::string> strip_credential_vars(const std::map<std::string, std::string>& env,
                                                         std::vector<std::string>* removed = nullptr);
std::map<std::string, std::string> build_process_env(Harness harness, std::string_view account_home,
                                                     const std::map<std::string, std::string>& base_env,
                                                     bool admin = false,
                                                     std::optional<int> claude_token_fd = std::nullopt);

// Validates AI memory dir (matches memory.py / memory.ts): rejects /, home/ancestors, ~/.ssh,
// ~/.nexus/* except ~/.nexus/server/ais/<AI>/memory, and overlaps with keep_out.
Status validate_memory_dir(std::string_view memory_dir, std::string_view server_home,
                           const std::vector<std::string>& keep_out);

// Writes Antigravity room configuration to real filesystem via atomic O_NOFOLLOW/renameat or Posix dir creation:
// - <home>/.gemini/antigravity-cli/settings.json (`"useG1Credits": true` + permission denies)
// - <home>/room/.agents/agents/{nexus-dialogue,nexus-project,nexus-worker}/agent.md
//   (nexus-worker includes full instructions + explicit eager object-typed MCP tool declarations fixing re-fc59146b)
// - <home>/room/.agents/mcp_config.json (when `include_project_tools` is true)
Status write_antigravity_room(const AntigravityRoomConfig& cfg);

// Renders Antigravity settings.json text (for deterministic verification and atomic writes).
std::string render_antigravity_settings_json();
std::string render_antigravity_worker_agent_md(const AntigravityRoomConfig& cfg);
std::string render_antigravity_project_agent_md(const AntigravityRoomConfig& cfg);
std::string render_antigravity_dialogue_agent_md();
std::string render_antigravity_mcp_config_json(std::string_view mcp_socket, std::optional<int> dial_fd);

// Renders Grok profile + worker markdown files.
std::string render_grok_agent_md(bool with_tools_and_bus);
std::string render_grok_worker_md();
bool grok_version_audited(std::string_view version_output);

// Renders Codex config `-c` arguments (`project_doc_max_bytes=0`, `APPROVED_TOOLS`, `TOOL_TIMEOUT_SECONDS`, etc.).
std::vector<std::string> codex_config_overrides(const WallOptions& wall, std::string_view model,
                                                std::string_view effort, bool with_project_tools,
                                                unsigned max_subagents = kDefaultMaxSubagents);

// v1.0.41: Checks isolated Antigravity config/settings for useAiCredits / useG1Credits (default true).
bool antigravity_use_g1_credits_enabled(std::string_view account_home);

// Renders Muse excluded built-ins + subagent note + room agent definitions (v1.0.42: muse-spark-1.3 default).
std::vector<std::string> muse_excluded_tools();
std::string muse_subagent_instructions();
Status write_muse_room(std::string_view account_home, bool include_project_tools);
// v1.0.43 (re-f1cfac82): Acquires .session.lock (LOCK_EX | LOCK_NB) and appends + fsyncs
// subagent.control.status_updated ("closed") for unfinished children before Muse session/resume.
std::vector<std::string> settle_muse_session_subagents(std::string_view account_home, std::string_view session_id);

// Wraps vendor CLI argv with platform process wall (`nexus-sandbox` with `--read-dir`/`--write`/`--deny-write`/
// `--keep-out`/`--dial-fd` on Linux, `/usr/bin/sandbox-exec` on macOS).
Status wrap_with_wall(Harness harness, const WallOptions& wall, const std::vector<std::string>& inner_argv,
                      std::vector<std::string>& out_argv);

struct HarnessLaunchOptions {
    Harness harness = Harness::Mock;
    std::string binary;
    std::string account_home;
    std::string resume_session;
    std::string model;
    std::string effort;
    bool login = false;
    bool check = false;
    bool include_project_tools = true;
    unsigned max_subagents = kDefaultMaxSubagents;
    std::optional<int> claude_token_fd;
    WallOptions wall;
    std::map<std::string, std::string> base_env;
};

// Pure launch builder producing sanitized env + walled argv for all 5 harnesses + Mock.
Status build_launch_spec(const HarnessLaunchOptions& opts, HarnessLaunchSpec& out);

} // namespace nexus::app::drivers
