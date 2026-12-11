// The server's side of the credential choice (policy/rules/server/credentials.star, docs/policy.md "Credentials"):
// which GitHub login and ssh key an AI's call of nexus_github, nexus_ssh or git-connect runs on, and whether it may
// run at all. The choice itself is the server policy's (Glenn, 2026-11-30: behaviour lives in hot-reloaded Starlark,
// the C++ holds generic primitives); this is the read of nexus-config/credentials.json, owner-only, its strict JSON
// (one object, no key twice), the call to decide("credentials"), and the check of what comes back before the server
// injects the named nova-secrets key into the child it starts. Names only, never a value, anywhere here.
//
// models/Credentials.tla is the model of the decision; tests/server/credentials_walk.cpp drives decideCredential and
// CredentialsTrace.tla checks its traces.
#pragma once

#include <map>
#include <string>
#include <string_view>

namespace nexus::policy {
class Host;
}

namespace nexus::server {

// The configuration's name under the server's nexus-config/.
inline constexpr const char* kCredentialsFile = "credentials.json";

// Every refusal's prefix.
inline constexpr const char* kCredentialsRefused = "CREDENTIALS REFUSED";

// One call: a GitHub call of `ai`'s on `target` (owner/name; `write` for a push or any other write), an ssh call to
// `target` (a host), or a git-connect call ("git") on `target` (owner/name; `write` for a push) toward the git host
// `host`. `admin` is whether `ai` is the admin AI (ais.json, as the server decides it).
struct CredentialAsk {
    std::string op;  // "github", "ssh", "git", "bsky", "discord", or "mail"
    std::string ai;
    bool admin = false;
    std::string target;
    bool write = false;
    std::string host{}; // "git": the git host, as the server read it from the repository's configured remote
};

// github.com as a git host: the one git-connect reached before there was a list, and the only one whose identity may
// be the default's.
inline constexpr const char* kGitHubHost = "github.com";

// The decision. outcome is "ran" (kind, name, account, secret, from, plus pds when kind is "bsky", api when Discord
// overrides the REST API base URL, and host/imapPort/smtpPort/tls when kind is "mail"), "refused-grant",
// "refused-credential", "refused-config" (credentials.json does not parse: why names the place), "refused-host" (a
// "git" call toward a host that is not on the closed list of git hosts) or "refused-policy" (the policy failed or
// answered something this check refuses: why says what). A "git" call that runs names an ssh identity (kind "ssh"),
// and toward any host but github.com one from the AI's own entry (from "ai"): whatever the policy answers, the default's
// never runs there. why starts with kCredentialsRefused whenever
// it does not run. line is the decision as one line of the server's log, names only.
struct CredentialAnswer {
    std::string outcome;
    std::string kind, name, account, secret, from;
    std::string pds;
    std::string host, imapPort, smtpPort, tls;
    std::string why;
    std::string line;
    std::string api{};
    bool ran() const { return outcome == "ran"; }
};

// The text of credentials.json at `path`, read as the server reads a file only it may change: not followed if a link,
// a regular file owned by this login and writable by no one else, at most 1 MiB. True with present false when there is
// no file (nothing is configured, so every call is refused naming what to add); false and why on anything else.
bool readCredentialsFile(const std::string& path, std::string& text, bool& present, std::string& why);

// The server policy's decision for `ask` on the file's text (`present` false: there is none). Pure: no file, clock,
// socket or process; the policy is the one `host` runs from `bundlePath` (the packaged rules when there is none).
CredentialAnswer decideCredential(policy::Host& host, const std::string& bundlePath, const CredentialAsk& ask,
    std::string_view text, bool present);

// What the configuration gives each AI, by name only (`credentials show`): `ais` is every AI the server knows and
// whether it is the admin. Empty and why when the policy fails.
std::string showCredentials(policy::Host& host, const std::string& bundlePath, std::string_view text, bool present,
    const std::map<std::string, bool>& ais, std::string& why);

// Whether `name` can be a nova-secrets key's name ([A-Za-z_][A-Za-z0-9_]{0,127}): what the server checks of a
// policy's answer before it injects it into a child.
bool isSecretName(std::string_view name);

} // namespace nexus::server
