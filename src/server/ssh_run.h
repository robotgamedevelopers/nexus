// Running one nexus_ssh plan (server/ssh_call.h) inside nexus-server, and what the drivers are told of it: the call's
// own folder, the per-call agent's life, the copies through descriptors, the answer and the log line.
//
// The life of one call (models/SshCall.tla, bound to runSshCall by tests/model/ssh_call_walk.cpp):
//
//   folder      the call's folder, made new and 0700 (a call that cannot make it ends here: nothing to undo)
//   known       the known_hosts ssh reads, copied into the folder (never ssh pointed at a .ssh directory)
//   agent       ssh-agent -D on the folder's socket, waited for until the socket is there
//   key         nova-secrets exec loads the one key into it
//   public key  ssh-add -L writes its public half beside it (IdentityFile)
//   stage       copy_to: the AI's file copied out of its home through a descriptor, checked where it is open
//   transfer    ssh or scp, its output cut at the plan's limit, ended at the plan's timeout or when the server stops
//   deliver     copy_from, after a transfer that exited 0: the file written into the AI's home through a descriptor
//   stop        the agent stopped, on every path that made the folder, whatever failed
//   remove      the folder removed, after the agent is stopped, on every path that made it
//
// A step that fails goes straight to stop: the key is never loaded into an agent that outlives its call, and no folder
// is left behind (CleanEnd). If the server itself dies mid-call, the key still leaves the agent at the plan's timeout
// and a minute (ssh-add -t).
//
// What runs the steps is an SshWorld: posixSshWorld() in the server; the unit tests and the walk give a fake that runs
// nothing. Unit tests: tests/server/ssh_call_test.cpp (no process, no clock, no socket).

#pragma once

#include <atomic>
#include <cstddef>
#include <functional>
#include <memory>
#include <string>

#include "server/ssh_call.h"

namespace nexus::server {

// One step's run: whether it started, its exit status (or -1), whether it was ended at its timeout or by a stop of the
// server, and its output (both streams; for ReadPublicKey its standard error only), cut at the limit.
struct SshRun {
    bool started = false;
    int exit = -1;
    bool timedOut = false;
    bool cancelled = false;
    std::string output;
    bool truncated = false;
};

class SshWorld {
public:
    virtual ~SshWorld() = default;
    // Make `dir`, new, 0700; false with why.
    virtual bool makeFolder(const std::string& dir, std::string& why) = 0;
    // Put the known_hosts ssh reads at `to`, in the call's folder; false with why.
    virtual bool placeKnownHosts(const std::string& to, std::string& why) = 0;
    // Start `step` (StartAgent) and wait for `socket`; false with why. `started` is set once its process runs, so a
    // start that fails after it still has its process stopped (stopAgent).
    virtual bool startAgent(const SshStep& step, const std::string& socket, bool& started, std::string& why) = 0;
    // Run `step` to its end, in `cwd`, with its whole environment and nothing else: at most `timeoutSeconds` (0: no
    // limit), its output cut at `limit` bytes. ReadPublicKey's standard output is written to step.output.
    virtual SshRun run(const SshStep& step, const std::string& cwd, int timeoutSeconds, std::size_t limit) = 0;
    // Stop the agent startAgent started, if it did; the key goes with it. Safe to call when none runs.
    virtual void stopAgent() = 0;
    // copy_to: copy `path` (relative to `home`, or absolute inside it) to `to`, a new file in the call's folder, through
    // a descriptor checked where it is open: a regular file with one link, inside the home and outside any .git.
    virtual bool stage(const std::string& home, const std::string& path, const std::string& to, std::string& why) = 0;
    // copy_from: write `from` into the home at `path` (a folder, ending in '/' or one that is there, gets the remote
    // file's own name), through the folder's descriptor, never through a link, never into a .git.
    virtual bool deliver(const std::string& from, const std::string& home, const std::string& path,
        const std::string& remote, std::string& why) = 0;
    // Remove `dir` and all in it.
    virtual void removeFolder(const std::string& dir) = 0;
};

// How a call ended. `transferred`: the transfer ran, and exit, timedOut, output and truncated are its; `why` is set when
// the call failed before or after it (a step that failed, a copy that could not be delivered).
struct SshOutcome {
    bool transferred = false;
    int exit = -1;
    bool timedOut = false;
    bool cancelled = false;
    std::string output;
    bool truncated = false;
    std::string why;
    std::string phase; // the step it ended at: folder, known, agent, key, public-key, stage, transfer, deliver, done
};

// Run `plan` (made for `request`, in `folder`), the AI's home `home`, through `world`.
SshOutcome runSshCall(const SshCallPlan& plan, const SshRequest& request, const SshCallFolder& folder,
    const std::string& home, SshWorld& world);

// The server's world: real processes (each in its own process group, its whole environment given, nothing
// inherited), the call's known_hosts copied from `knownHostsSource` (the person's), every run ended within a fifth of a
// second of `cancel` turning true (the server stopping).
std::unique_ptr<SshWorld> posixSshWorld(std::string knownHostsSource, std::shared_ptr<std::atomic<bool>> cancel);

// What the driver is told (the `ssh` line's bus-result; docs/driver-protocol.md "ssh"): the receipt of a call that
// transferred, `<exit> <truncated>\n<output>` (exit a number, or `timeout`; truncated 0 or 1), its output made valid
// UTF-8; empty for one that did not, whose `why` is the error.
std::string sshReceipt(const SshOutcome& outcome);
// The server log's one line for a call: `nexus ssh: ai=<ai> login=<login> host=<host> action=<action> result=<...>`,
// result `exit N`, `timeout`, `stopped`, `refused` or `failed at <phase>`; never a command, a path or output.
std::string sshLogLine(const std::string& ai, const std::string& login, const std::string& host,
    const std::string& action, const SshOutcome* outcome);
// `text` with every byte that is not part of valid UTF-8 replaced by U+FFFD.
std::string validUtf8(const std::string& text);

// --- the server's side of an AI's call (Drivers hands it over from the `ssh` line) ---------------------------------

// One call, as the server knows it: the AI (never what the driver says it is), its ais.json unix_user, its work
// directory (the home its copies go through), the vault binding its inventory read goes through
// (<dir>/vault/<ai>/<account>), and the request as the driver sent it.
struct AiSshCall {
    std::string ai, unixUser, home, vaultContext;
    SshRequest request;
};

// The answer: the bus-result's receipt (sshReceipt) or its error, and the server log's line (sshLogLine).
struct AiSshAnswer {
    std::string receipt, error, log;
};

// What the server gives every call: the person's login (never a login an AI takes), the policy bundle (empty: the
// packaged rules), the key binding (nova-secrets by its path, its environment, the seat's key file and the seat; the
// name is each AI's own), the folder the calls' folders are made in, and the seams: the inventory's text
// (`nova-config machine list --json` through the call's vault binding), each call's folder name and world.
struct AiSshServer {
    std::string person;
    std::string bundle;
    SshKey key;
    std::string callsDir;
    std::function<bool(const AiSshCall& call, std::string& text, std::string& why)> inventory;
    std::function<std::string()> folderName;
    std::function<std::unique_ptr<SshWorld>()> world;
};

// One call, start to end: the caller (aiSshCaller), the inventory, the server policy's ssh_target with the AI's own
// login (fleet.star), the plan (aiSshCallPlan), and its run (runSshCall). Refusals answer with why; every call, refused
// or run, has its log line.
AiSshAnswer serveAiSsh(const AiSshServer& server, const AiSshCall& call);

// The first executable `name` in the absolute directories of `path` (a PATH value), or empty.
std::string programOnPath(const std::string& name, const std::string& path);
// A new call folder's name: 16 hex digits from the system's random source.
std::string sshFolderName();

} // namespace nexus::server
