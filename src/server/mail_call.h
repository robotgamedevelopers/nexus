// Server-brokered minimal Mox email tool (nexus_mail, roadmap t-v1-mail-min):
//   - AI calls nexus_mail with only {action, folder, uid, to, subject, body, limit} — never a credential or AI selector.
//   - nexus-server resolves the calling AI's own Mox mailbox address, host, ports, TLS setting, and MOX_* secret name
//     from nexus-config/credentials.json via decideCredential(..., op="mail").
//   - nexus-server runs the IMAP/SMTP client in a child process with only that AI's password injected by
//     nova-secrets exec --only <MOX_KEY> --store <store> [--key <keyFile>] [--as <seat>] bridged into
//     NEXUS_MOX_PASSWORD inside /bin/sh, never exposing passwords or AUTH data to any AI or driver process.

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

// Explicit refusal returned whenever a caller attempts to name another AI, account, mailbox, or credential.
inline constexpr const char* kMailCrossAiRefusal =
    "Refused: nexus_mail uses only this AI's own server-held Mox mailbox credential; naming another AI or credential is not allowed.";

// Validated arguments for one nexus_mail call (no credential or AI selector).
struct MailRequest {
    std::string action;               // "list", "read", "send", "reply"
    std::string folder = "INBOX";     // mailbox folder for "list", "read", "reply"
    std::string uid;                  // digits [0-9]{1,20}, required for "read", "reply"
    std::vector<std::string> to;      // recipients: required for "send", optional override for "reply"
    std::string subject;              // max 250 chars, no CR/LF; required for "send", optional on "reply"
    std::string body;                 // max 64000 bytes; required for "send", "reply"
    int limit = 20;                   // optional for "list" (1..50)
};

// Where nova-secrets and Python live for server-side execution; tests override these to run offline.
struct MailSecretsConfig {
    std::string novaSecrets = "nova-secrets";
    std::string store;
    std::string keyFile;
    std::string seat = "nexus-server";
    std::string python = "python3";
    std::string home;
    std::string path = "/opt/homebrew/bin:/usr/local/bin:/usr/bin:/bin";
};

using MailRunner = std::function<nexus::CommandResult(const nexus::Command&, int, std::string_view)>;
using MailLogger = std::function<void(const std::string& line)>;

// Default server secrets configuration (~/.config/nova-secrets/store, optional nexus-server.key, seat nexus-server).
MailSecretsConfig defaultMailSecrets(const std::string& home, const std::string& binDir = {});

// Parse raw JSON tool arguments, rejecting unknown keys and returning kMailCrossAiRefusal if any forbidden
// credential/AI selector or MOX_* reference is supplied.
bool parseMailRequestJson(std::string_view jsonText, MailRequest& out, std::string& why);

// Validate fields of a MailCall protocol message into MailRequest.
bool validateMailCall(const driver::MailCall& call, MailRequest& out, std::string& why);

// Build the isolated command and stdin JSON payload for one resolved Mox credential and validated request.
bool buildMailCommand(const std::string& ai, const CredentialAnswer& cred, const MailSecretsConfig& secrets,
    const MailRequest& req, const std::vector<std::string>& inheritedEnv, nexus::Command& cmd,
    std::string& stdinJson, std::string& why);

// Format one secret-free broker log line (`nexus mail: ai=... address=... action=... result=...`).
std::string mailLogLine(std::string_view ai, std::string_view address, std::string_view action, std::string_view result);

// Execute a prepared Mail command and return a BusResult (never leaking passwords or AUTH lines).
driver::BusResult runMailCommand(const std::string& nonce, const std::string& ai, const std::string& address,
    const MailRequest& req, const nexus::Command& cmd, const std::string& stdinJson, const MailRunner& runner,
    const MailLogger& logger);

// Synchronous preparation on the server loop: validates `call`, reads `credentialsPath` via readCredentialsFile,
// resolves `ai`'s own `mail` credential via decideCredential(op="mail"), and returns either an immediate BusResult
// refusal OR a closure suitable for off-loop execution via Drivers::startFileJob.
std::variant<driver::BusResult, std::function<driver::BusResult()>> prepareMailCall(
    policy::Host& policyHost, const std::string& bundlePath, const std::string& credentialsPath,
    const std::string& ai, bool admin, const MailSecretsConfig& secrets, const driver::MailCall& call,
    const MailRunner& runner, const MailLogger& logger);

} // namespace nexus::server
