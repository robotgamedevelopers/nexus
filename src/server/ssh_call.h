// nexus_ssh and git-connect inside nexus-server: the C++ primitives only (Glenn, 2026-11-30: "if we can do work in
// starlark vs. C++, it's better, faster, easier to change"). Which machine a name reaches, its address and user, and
// every refusal about the fleet are the server policy's (policy/rules/server/fleet.star, decide("ssh_target")); this
// file holds what no policy can change:
//
//   the request's shape   checkSshRequest: the checks tools/secrets/ssh.go made before it ran anything (a fleet name
//                         that cannot be read as an option, a command for run, ssh_here for run only, a remote path
//                         that is no option, a file named in the home, a timeout of at most 10 minutes)
//   the target's floor    checkSshTarget: whatever the policy answers, an address and a user that ssh cannot read as
//                         an option or a second argument
//   the plan              sshCallPlan and gitConnectPlan: the processes one call runs, as data, in order, each with its
//                         whole environment (nothing inherited), so a test reads every argv without running one
//
// The key. The AI never holds one, and neither does the server login's ssh setup: no ~/.ssh, no ssh config (-F
// /dev/null), no login agent. Each call starts its own ssh-agent on a socket in the call's own folder, loads the one key
// the central credential config names into it with `nova-secrets exec --only NAME` (the value reaches ssh-add on its
// standard input from a shell builtin, so it is in no argv and no file), writes the key's public half beside it, and
// runs ssh or scp with IdentitiesOnly=yes, IdentityFile=<that public half> and IdentityAgent=<that socket>: the agent
// signs, and only with that key. The agent is stopped when the call ends and the folder removed. Which key name a call
// uses is the credential resolution's (not here).
//
// IdentityAgent names the call's own socket rather than `none`: with `none` ssh could reach no agent at all, and the key
// would have to be a file. Naming the socket shuts out the login's agent just as surely (SSH_AUTH_SOCK is ignored
// when IdentityAgent is set, and every step's environment is given whole, so the login's is never inherited).
//
// ssh_here (from PR #481): a script written to be started on one machine and to ssh to its bench (calibration/bench.sh)
// runs whole on the bench, its ssh to that bench a local sh -c; kSshHereShim and kSshHereWrap are the shell text, as
// tools/secrets/ssh.go had them.
//
// Tests: tests/server/ssh_call_test.cpp. No process is run there but /bin/sh for the shim (its functional group).

#pragma once

#include <cstddef>
#include <string>
#include <vector>

namespace nexus::server {

// A nexus_ssh call's arguments, as the AI gives them (drivers/claude/src/ssh.ts): action run, copy_to or copy_from.
struct SshRequest {
    std::string action;
    std::string host;    // the fleet machine, by its tailscale name (resolved by the policy)
    std::string command; // run
    std::string path;    // copy_to and copy_from: the file in the AI's home
    std::string remote;  // copy_to and copy_from: the path on the machine
    bool sshHere = false;
    int timeoutSeconds = 0; // 0: kSshTimeoutSeconds
};

inline constexpr int kSshTimeoutSeconds = 600;
inline constexpr std::size_t kSshOutputLimit = 131072;
inline constexpr int kSshConnectTimeoutSeconds = 15;

// Empty when the request's shape is good, else the refusal for the AI, word for word as ssh.go's where it had one.
// Nothing about whether the host is in the fleet: that is the policy's.
std::string checkSshRequest(const SshRequest& request);

// Where a call reaches: the policy's answer to decide("ssh_target").
struct SshTarget {
    std::string host;         // the fleet name the AI gave, as ssh_here's shim and the log name it
    std::string address;      // what ssh connects to: a name or an IPv4 address
    std::string user;         // the login on that machine, from the inventory
    std::string hostKeyAlias; // the name its key has in the known_hosts file; empty: the address
};

// Empty when ssh can take the target as it is, else why not: an address or alias that is empty, starts with '-', or
// holds anything but letters, digits, '.', '-' and '_' (no '@', ':' or space); a user that is not a plain login name.
std::string checkSshTarget(const SshTarget& target);

// The key a call loads: `nova-secrets exec --only <name>`, with the environment nova-secrets needs to open its store
// (NOVA_SECRETS_STORE, NOVA_SECRETS_KEY, NOVA_SECRETS_SEAT, ...). Any SSH_* variable in it is dropped.
struct SshKey {
    std::string novaSecrets = "nova-secrets"; // the program: a path, or a name found on the given PATH
    std::string name;                         // an environment variable name: [A-Z_][A-Z0-9_]*
    std::vector<std::string> environment;     // NAME=value entries
};

// The call's own folder (made 0700 by the caller, removed after the call) and the known_hosts file the caller supplies.
struct SshCallFolder {
    std::string dir;
    std::string knownHosts;
};

// One process of a call, in order.
struct SshStep {
    enum class Kind {
        StartAgent,    // ssh-agent -D -a <socket>: runs until StopAgent; the caller waits for the socket to appear
        LoadKey,       // nova-secrets exec --only NAME -- /bin/sh -c '... | ssh-add -': exit 0 or the call fails
        ReadPublicKey, // ssh-add -L: its standard output is written to `output`
        Transfer,      // ssh or scp: its output (both streams) is the call's, cut at kSshOutputLimit
        StopAgent,     // stop the StartAgent process (no argv)
    };
    Kind kind;
    std::vector<std::string> argv;
    std::vector<std::string> environment; // the whole environment: nothing is inherited
    std::string output;                   // ReadPublicKey: the file its standard output becomes
};

struct SshCallPlan {
    std::vector<SshStep> steps;
    std::string agentSocket;
    std::string publicKey; // the file IdentityFile names: the loaded key's public half
    int timeoutSeconds = kSshTimeoutSeconds; // 0: none (git-connect)
    std::size_t outputLimit = kSshOutputLimit;
    // copy_to: before the Transfer the caller copies the home file `stageFrom` to `staged`, through descriptors
    // checked where they are open (never its .git, never through a link out of the home), as ssh.go's copyOutOfHome.
    std::string stageFrom, staged;
    // copy_from: after a Transfer that exits 0 the caller writes `incoming` into the home at `deliverTo`, the same way
    // (ssh.go's writeIntoHome).
    std::string incoming, deliverTo;
    // git-connect: whether the service writes (git-receive-pack), for the key's choice and the log.
    bool write = false;
};

// The plan for one nexus_ssh call, or an empty plan and why (checkSshRequest, checkSshTarget, the key's name, the
// folder: absolute, no ':' or newline, short enough for a unix socket path, and the known_hosts file: absolute, never
// in a .ssh directory).
SshCallPlan sshCallPlan(const SshRequest& request, const SshTarget& target, const SshKey& key,
    const SshCallFolder& folder, std::string& why);

// The options every ssh and scp of a plan carries, in order (tests compare them).
std::vector<std::string> sshOptions(const SshTarget& target, const SshCallFolder& folder, const std::string& agentSocket,
    const std::string& publicKey);

// ssh_here's shim and its wrap on the bench (tools/secrets/ssh.go, PR #481), and the remote command that runs `command`
// inside them: sh -c of the wrap with the bench's name, the command and the shim, each single-quoted for the remote
// shell.
extern const char* const kSshHereShim;
extern const char* const kSshHereWrap;
std::string sshHereCommand(const std::string& host, const std::string& command);
// A string single-quoted for a POSIX shell.
std::string shellQuote(const std::string& text);

// git-connect (drivers/rpc/nexus_rpc/git_grant.py): the AI's git reaches a git host through the server, which runs
// ssh to it as the host's git user for one of Git's two services on one repository. The hosts are a closed list, the
// server policy's (policy/rules/server/git_hosts.star, decide("github_git")): github.com, always, and the hosts the
// server profile's config.json names under git_hosts (docs/policy.md, "Git hosts"). Nothing here knows the list: a
// plan is for the target it is given, and the caller gives only a target the policy answered.
inline constexpr const char* kGitUploadPack = "git-upload-pack";
inline constexpr const char* kGitReceivePack = "git-receive-pack";
// "owner/name" from what the AI's git asked for (owner/name, owner/name.git, a trailing '/'), or empty and why.
std::string gitRepository(const std::string& asked, std::string& why);
// github.com as git-connect reaches it: user git, port 22, its key known as github.com. The target of every call
// that names no other host.
SshTarget gitHubTarget();
inline constexpr int kGitHubPort = 22;
// The plan for one git-connect connection: StartAgent, LoadKey, ReadPublicKey, then Transfer, ssh -T to github.com
// running `<service> 'owner/name.git'` (its standard input and output are the Git protocol stream), StopAgent. `write`
// is set for git-receive-pack. An unknown service or repository is an empty plan and why.
SshCallPlan gitConnectPlan(const std::string& repository, const std::string& service, const SshKey& key,
    const SshCallFolder& folder, std::string& why);
// The same toward `target` on `port`: a git host of the closed list, as the server policy answered it (its user, its
// address, and hostKeyAlias the name its key is pinned under in the known_hosts file; never empty here, so a host's key
// is never looked up by an address). Refused, with an empty plan and why, when ssh cannot take the target as it is
// (checkSshTarget), the pinned name is missing, or the port is not 1 to 65535. For gitHubTarget() and kGitHubPort it is
// the plan above, byte for byte.
SshCallPlan gitConnectPlan(const SshTarget& target, int port, const std::string& repository,
    const std::string& service, const SshKey& key, const SshCallFolder& folder, std::string& why);

} // namespace nexus::server
