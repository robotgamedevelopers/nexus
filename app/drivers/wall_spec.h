#pragma once

#include "json.h"
#include "status.h"

#include <array>
#include <chrono>
#include <functional>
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

// What an AI's git is given beside the no-keychain names, walled or admin (v1.0.80: the launcher's push guard and git
// identity, policy/nexus_policy.py ai-driver, and a driver's git grant, drivers/rpc/nexus_rpc/git_grant.py). The engine
// makes it (app/engine/git_grant.h) at each start.
struct GitSettings {
    std::vector<std::pair<std::string, std::string>> config;  // GIT_CONFIG_KEY_<n> and _VALUE_<n>, in order
    std::map<std::string, std::string> environment;           // GIT_AUTHOR_NAME and the other three
    std::vector<std::string> read_dirs;                       // what those name, for the wall
    std::uint16_t port = 0;  // the server's on 127.0.0.1 that a walled git reaches it by; 0: none
};

struct WallOptions {
    bool admin = false;    // --no-sandbox for admin seat (main session)
    bool limited = true;   // --limit cwd for non-admin sessions
    std::string cwd;
    std::string tmp_dir;
    std::string own_harness_home;
    std::string memory_dir;
    std::vector<std::string> read_dirs;
    std::vector<std::string> write_dirs;
    std::vector<std::string> keep_out;
    std::vector<std::string> deny_write;
    std::vector<std::string> net_tcp{"443"};
    std::optional<int> dial_fd;          // Linux A5 --dial-fd MCP socket descriptor
    std::optional<int> child_dial_fd;    // Linux --dial-fd for child subagent MCP endpoint (is_child=true)
    std::string mcp_socket;              // Unix socket path when MCP project server is bridged
    std::string child_mcp_socket;        // Unix socket path for child subagent MCP endpoint (is_child=true)
    std::string mcp_bridge_bin;    // Optional trusted stdio dial bridge binary (e.g. nexus-wall-exec)
    std::string linux_sandbox_bin;
    std::string macos_sandbox_exec = "/usr/bin/sandbox-exec";
    GitSettings git;
    bool use_linux_wall = false;
    bool use_macos_sandbox = false;
};

struct HarnessLaunchSpec {
    Harness harness = Harness::Mock;
    std::vector<std::string> argv;
    std::map<std::string, std::string> env;
    std::string cwd;
};

struct AntigravityRoomConfig {
    std::string home_dir;       // isolated driver home (currently account_home; per-seat migration tracked in L3b)
    std::string project_dir;    // assigned project directory (passed into instructions, NOT chat room)
    std::string instructions;   // committed standing instructions (HEAD^{commit} + MEMORY.md)
    std::string mcp_socket;        // optional MCP socket
    std::optional<int> dial_fd;    // optional Linux --dial-fd
    std::string mcp_bridge_bin;    // optional dial bridge binary
    bool include_project_tools = true;
    std::string tab_room;          // a private component underneath room
};

// Environment sanitization & cache pinning.
bool is_api_key_var(std::string_view name);
bool is_credential_var(std::string_view name);
std::map<std::string, std::string> scrub_api_key_vars(const std::map<std::string, std::string>& env,
                                                        std::vector<std::string>* removed = nullptr);
std::map<std::string, std::string> strip_credential_vars(const std::map<std::string, std::string>& env,
                                                         std::vector<std::string>* removed = nullptr);
// Row 1.14: the base of a driver's environment (HarnessLaunchOptions::base_env), as v1 gave each harness its own.
//
// Claude and Mock read the common names from the engine's environment one at a time. Admin Claude also reads the
// login's HOME and XDG directories (v1 drivers/claude/src/env.ts harnessEnv). Claude's config directory comes from
// the selected account in build_process_env.
//
// Codex consults the engine for PATH alone on POSIX. Grok, Antigravity and Muse use v1's fixed PATH
// (drivers/rpc/nexus_rpc/account_runtime.py:196-200, process_env).
inline constexpr std::array<std::string_view, 5> kDriverEngineEnvNames = {"PATH", "USER", "LOGNAME", "SHELL", "TERM"};
inline constexpr std::array<std::string_view, 5> kClaudeAdminHomeEnvNames = {
    "HOME", "XDG_CONFIG_HOME", "XDG_DATA_HOME", "XDG_CACHE_HOME", "XDG_STATE_HOME"};
// v1's rpc PATH is "<nova stand-ins>:/bin:/usr/bin" (account_runtime.py:200, os.defpath); v2 has no stand-ins yet.
// When it does, they go first on this PATH.
inline constexpr std::string_view kRpcHarnessPath = "/bin:/usr/bin";
// A Claude driver's PATH when the engine has none, or a walled seat can reach none of its entries: v1's server's own
// fallback (src/server/server.cpp:1325-1330).
inline constexpr std::string_view kDriverFallbackPath = "/usr/bin:/bin";

// The engine's environment, read by allowlisted name. Returns nullopt when the name is unset.
using EngineEnvLookup = std::function<std::optional<std::string>(std::string_view name)>;

// The base environment of a driver of `harness`:
//   Codex: PATH uses the rules below on POSIX, with kRpcHarnessPath as its fallback.
//   Grok, Antigravity and Muse: PATH=kRpcHarnessPath on POSIX. These four get no overrides on Windows.
//   Claude and Mock:
//     PATH     the admin seat (unwalled) gets the engine's as it is. A walled seat gets only the entries it can reach:
//              absolute, with no "." or ".." part, and inside one of `walled_reach` (the directories its wall reads);
//              none left, or no PATH at all, gives kDriverFallbackPath.
//     USER, LOGNAME  the engine's, each when it is a plain name (no '/', '=', ':', space or control byte, at most
//              256 bytes); otherwise left out.
//     SHELL    the engine's, when it is an absolute path (for a walled seat, one inside `walled_reach`); otherwise
//              left out, as v1 passed none when the server had none.
//     TERM     the engine's, when it is a plain terminal name (letters, digits, '.', '_', '+', '-', at most 64);
//              otherwise left out (under launchd v1's Claude saw none).
//   Admin Claude also gets the engine's HOME and XDG values when defined.
// A value with a control byte in it is never given. With no `engine_env`, a Claude driver gets only the PATH fallback.
// On Windows, where no driver runs walled (the wall is macOS's and Linux's), PATH is split on ';' and has no fallback.
std::map<std::string, std::string> driver_base_env(Harness harness, const EngineEnvLookup& engine_env, bool admin,
                                                   const std::vector<std::string>& walled_reach);

// Row 1.20: what v1 gives every harness's git and ssh so that they never prompt and never reach the person's
// credentials: v1's rpc drivers (drivers/rpc/nexus_rpc/account_runtime.py:224, git_grant.py:420-442 no_keychain_env) and
// its Claude driver (drivers/claude/src/env.ts:62-86 noKeychainGitEnv) give the same names and values.
//   GIT_TERMINAL_PROMPT=0            git never asks on a terminal for a user name or password
//   GIT_ASKPASS=/usr/bin/false       git's askpass helper always fails, so git asks no program either
//   SSH_ASKPASS=/usr/bin/false       ssh's askpass helper always fails, so ssh asks for no passphrase
//   GIT_CONFIG_KEY_<n>=credential.helper, GIT_CONFIG_VALUE_<n>= (empty), GIT_CONFIG_COUNT=<n+1>
//                                    an empty credential.helper read after every config file: no credential helper
//                                    the person's config names (osxkeychain) is asked, so no keychain is reached
// Added after the git settings `env` already carries (GIT_CONFIG_COUNT and its pairs), once: no pair when the last
// credential.helper there is already the empty one. A GIT_CONFIG_COUNT that is not 1 to 4 digits, with the pairs it
// claims, is dropped first (v1 refused it; nothing in v2's base env carries one).
void add_no_keychain_git_env(std::map<std::string, std::string>& env);
// `git`'s, after those.
void add_git_settings_env(std::map<std::string, std::string>& env, const GitSettings& git);

// Row 1.20: GROK_MAX_MCP_OUTPUT_BYTES, Grok's inline limit for one MCP tool result, which it otherwise cuts at
// 20,000 bytes and spills where the AI cannot read it. v1 gives twice the server's tool answer limit, room for JSON's
// escapes (drivers/rpc/nexus_rpc/account_runtime.py:189-191, :220), whose default is 64 KiB (result_cap.py:25-28);
// v2 has no configurable answer limit yet, so the default's.
inline constexpr std::uint64_t kGrokMcpOutputBytes = 2u * 64u * 1024u;

std::map<std::string, std::string> build_process_env(Harness harness, std::string_view account_home,
                                                     const std::map<std::string, std::string>& base_env,
                                                     bool admin = false,
                                                     std::optional<int> claude_token_fd = std::nullopt,
                                                     std::string_view wall_tmp_dir = {});

// Validates AI memory dir (matches memory.py / memory.ts): rejects /, home/ancestors, ~/.ssh,
// ~/.nexus/* except ~/.nexus/server/ais/<AI>/memory, and overlaps with keep_out.
Status validate_memory_dir(std::string_view memory_dir, std::string_view server_home,
                           const std::vector<std::string>& keep_out,
                           std::string_view core_root = {});

// Writes Antigravity room configuration to real filesystem via atomic O_NOFOLLOW/renameat or Posix dir creation:
// - <home>/.gemini/antigravity-cli/settings.json (v1.0.80's: useG1Credits, agy's own tools denied, mcp(*) asked)
// - <home>/room/.agents/agents/{nexus-dialogue,nexus-project,nexus-worker}/agent.md
//   (as v1.0.80 writes them, rooms.h; nexus-worker carries the standing instructions whole)
// - <home>/room/.agents/mcp_config.json (when `include_project_tools` is true)
Status write_antigravity_room(const AntigravityRoomConfig& cfg);
Status remove_antigravity_mcp_config_nofol(const std::string& home_dir, const std::string& tab_room = {});

// Renders Antigravity settings.json text (for deterministic verification and atomic writes).
std::string render_antigravity_settings_json();
std::string render_antigravity_worker_agent_md(const AntigravityRoomConfig& cfg);
std::string render_antigravity_project_agent_md(const AntigravityRoomConfig& cfg);
std::string render_antigravity_dialogue_agent_md();
struct SeatMcpStdioCommand {
    std::string command;
    std::vector<std::string> args;
};

SeatMcpStdioCommand build_mcp_stdio_command(std::string_view mcp_socket, std::optional<int> dial_fd,
                                            std::string_view mcp_bridge_bin = {});
// The longest wait one JavaScript timer holds, about 24.8 days (v1 kMcpServerTimeoutMs).
inline constexpr std::int64_t kClaudeMcpTimeoutMs = 2147483647;

std::string render_claude_mcp_config_json(std::string_view mcp_socket, std::optional<int> dial_fd,
                                          std::string_view mcp_bridge_bin = {});
std::vector<std::string> codex_approved_mcp_tools();
std::string render_antigravity_mcp_config_json(std::string_view mcp_socket, std::optional<int> dial_fd,
                                               std::string_view mcp_bridge_bin = {});

// Renders Grok profile + worker markdown files, each v1.0.80's byte for byte (grok_account._AGENT or _BUS_AGENT; the
// worker type `name` at `effort`, _worker_agent). rooms.h writes them.
std::string render_grok_agent_md(bool with_tools_and_bus);
std::string render_grok_worker_md(std::string_view name = "nexus-worker", std::string_view effort = "medium");
bool grok_version_audited(std::string_view version_output);

// Row 1.19 (v1 a6a3c4b83): Codex's shell drops every variable it inherits whose name holds KEY, SECRET or TOKEN, so
// it drops GIT_CONFIG_KEY_0 and keeps GIT_CONFIG_COUNT, and git then stops on every command with "missing config key
// GIT_CONFIG_KEY_0". v1 names the no-keychain settings again, whole, for that shell, walled and admin alike
// (drivers/rpc/nexus_rpc/codex_account.py:302-304 and :333-344): Codex's `shell_environment_policy.set`, applied
// after its excludes. This is that setting: add_no_keychain_git_env's names and `git`'s on an empty environment, with the
// driver's PATH when supplied, each value a quoted string, as v1's json.dumps writes them.
std::string codex_shell_git_setting(const GitSettings& git, std::string_view path = {});

// Renders Codex config `-c` arguments (`project_doc_max_bytes=0`, `APPROVED_TOOLS`, `TOOL_TIMEOUT_SECONDS`, etc.).
std::vector<std::string> codex_config_overrides(const WallOptions& wall, std::string_view model,
                                                std::string_view effort, bool with_project_tools,
                                                unsigned max_subagents = kDefaultMaxSubagents,
                                                std::string_view path = {});

// Row 1.13: what Claude's command line adds so it runs as v1's Agent SDK query() did (drivers/claude/src/main.ts:184-215),
// each the argument the SDK 0.3.322 itself passes for that option (its sdk.mjs ProcessTransport.initialize):
//   --include-partial-messages      includePartialMessages: true, so replies stream as stream_event deltas
//   --setting-sources=              settingSources: [] (v1's default): no settings file, so no hooks and no apiKeyHelper
//   --permission-prompts=none       a call that would still ask is denied at once, never left waiting for an answer
//                                   on stdin that v2 does not give yet (v1 allowed it through canUseTool; row 2.4)
// and the permission mode, which is never left out (left out, the CLI picks permissions.defaultMode, else 'auto',
// where a model classifier approves calls with no person: the SDK's sdk.d.ts:2064-2075):
//   ClaudePermissionGuard::none       --permission-mode=dontAsk: never prompt, and deny any call not pre-approved
//                                     (sdk.d.ts:2074 and :2597; the CLI's --help lists dontAsk among the modes)
//   admin_seat or engine_wall         --permission-mode=bypassPermissions, --allow-dangerously-skip-permissions:
//                                     file edits and shell commands run with no prompt, the wall being the guard
//
// Prompts are off only because the wall is there: the admin seat runs unwalled by the owner's design, and any other
// seat starts only inside the engine's wall (start_driver refuses a seat with no wrapper, and refuses a Claude start
// the wrapper returned without wrapping). The wall's own correctness is other rows' work: 2.1 and #1898 (what the
// wall grants: the shared tmp directory, /proc, and the findings of 2026-12-22), 2.2 (the AI's own account home),
// 2.17 (core's root); and the engine's validate_policy_paths (app/engine/wall_enforcer.cpp) enforces a per-seat
// allow-list under state_dir (refusing vault, store, audit, link, bus, nexus-config, tmp.stale, and other seats'
// directories; allowing only the seat's own work/tmp/ais/memory, read-only mcp/<seat>, and driver accounts/<account>).
enum class ClaudePermissionGuard { none, admin_seat, engine_wall };
std::vector<std::string> claude_turn_flags(ClaudePermissionGuard guard);

// Whether `wrapped` is `bare` put inside a wall: a different program first, and bare's arguments after argv[0] as its
// tail (both of the engine's wall forms, sandbox-exec ... -- <command> <args> and nexus-wall-exec --plan-fd N --
// <command> <args>, end with them; the command itself may be spelled as the wall resolved it).
bool wraps_command(const std::vector<std::string>& bare, const std::vector<std::string>& wrapped);

// v1.0.41: Checks isolated Antigravity config/settings for useAiCredits / useG1Credits (default true).
bool antigravity_use_g1_credits_enabled(std::string_view account_home);

// Renders Muse excluded built-ins + subagent note + room agent definitions (v1.0.42: muse-spark-1.3 default).
std::vector<std::string> muse_excluded_tools();
// A catalog model a Muse child may run (v1 worker_types.offered): its id, the effort levels it offers, and the
// catalog's default effort for it (used only when the model offers no medium).
struct MuseChildModel {
    std::string id;
    std::vector<std::string> efforts;
    std::string default_effort;
};
// Stages the room's agent definitions (v1 muse_account.subagent_agents): the three roles, always at medium effort,
// and, when `child_models` is given (the account's catalog), a definition per model it offers and per effort it
// offers that model at (v1 worker_types): the plain type at the model's default (medium where offered) and one per
// effort. A model with no levels names no effort. With none (no catalog read yet), only the roles are written and
// what is there is kept, as v1 does.
Status write_muse_room(std::string_view account_home, bool include_project_tools,
                       const std::optional<std::vector<MuseChildModel>>& child_models = std::nullopt);
// The parent's instructions for its sub-agents (v1 muse_account.subagent_instructions): what they have, and, when
// `child_models` is given (the account's catalog), the types by model and effort it offers, in v1's words, so the names
// listed match the room's staged definitions (write_muse_room). With none, no typed sentence, as v1 says none.
std::string muse_subagent_instructions(
    const std::optional<std::vector<MuseChildModel>>& child_models = std::nullopt);
// The room's staged per-model/per-effort agent types (v1 worker_types, as write_muse_room stages them): {type name:
// (model, effort)}, the -effort variants first, then the plain type at its default; a name one of the three roles
// takes goes to the roles, and an unsafe name is never staged. Resolves a typed child's run when Muse reports no
// model or effort for it.
std::map<std::string, std::pair<std::string, std::string>> muse_typed_role_models(
    const std::vector<MuseChildModel>& models);
Status write_grok_room(std::string_view account_home, bool include_project_tools);
// v1.0.43 (re-f1cfac82): Acquires .session.lock (LOCK_EX | LOCK_NB) and appends + fsyncs
// subagent.control.status_updated ("closed") for unfinished children before Muse session/resume.
// The tree and the log are in the AI's own home, so their size is the AI's to choose: `give_up` is asked between
// steps, and once it answers true nothing is written and none are closed (Muse then resumes with them as it left
// them). `seen`, when given, is filled from the same pass, under the same budget: the turn count gone down and the
// admissions never started (muse_resume_read.h), for the driver's log alone. start_driver gives it kMuseSettleBudget; v1 needed none, as it settled in the AI's own driver process.
struct MuseResumeRead;
std::vector<std::string> settle_muse_session_subagents(std::string_view account_home, std::string_view session_id,
                                                       const std::function<bool()>& give_up = {},
                                                       MuseResumeRead* seen = nullptr);
inline constexpr std::chrono::milliseconds kMuseSettleBudget{500};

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
    // The launch is looked at and not made (DriverSessionManager::check_wall): nothing is written or copied for it.
    bool look_only = false;
    bool include_project_tools = true;
    unsigned max_subagents = kDefaultMaxSubagents;
    // Row 1.16: ais.json's "memory": false (SessionConfig::memory_off); wall.memory_dir is the AI's memory when on.
    bool memory_off = false;
    std::optional<int> claude_token_fd;
    // Set by start_driver when the engine's wall wrapper wraps this driver after the spec is built (a non-admin seat:
    // with no wrapper it is refused before this, and a wrapper that fails stops the start). With wall.admin, the only
    // condition under which Claude gets its permission bypass (claude_turn_flags).
    bool walled_by_engine = false;
    std::string claude_mcp_config; // --mcp-config <path> for Claude when include_project_tools is true
    std::string mcp_config_dir;    // engine-owned read-only directory granted inside the seat wall
    WallOptions wall;
    std::map<std::string, std::string> base_env;
};

// Row 1.16: the roster's memory and the session's effort, as each harness takes them in v1.0.80.
//
// Claude: v1's driver gives the Agent SDK flag settings with the AI's memory as Claude's auto-memory directory
// (drivers/claude/src/memory.ts withMemory, {autoMemoryDirectory: dir}), or, with memory off, {autoMemoryEnabled:
// false}; the SDK hands flag settings to the CLI as --settings <json>. No memory directory and memory not off: none.
std::vector<std::string> claude_memory_settings_args(std::string_view memory_dir, bool memory_off);
// Claude: the session's effort as the Agent SDK 0.3.322 passes it (sdk.mjs: `--effort=<level>`, one argument, so a
// value can never be read as a flag of its own). None when the session has no effort.
std::vector<std::string> claude_effort_args(std::string_view effort);
// Codex with memory off: its own memories off, neither written from its threads nor read into them
// (drivers/rpc/nexus_rpc/codex_account.py MEMORY_OFF), each a `-c` override.
inline constexpr std::array<std::string_view, 3> kCodexMemoryOff = {
    "features.memories=false", "memories.generate_memories=false", "memories.use_memories=false"};

// Pure launch builder producing sanitized env + walled argv for all 5 harnesses + Mock.
Status build_launch_spec(const HarnessLaunchOptions& opts, HarnessLaunchSpec& out);

} // namespace nexus::app::drivers
