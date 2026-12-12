// Running a command from the window's logic, with a deadline, behind a seam tests fill with a fake: the fleet's
// machine list (remote.h) and the link's ssh bootstrap (link/bootstrap.h) run through it.

#pragma once

#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace nexus {

// The program to run and its arguments, and the command line as a person would type it, for messages; and what is
// written on its standard input before that is closed (empty: nothing). The input is never shown: the link's bootstrap
// puts its nonce there (link/bootstrap.h), where neither `ps` nor the command's own line can show it.
struct Command {
    std::string program;
    std::vector<std::string> arguments;
    std::string shown;
    std::string input = {};   // a default, so that the three-field Commands written before it still compile
};

// What running a command gave: how it ended, its status or signal, and what it printed.
struct CommandResult {
    enum class End { Exited, Signaled, NotFound, NotStarted, TimedOut };
    End end = End::NotStarted;
    int code = 0;               // the exit status, or the signal
    std::string out;
    std::string err;
    // Optional short, local wording for a small screen. Never copied from command output.
    std::string failureLine = {};
    // A numeric detail for the log, independent of the command exit status.
    std::optional<int> failureCode = {};
};

// Runs a command, giving up after `timeoutSeconds`. The seam that tests fill with a fake: no test spawns a process.
using CommandRunner = std::function<CommandResult(const Command& command, int timeoutSeconds)>;

// nova-config with `arguments`. With `override` (the client config's `nova-config`, a full path to nova-config;
// client_home.h), that program is run directly. Otherwise nova-config is run through `shell` (SHELL, or /bin/sh if
// unset) as a login shell, so that it is found on the PATH the person's terminal has: an app launched from Finder or at
// login gets a minimal PATH. On Windows, which has no login shell, nova-config is run directly from PATH and `shell` is
// not used. The fleet's machine list (remote.h) is read through it; the AIs and the dashboards never are: they are the
// server's.
Command novaConfigCommand(const char* override, const char* shell, const std::vector<std::string>& arguments);

// What went wrong when `command` (a nova-config command) gave `r`, naming the command, what happened and what to do;
// empty if it exited 0.
std::string commandProblem(const Command& command, const CommandResult& r, int timeoutSeconds);

// Runs a command as a child process (Prax's lib/process), with this process's environment and command.input on its
// standard input.
CommandResult runCommand(const Command& command, int timeoutSeconds);

CommandResult runCommandWithInput(const Command& command, int timeoutSeconds, std::string_view input);

// The command that runs nexus-receive on the window's server for an attachment upload (FrameHost, its standard input
// the file). With no `wsl`: on this machine with no ssh for a server here (`local`), else /usr/bin/ssh to `host`
// (launch_paths.h, never ssh found on PATH). With `wsl`
// (Windows: the wsl.exe the window's link runs its relay through, relay/relay_port.h), inside WSL2 as the link is:
// for "localhost" the server in WSL2 beside it, for any other host ssh from WSL2. Never ssh from Windows itself, which
// would reach Windows' own sshd for "localhost", not WSL2, and use Windows' keys, not the link's.
Command receiveCommand(const std::string& host, bool local, const std::string& wsl);

// Whether this host can bind IPv6 loopback (`::1`) for local port forwarding.
bool ipv6LoopbackAvailable();

// The command that keeps a remote server's private sign-in page (a loopback port on the server's machine) on the same
// port of this machine's loopback for the flow (signin_forward.h): ssh -L, port to port, with LocalCommand saying
// "ready" once the listener is up, and, for Codex, its callback on 1455 for available loopback families. Its standard
// input held open keeps it; its end ends it. With no `wsl`: /usr/bin/ssh here. With `wsl` (Windows): ssh inside WSL2,
// as the link and receiveCommand reach the server, with WSL2's keys and known hosts; WSL2 hands a port it listens on to
// Windows' loopback (its localhost forwarding), where the browser opens the page. Never ssh run on Windows itself.
// False for a port below 1024, or a host that is empty or starts with '-' (which ssh would read as an option).
bool signInForwardCommand(const std::string& host, unsigned port, bool codexCallback, const std::string& wsl,
    Command* out, std::optional<bool> ipv6Loopback = std::nullopt);

} // namespace nexus
