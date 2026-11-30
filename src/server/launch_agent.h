// Launch agent (server/launch_agent.h): a server is started by its launchd agent, never forked from whatever session
// ran the command that wants it (docs/builds.md, "Handover"; docs/roadmap.sexp, t-takeover-no-interrupt).
//
// On macOS a process started from ssh, a room's shell or a cron job runs in a Background security session, where the
// login keychain is locked ("User interaction is not allowed"): a server forked from there gives every AI a session
// whose gh, git credential helpers and keychain reads fail, and the gui-domain agent meant to keep the server
// (KeepAlive) then starts again every ThrottleInterval and exits because the socket is held. So where a launchd agent in
// the person's gui domain runs `nexus-server serve` or `nexus-server supervise` for this server's directory, and this
// process is not that agent's own job, a start goes through it: `launchctl kickstart -k gui/<uid>/<label>`. Only a
// process that is the agent's job (launchd sets XPC_SERVICE_NAME to its label) or a machine with no such agent loaded
// forks the server itself.
//
// The agent is found from the plists in ~/Library/LaunchAgents (read with plutil), whatever its label: the unit
// `supervise unit --kind launchd` writes, or one a fleet tool wrote. The decisions are pure; Launcher runs launchctl
// and plutil.

#pragma once

#include <optional>
#include <string>
#include <string_view>
#include <sys/types.h>
#include <vector>

namespace nexus::server::launch {

// A launch agent's plist as it bears on the server: its label and the program and arguments it runs.
struct Agent {
    std::string label;
    std::vector<std::string> args;
};

// The agent in a plist converted to JSON (`plutil -convert json -o - <plist>`): its Label and ProgramArguments (or
// Program alone), or nothing when the text does not read or has no label or program.
std::optional<Agent> readAgentJson(std::string_view json);

// Whether `a` runs `nexus-server serve` or `nexus-server supervise` for `serverDir` (its --dir, or the default
// `<home>/.nexus/server` when it gives none): by the compatibility name, or as the one program with the server word
// (`.../Nexus.app/Contents/MacOS/Nexus server supervise`, launch_mode.h).
bool runsServerFor(const Agent& a, const std::string& serverDir, const std::string& home);

// Whether `a` runs `nexus-server supervise` (not `serve`): its job is a supervisor, which resumes an interrupted
// handover (`<dir>/handover/state`) whenever the handover lock is free and forks the server itself (server/handover.h).
bool supervises(const Agent& a);

// The label of the agent among `agents` that runs the server for `serverDir`: the first by label when several do.
std::optional<std::string> agentFor(const std::vector<Agent>& agents, const std::string& serverDir,
                                    const std::string& home);

// The launchd service target of `label` in the gui domain of `uid`: `gui/<uid>/<label>`.
std::string serviceTarget(uid_t uid, const std::string& label);

// Whether a start goes through the agent `label`: it is loaded in the gui domain, and this process (whose own launchd
// label is `ownLabel`, empty when launchd did not start it) is not that agent's job.
bool throughAgent(const std::optional<std::string>& label, bool loaded, const std::string& ownLabel);

// What a Launcher runs, and where it looks: the real programs and places by default (defaultSeam), a test's in tests.
struct Seam {
    std::string launchctl = "/bin/launchctl";
    std::string plutil = "/usr/bin/plutil";
    std::string agentsDir;   // ~/Library/LaunchAgents; empty: no agent is looked for
    uid_t uid = 0;
    std::string ownLabel;    // XPC_SERVICE_NAME, as launchd gave it to this process
    std::string home;        // for an agent that gives no --dir: it runs <home>/.nexus/server
    bool enabled = false;    // macOS only: elsewhere a start never goes through launchd
};

// The real seam for `home`: launchctl, plutil, `<home>/Library/LaunchAgents`, getuid(), XPC_SERVICE_NAME; enabled on
// macOS.
Seam defaultSeam(const std::string& home);

// The `pid = <n>` line of `launchctl print gui/<uid>/<label>`: the job's process while it runs, else 0.
pid_t parsePrintPid(const std::string& text);

// Runs `args` (args[0] a path) with no input; its standard output into `*out` when given (at most 1 MiB), its
// standard error dropped. The exit status, or -1 when it could not run or ended on a signal.
int runTool(const std::vector<std::string>& args, std::string* out);

class Launcher {
public:
    explicit Launcher(Seam seam) : seam_(std::move(seam)) {}

    // The label of the agent a start for `serverDir` goes through, or nothing: then the caller forks the server.
    // `*supervising`, when given, says whether that agent's job is `nexus-server supervise` (supervises above).
    std::optional<std::string> agentToStart(const std::string& serverDir, const std::string& home,
                                            bool* supervising = nullptr) const;
    // Starts the agent's job now (`launchctl kickstart`): true when launchctl did it. `restart` (`-k`) ends a running
    // job first; a handover never restarts a supervising agent's job, whose SIGTERM would stop the server it watches,
    // and a running supervisor resumes `handover/state` by itself once the lock is free.
    bool kickstart(const std::string& label, std::string* why, bool restart = true) const;
    // The agent that runs the server for `serverDir`, whatever this process is (`nexus-server install` asks it from any
    // session): its label, whether it is loaded in the gui domain, and whether its job is `supervise`.
    std::optional<std::string> agentOf(const std::string& serverDir, const std::string& home, bool* loaded,
                                       bool* supervising) const;
    // The process of the agent `label`'s job while it runs (`launchctl print`), else 0.
    pid_t jobPid(const std::string& label) const;

    const Seam& seam() const { return seam_; }

private:
    Seam seam_;
};

} // namespace nexus::server::launch
