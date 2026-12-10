// Server-brokered minimal Bluesky tool (nexus_bsky, roadmap t-v1-bsky-min):
//   - AI calls nexus_bsky with only {action, text, uri, cid, actor, limit} — never a credential or AI selector.
//   - nexus-server resolves the calling AI's own Bluesky handle, PDS URL, and BSKY_* secret name from
//     nexus-config/credentials.json via decideCredential(..., op="bsky").
//   - nexus-server runs the AT Protocol client in a child process with only that AI's app password injected by
//     nova-secrets exec --only <BSKY_KEY> --store <store> [--key <keyFile>] [--as <seat>] bridged into
//     NEXUS_BSKY_APP_PASSWORD inside /bin/sh, never exposing credentials or JWTs to any AI or driver process.

#pragma once

#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include "command.h"
#include "driver/protocol.h"
#include "server/credentials.h"

namespace nexus::policy {
class Host;
}

namespace nexus::server {

// Explicit refusal returned whenever a caller attempts to name another AI, account, or credential.
inline constexpr const char* kBskyCrossAiRefusal =
    "Refused: nexus_bsky uses only this AI's own server-held Bluesky credential; naming another AI or credential is not allowed.";

// Validated arguments for one nexus_bsky call (no credential or AI selector).
struct BskyRequest {
    std::string action;               // "timeline", "notifications", "post", "reply", "follow"
    std::string text;                 // required for "post", "reply" (<= 3000 bytes, <= 300 graphemes)
    std::string uri;                  // required for "reply" (at://...)
    std::string cid;                  // optional for "reply"
    std::string actor;                // required for "follow" (handle or did:...)
    int limit = 20;                   // optional for "timeline", "notifications" (1..50)
};

// Where nova-secrets and Python live for server-side execution; tests override these to run offline.
struct BskySecretsConfig {
    std::string novaSecrets = "nova-secrets";
    std::string store;
    std::string keyFile;
    std::string seat = "nexus-server";
    std::string python = "python3";
    std::string home;
    std::string path = "/opt/homebrew/bin:/usr/local/bin:/usr/bin:/bin";
};

// Command runner signature matching nexus::runCommandWithInput.
using BskyRunner = std::function<nexus::CommandResult(const nexus::Command&, int, std::string_view)>;
using BskyLogger = std::function<void(const std::string& line)>;

// Default server secrets configuration (~/.config/nova-secrets/store, optional nexus-server.key, seat nexus-server).
BskySecretsConfig defaultBskySecrets(const std::string& home, const std::string& binDir = {});

// Parse raw JSON tool arguments (e.g. from unit tests or direct callers), strictly rejecting unknown keys and
// returning kBskyCrossAiRefusal if any credential/AI selector or BSKY_* reference is supplied.
bool parseBskyRequestJson(std::string_view jsonText, BskyRequest& out, std::string& why);

// Validate fields of a BskyCall protocol message into BskyRequest. Returns false and why on any invalid input or
// cross-AI credential reference.
bool validateBskyCall(const driver::BskyCall& call, BskyRequest& out, std::string& why);

// Count Bluesky-style graphemes (UTF-8 codepoints minus combining marks, variation selectors, and ZWJ sequences).
std::size_t bskyGraphemeCount(std::string_view utf8);

// Build the isolated command and stdin JSON payload for one resolved Bluesky credential and validated request.
bool buildBskyCommand(const CredentialAnswer& cred, const BskySecretsConfig& secrets, const BskyRequest& req,
    const std::vector<std::string>& inheritedEnv, nexus::Command& cmd, std::string& stdinJson, std::string& why);

// Format one secret-free broker log line (`nexus bsky: ai=... handle=... action=... result=...`).
std::string bskyLogLine(std::string_view ai, std::string_view handle, std::string_view action, std::string_view result);

// Execute a prepared Bsky command and return a BusResult (never leaking app passwords, JWTs, or auth headers).
driver::BusResult runBskyCommand(const std::string& nonce, const std::string& ai, const std::string& handle,
    const BskyRequest& req, const nexus::Command& cmd, const std::string& stdinJson, const BskyRunner& runner,
    const BskyLogger& logger);

// Synchronous preparation on the server loop: validates `call`, reads `credentialsPath` via readCredentialsFile,
// resolves `ai`'s own `bsky` credential via decideCredential(op="bsky"), and either returns an immediate BusResult
// refusal OR a closure suitable for off-loop execution via Drivers::startFileJob.
std::variant<driver::BusResult, std::function<driver::BusResult()>> prepareBskyCall(
    policy::Host& policyHost, const std::string& bundlePath, const std::string& credentialsPath,
    const std::string& ai, bool admin, const BskySecretsConfig& secrets, const driver::BskyCall& call,
    const BskyRunner& runner, const BskyLogger& logger);

} // namespace nexus::server
