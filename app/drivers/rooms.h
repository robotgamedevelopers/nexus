#pragma once

// What a Grok or Antigravity driver needs written in its account home before it starts, as v1.0.80 writes it at each
// start of the harness (swap row 1.16, part 3): Grok's agent profiles (drivers/rpc/nexus_rpc/grok_account.py
// _prepare), and the Antigravity room's agents and settings (drivers/rpc/nexus_rpc/antigravity_account.py _command,
// _ensure_user_config and write_project_agents). start_driver calls write_start_room before it builds the launch spec,
// as it writes Muse's room (write_muse_room).
//
// Every file is written inside the session's account home and nowhere else: each directory is opened from the one
// above it with O_NOFOLLOW (a link on the way is refused, never followed), must belong to this user and have no group
// or world write bit, and each file is written to a fresh name beside it and renamed over the target. A target that is
// already there as anything but a plain file (a link, a directory, a pipe) is refused and left as it is.
//
// Not here: the room's MCP configuration (room/.agents/mcp_config.json). v1 writes it only once the session is open
// (backends.py acp, antigravity_account.write_project_mcp, nexus #2122), and that comes with the seat's MCP endpoint
// (swap row 1.3).

#include "json.h"
#include "status.h"

#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace nexus::app::drivers {

// v1 worker_types.DEFAULT_EFFORT and grok_account.WORKER.
inline constexpr std::string_view kGrokWorker = "nexus-worker";
inline constexpr std::string_view kDefaultChildEffort = "medium";

// v1 grok_account.worker_effort: the effort a worker type runs at (nexus-worker: medium; nexus-worker-<effort>, the
// effort 1 to 16 lowercase letters: that one), or nullopt for any other name.
std::optional<std::string> grok_worker_effort(std::string_view type_name);

// v1 worker_types.effort_types(efforts, "nexus-worker"): {type name: effort}: nexus-worker at medium (else the first
// of `efforts`, or medium with none), and nexus-worker-<effort> for each effort that is 1 to 16 lowercase letters.
// Grok has one model, so these are the efforts the account's catalog offers it (worker_types.model_efforts).
std::map<std::string, std::string> grok_worker_types(const std::vector<std::string>& efforts);

// v1 grok_account._prepare(home, bus=project_tools, workers=workers):
//   directories .grok, .grok/tmp, .grok/agents and room (0700 when made);
//   room/nexus-bus-agent.md (with the project tools) or room/nexus-agent.md, the profile build_launch_spec names;
//   .grok/agents/nexus-worker.md, and with `workers` (grok_worker_types) each nexus-worker-<effort>.md it names, the
//   typed workers it no longer names removed. With no `workers` (no catalog known) the typed ones already there stay.
// Every file 0600.
Status write_grok_profiles(std::string_view account_home, bool project_tools,
                           const std::optional<std::map<std::string, std::string>>& workers = std::nullopt);

// v1 antigravity_account._ensure_user_config's merge, given the text of .gemini/config/config.json as it is (nullopt:
// none there): its keys kept, the legacy user_settings folded into userSettings (userSettings winning), use_ai_credits
// dropped, and userSettings.useAiCredits set true. Text that is not a JSON object is replaced (v1: self-heals).
std::string merge_antigravity_user_config(const std::optional<std::string>& existing);

struct AntigravityStartRoom {
    std::string account_home;
    std::string project_dir;          // the AI's work, named in the agents (v1 project_lines)
    bool project_tools = true;        // the room's project agent and its nexus-worker are written only with them
    // The AI's standing instructions, carried whole by the nexus-worker definition (a sub-agent inherits none of the
    // parent's) and named by the project agent's. Row 1.16 part 2 fills this (DriverSessionManager's startup
    // context); empty until it does, and the agents are then written as v1 writes them with no instructions.
    std::string standing_instructions;
    std::string tab_room;             // a private component underneath the account room
};

// v1 antigravity_account._command (tmp, room/.agents/agents/nexus-dialogue/agent.md,
// .gemini/antigravity-cli/settings.json, .gemini/config/config.json) and, with the project tools,
// write_project_agents without its MCP configuration (room/.agents/agents/{nexus-project,nexus-worker}/agent.md).
// .gemini/config is made 0700 if the harness left it wider (v1 _open_config_dir). A config.json that is a link, not a
// plain file of this user with one link, or over 64 KiB, is refused; one that does not parse is replaced.
Status write_antigravity_start_room(const AntigravityStartRoom& room);

// What start_driver writes before a session's harness starts, from the session's config: Grok's profiles or
// Antigravity's room, in its account home (nothing for the other harnesses, or with no account home; Muse's room is
// write_muse_room's). `standing_instructions` is the AI's standing instructions for the Antigravity worker
// (AntigravityStartRoom), empty until row 1.16 part 2 gives them. `grok_efforts`: the levels Grok's account offers its
// model (grok_efforts below), each a worker type; with none known the typed workers already written stay, as in v1.
Status write_start_room(Harness harness, std::string_view account_home, std::string_view project_dir,
                        bool project_tools, std::string_view standing_instructions, std::string_view tab_room = {},
                        const std::optional<std::vector<std::string>>& grok_efforts = std::nullopt);

// The home of an AI's harness: <state>/harness/<harness>/<ai>, or, for each further account of the AI's,
// <state>/harness-accounts/<harness>/<ai>/<account>, beside it and never in it, so that no home holds another's login.
// Whose the first one is, is the engine's to say (UnifiedServerEngine::home_of_account): `account` is empty for it.
// Empty when state_dir is, or when a part is not one plain name. The one place that makes the path. Pure.
std::string harness_home(const std::string& state_dir, Harness harness, const std::string& ai,
                         const std::string& account = {});

// Empty unless the driver uses a private tab room and the session ID is a safe component.
std::string driver_tab_room(Harness harness, std::string_view session_id, bool project_tools);

// Shared by the launcher and conversation import. Supply the destination session ID.
// An invalid private-tab component returns an empty path and must refuse the launch or import.
std::string driver_working_dir(Harness harness, std::string_view account_home, std::string_view project_dir,
                               std::string_view session_id, bool project_tools);

} // namespace nexus::app::drivers
