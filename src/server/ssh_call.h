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
// would have to be a file. Naming the socket shuts out the login's agent just as surely: no step's environment holds
// SSH_AUTH_SOCK at all (every environment is given whole, so the login's is never inherited); ssh-add, which reads only
// that variable, is given the call's socket on its own command line (`/usr/bin/env SSH_AUTH_SOCK=<socket> ssh-add`, and
// in LoadKey's shell text), so it reaches the call's agent and nothing else.
//
// An AI's own call (aiSshCallPlan; docs/ai-users.md "ssh"): for every AI but the admin, nexus_ssh runs here, in the
// person's server, never in the AI's driver. The call authenticates as the calling AI with its own key, ID_<NAME> in
// the seat nexus-server, to that AI's own login on the host (its unix_user, else its name), on every fleet machine
// this one included. Its agent is forwarded (ForwardAgent=<the call's socket>, never `yes`, which would forward
// whatever SSH_AUTH_SOCK names), so onward hops from the host authenticate as the same AI; the forwarded agent holds
// that one key and nothing else. The login is never glenn, nova or root (kRefusedLogins), nor the person's own.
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
    int timeoutSeconds = 0; // 0: kSshTimeoutSeconds; at most kSshMaxTimeoutSeconds
};

inline constexpr int kSshTimeoutSeconds = 600;
// The longest a call may ask for: a nexus_ssh job's wait (an hour, broker_tools.JOB_MAX_SECONDS) and its slack.
inline constexpr int kSshMaxTimeoutSeconds = 3660;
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

// The key a call loads: `nova-secrets exec --only <name> [--store S] [--key K] [--as SEAT]`, with the environment
// nova-secrets needs to open its store (NOVA_SECRETS_STORE, NOVA_SECRETS_KEY, NOVA_SECRETS_SEAT, ...). Any SSH_*
// variable in it is dropped.
struct SshKey {
    std::string novaSecrets = "nova-secrets"; // the program: a path, or a name found on the given PATH
    std::string name;                         // an environment variable name: [A-Z_][A-Z0-9_]*
    std::vector<std::string> environment;     // NAME=value entries
    std::string store{};                      // --store: the store's folder; empty: the environment's
    std::string keyFile{};                    // --key: the seat's key file; empty: the environment's
    std::string seat{};                       // --as: the seat; empty: the environment's
};

// The seat an AI's own key is in, and the key file the person's server opens it with (under the person's home).
inline constexpr const char* kAiKeySeat = "nexus-server";
inline constexpr const char* kAiKeyFile = ".config/nova-secrets/nexus-server.key";
// The logins an AI's own call never logs in as, whatever the policy or ais.json says: the person's, the fleet's own
// and root's. The person's login, whatever its name, is refused too (aiLoginRefusal).
inline constexpr const char* kRefusedLogins[] = {"glenn", "nova", "root"};

// An AI's call: who calls (its ais.json name) and the login it has on every host (its unix_user, else its name).
struct SshCaller {
    std::string ai;
    std::string login;
};

// The caller of `ai` with ais.json's unix_user `unixUser` (empty: none): the login is the user, else the name.
SshCaller aiSshCaller(const std::string& ai, const std::string& unixUser);
// The name of `ai`'s own key in the seat: ID_ and its name in capitals (ID_STELLA), or empty for a name that is not
// one ([a-z0-9][a-z0-9_-]*, as ais.json's).
std::string aiSshKeyName(const std::string& ai);
// Empty when `login` may be an AI's login on a host, else why not: not a plain login name, one of kRefusedLogins, or
// the person's own (`person`, the server's login).
std::string aiLoginRefusal(const std::string& login, const std::string& person);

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

// An AI's own call: sshCallPlan with the caller's own key (aiSshKeyName: `key.name` is replaced), the caller's own
// login (`target.user` is replaced), and the call's agent forwarded (ForwardAgent=<socket>). Refused for a caller with
// no key name or a login aiLoginRefusal refuses (`person`: the server's login). `key` gives the rest: nova-secrets, its
// environment, store, key file and seat.
SshCallPlan aiSshCallPlan(const SshRequest& request, const SshCaller& caller, const std::string& person,
    const SshTarget& target, const SshKey& key, const SshCallFolder& folder, std::string& why);

// The options every ssh and scp of a plan carries, in order (tests compare them). `forwardAgent`: the call's own agent
// is forwarded (ForwardAgent=<agentSocket>), else none is (ForwardAgent=no).
std::vector<std::string> sshOptions(const SshTarget& target, const SshCallFolder& folder, const std::string& agentSocket,
    const std::string& publicKey, bool forwardAgent = false);

// ssh_here's shim and its wrap on the bench (tools/secrets/ssh.go, PR #481), and the remote command that runs `command`
// inside them: sh -c of the wrap with the bench's name, the command and the shim, each single-quoted for the remote
// shell.
extern const char* const kSshHereShim;
extern const char* const kSshHereWrap;
std::string sshHereCommand(const std::string& host, const std::string& command);
// A string single-quoted for a POSIX shell.
std::string shellQuote(const std::string& text);

// git-connect (drivers/rpc/nexus_rpc/git_grant.py): the AI's git reaches GitHub through the server, which runs ssh to
// github.com as user git for one of Git's two services on one repository.
inline constexpr const char* kGitUploadPack = "git-upload-pack";
inline constexpr const char* kGitReceivePack = "git-receive-pack";
// "owner/name" from what the AI's git asked for (owner/name, owner/name.git, a trailing '/'), or empty and why.
std::string gitRepository(const std::string& asked, std::string& why);
// The target every git-connect call reaches: github.com, user git, its key known as github.com.
SshTarget gitHubTarget();
// The plan for one git-connect connection: StartAgent, LoadKey, ReadPublicKey, then Transfer, ssh -T to github.com
// running `<service> 'owner/name.git'` (its standard input and output are the Git protocol stream), StopAgent. `write`
// is set for git-receive-pack. An unknown service or repository is an empty plan and why.
SshCallPlan gitConnectPlan(const std::string& repository, const std::string& service, const SshKey& key,
    const SshCallFolder& folder, std::string& why);

} // namespace nexus::server
