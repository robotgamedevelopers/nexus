#pragma once

// Renewing a Claude sign-in, part one: what the renewal reads and decides that holds no credential.
//
// v1's renewer is the helper src/server/nexus-claude-auth (docs/secrets.md, "Renewing a Claude login";
// models/Renewal.tla), as v1 #2140 (main 99cccbb54, after v1.0.80) left it for Claude Code 2.1.353. This file ports,
// with v1's test cases (tests/server/claude_auth_settings_test.py):
//   - the OAuth settings read from the installed Claude CLI (oauth_settings): the token endpoint and client id the CLI
//     itself posts its refresh with, from either of the two forms the CLI's file has held;
//   - when a renewal is due (due);
//   - how the token endpoint's answer is classified (classify);
//   - the harness update's check that a new Claude CLI is one the renewal can run on (the `settings` operation, which
//     v1 runs from the driver's --check; #2140 made the check find the helper that reads it).
// The journal, the request and the save, which hold the refresh token, are the next part (app/vault's SecretBytes).
//
// Nothing here runs a program, sleeps or touches the network. read_claude_oauth_settings_at and
// with_claude_renewal_check read a file (the Claude CLI, some hundreds of megabytes): call them only from a job or a
// harness update's port, never on the engine's event loop.

#include "harness_update.h"
#include "status.h"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace nexus::app::drivers::claude_renewal {

// The renewal's settings, read from the installed CLI. Public constants of the CLI, never a credential.
struct OAuthSettings {
    std::string token_url;
    std::string client_id;
    bool operator==(const OAuthSettings& o) const { return token_url == o.token_url && client_id == o.client_id; }
};

// The production pair the CLI has held since Claude Code 2.1.337 (v1 KNOWN_TOKEN_URL, KNOWN_CLIENT_ID).
inline constexpr std::string_view kKnownTokenUrl = "https://platform.claude.com/v1/oauth/token";
inline constexpr std::string_view kKnownClientId = "9d1c250a-e61b-44d9-88ed-5944d1962f5e";

// The settings in the bytes of a Claude CLI's file, or none when a renewal could not run on it (v1's exit 17).
//
// Source text (up to Claude Code 2.1.337): exactly one production object (it begins
// `{BASE_API_URL:"https://api.anthropic.com"`), cut at the next object's BASE_API_URL and at 8192 bytes, holding
// exactly one TOKEN_URL and one CLIENT_ID; its values are the authority.
// Compiled (2.1.339 on): no production object. Taken only when the file holds no source-text key at all (no
// `TOKEN_URL:"`, no `CLIENT_ID:"`), and then the known pair only when each value is in the file exactly once. The
// bytes beside a value are the neighbouring string's in the CLI's string pool and decide nothing (Claude Code 2.1.353:
// `/active_config` came to follow the token URL, v1 read it as a longer URL and refused every renewal).
// Either way the token URL is on a Claude or Anthropic host (claude.ai, *.claude.com, *.anthropic.com, no port, no
// user part), or none.
std::optional<OAuthSettings> read_claude_oauth_settings(std::string_view cli_file);

// The largest CLI file read: Claude Code's single binary is some hundreds of megabytes. Over it, refused.
inline constexpr std::uint64_t kMaxCliBytes = 1ULL << 30;

// The same, of the file at `program`: opened once (links followed, as the CLI is run, and never waiting on a FIFO),
// and that open file is what is checked and read: a regular file of 1 to `max_bytes` bytes. Anything else (missing,
// unreadable, a directory, a FIFO or device, empty, over the bound) gives none. Blocking file I/O: see the top.
std::optional<OAuthSettings> read_claude_oauth_settings_at(const std::string& program,
                                                           std::uint64_t max_bytes = kMaxCliBytes);

// Whether `url` is an https URL on Claude's own hosts (v1 on_claude_hosts).
bool on_claude_hosts(std::string_view url);

// When a renewal is due (v1 due). Times are milliseconds since 1970, `now_ms` an argument (never read here).
inline constexpr double kAccessMarginMs = 60.0 * 1000.0;          // a token is given out only with this much left
inline constexpr double kRenewAt = 0.5;                            // renewed at half the access token's life
inline constexpr double kAssumedLifeMs = 8.0 * 60.0 * 60.0 * 1000.0; // the life of a grant saved with no start time
struct DueInput {
    double expires_at_ms = 0;               // the stored grant's end (validated: finite and above 0)
    std::optional<double> obtained_at_ms;   // when it was obtained, if the store says (any value; checked here)
    bool busy = false;                      // a driver holds work on the account: renewed only once the token ended
    bool forced = false;                    // a driver's token was refused while the store holds a login (--now)
    double now_ms = 0;
};
bool renewal_due(const DueInput& in);

// The token endpoint's answer (v1 classify). Granted: a 200. Revoked: the provider ended this login (400 or 401 with
// error invalid_grant, as a string or as error.type, and no truthy error_uri: with one the account is held and its
// refresh token kept). Refused: it answered and spent nothing (another 4xx, or 503). Unknown: anything else.
// `body` is read only when the status is not 200: a refusal's body holds no credential.
enum class Answer { Granted, Revoked, Refused, Unknown };
Answer classify_token_answer(int status, std::string_view body);
std::string_view answer_name(Answer a);

// The harness update's check for Claude (v1 `nexus-claude-auth settings`, run by the driver's --check, and #2140's
// helperOfProgram): `ports` with its run_canary extended so that, for the harness "claude", the candidate program the
// canary is given is read as the renewal reads it, after the canary's own rows. A candidate the renewal could not run
// on is refused by a failing Status (the updater rolls back and records the version as broken), whatever the rows
// said and even when no AI row came back. v2 holds no separate helper to look for: the check reads the program it is
// handed, through its links (the updater relinks `program` to the staged binary), so it cannot miss the way v1's
// did, looking beside a program inside Nexus.app. Other harnesses' canaries are left exactly as they were.
// The ports returned carry the seal (UpdatePorts::claude_renewal_checked) without which the updater refuses to update
// Claude at all, so the check cannot be left out.
UpdatePorts with_claude_renewal_check(UpdatePorts ports);

} // namespace nexus::app::drivers::claude_renewal
