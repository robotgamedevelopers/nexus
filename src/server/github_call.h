// nexus_github in nexus-server: the server policy decides a call (policy/rules/server/github.star: which gh calls an
// AI may make, on which repository, and whether each writes), and this builds what runs it: gh with GH_TOKEN injected
// from a nova-secrets name, an empty GH_CONFIG_DIR, prompts off, and none of the login's GH_* or GITHUB_* settings. The
// token is never on an argv or in a file: `nova-secrets exec --only KEY` adds it to the environment of the one process.
//
// Glenn, 2026-11-30: the C++ server holds only generic primitives and behaviour lives in hot-reloaded server Starlark.
// So the allowlists are in github.star, and this file holds the run, the decision's shape, and a floor no policy
// moves: gh's auth, config, extension and alias commands never run with the token, and no --jq names the environment.
//
// The decision's `access` is what the caller checks the credential's grant against: each repository (owner/name, or
// empty for an account-wide call such as the user, search or a GraphQL mutation) and whether it writes. Run gh in an
// empty folder of the call's own, never in a git checkout (gh would take the repository from it).
//
// No OS, no time, no processes: the policy host and string work only.

#pragma once

#include <cstddef>
#include <string>
#include <vector>

namespace nexus::policy {
class Host;
}

namespace nexus::server {

// One repository a call reaches. `repository` is owner/name, or empty for a call that reaches no one repository
// (the account's own view, search, a GraphQL query or mutation): a write with no repository needs a grant that holds
// for every repository the credential reaches.
struct GithubAccess {
    std::string repository;
    bool writes = false;
};

// A release's file: args[index] names a file in the AI's home, which the caller copies into the call's own folder
// (outside any .git, checked where it is open) before gh runs; placeFiles puts the copies in. `label` is gh's
// `#label`, or empty with hasLabel false.
struct GithubFile {
    std::size_t index = 0;
    std::string path;
    std::string label;
    bool hasLabel = false;
};

// The server policy's answer. Refused: `refused` is one line for the AI, and nothing else is set. Allowed: for a gh
// call, `args` are gh's arguments (without "gh"); for a release, `args` is the whole command of the repository's own
// release tool, run in its release checkout; for a git operation, `args` is empty. `operation` is the log's name for
// the call (never a flag's value or a body).
struct GithubDecision {
    bool allowed = false;
    std::string refused;
    std::vector<std::string> args;
    std::string operation;
    std::vector<GithubAccess> access;
    std::vector<GithubFile> files;
    // A git operation asked by host or by remote (githubGit): the git host of the closed list it reaches, as the
    // policy answered it, and the repository the policy read from the remote. Empty and 0 for every other decision,
    // and for a git operation that names no host: that one reaches github.com (ssh_call.h gitHubTarget).
    std::string gitHost, gitAddress, gitUser, gitHostKey, gitRepository;
    int gitPort = 0;
    bool writes() const;
};

// decide("github_call"): an AI's nexus_github call, `args` as it gave them. `home`: the conversation has a home a
// release's files may come from. A policy that fails, or answers anything but a refusal or a well-formed call, is a
// refusal saying so; then the floor (githubFloor) on what it allowed.
GithubDecision githubCall(policy::Host& host, const std::string& bundle, const std::vector<std::string>& args,
    bool home);

// decide("github_release"): a release of `repository` at `version` (vMAJOR.MINOR.PATCH[-PRERELEASE]) from `commit`
// (its full hash), by the repository's own release tool. `files` are the release checkout's files that exist, as
// paths relative to its root (the policy names a tool by the file that marks it). Always a write.
GithubDecision githubRelease(policy::Host& host, const std::string& bundle, const std::string& repository,
    const std::string& version, const std::string& commit, const std::vector<std::string>& files);

// decide("github_git"): what git-connect's clone, fetch or push of `repository` reaches; a push writes.
enum class GitOperation { Clone, Fetch, Push };
GithubDecision githubGit(policy::Host& host, const std::string& bundle, GitOperation operation,
    const std::string& repository);
// The same toward a git host of the closed list (policy/rules/server/git_hosts.star: github.com, and the hosts of
// git_hosts in the server profile's config.json), named one of two ways. By `remote`, the repository's configured
// remote as the server holds it (git@host:owner/name.git, ssh://git@host/owner/name.git, https://github.com/owner/name,
// each with or without .git): the policy reads the host and the repository from it. By `gitHost` and `repository`.
// Either way the decision names the target (gitHost, gitAddress, gitUser, gitPort, gitHostKey) and gitRepository, and a
// host that is not on the list is refused: the walled side never adds one. Whatever the policy answers, a target ssh
// could read as an option, one with no pinned key name, or one that is not the host asked for is a refusal.
GithubDecision githubGitRemote(policy::Host& host, const std::string& bundle, GitOperation operation,
    const std::string& remote);
GithubDecision githubGitHost(policy::Host& host, const std::string& bundle, GitOperation operation,
    const std::string& gitHost, const std::string& repository);

// Why gh may not run `args` whatever the policy says, or empty: gh's auth, config, extension and alias commands (they
// print, keep or run code with the credential), and a --jq/-q expression that names the environment (ENV or env
// anywhere in it), where GH_TOKEN is.
std::string githubFloor(const std::vector<std::string>& args);

// Put a release's copies in: `copies[i]` is where decision.files[i] was copied, and its argument becomes that path
// with the file's #label after it. False, and why, when the counts differ or a copy's path is empty.
bool placeFiles(GithubDecision& decision, const std::vector<std::string>& copies, std::string& why);

// Where the token comes from: the nova-secrets program, the name of the value (its key), and the store, with the
// key file and seat when the machine's own defaults are not meant.
struct TokenSource {
    std::string novaSecrets = "nova-secrets";
    std::string key;
    std::string store;
    std::string keyFile;
    std::string seat;
};

// What the caller starts: argv[0] with argv, in exactly env (nothing inherited beyond it).
struct GithubCommand {
    std::vector<std::string> argv;
    std::vector<std::string> env;
};

// The command that runs `command` (gh and its arguments, or a release tool) with GH_TOKEN set from `source`:
//   nova-secrets exec --only KEY --store STORE [--key FILE] [--as SEAT] -- [bridge] command...
// where the bridge, when KEY is not GH_TOKEN itself, is a fixed /bin/sh line that copies $KEY to GH_TOKEN and unsets
// KEY (the value never appears on an argv). The environment is `inherited` without any GH_* or GITHUB_* variable or
// KEY, then GH_CONFIG_DIR=configDir (an empty directory the caller made for the call), GH_PROMPT_DISABLED=1 and
// NO_COLOR=1. False, and why, for a KEY that is not a plain variable name, an empty store, a configDir that is not an
// absolute path, or an empty command.
bool tokenCommand(const TokenSource& source, const std::string& configDir, const std::vector<std::string>& command,
    const std::vector<std::string>& inherited, GithubCommand& out, std::string& why);

// tokenCommand for gh: `gh` (its path) then the decision's arguments. The floor is checked again here.
bool ghCommand(const TokenSource& source, const std::string& configDir, const std::string& gh,
    const GithubDecision& decision, const std::vector<std::string>& inherited, GithubCommand& out, std::string& why);

} // namespace nexus::server
