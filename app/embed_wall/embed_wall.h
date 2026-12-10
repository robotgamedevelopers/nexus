// nexus embed, part B: the OS wall and egress guard for a game AI's harness CLI (Nova Stella server.dll and
// client.dll on macOS and Linux; docs: the embed shape, section 6 "The OS wall per platform" and section 7).
//
// An in-game AI is fully sandboxed to the game's MCP tools, as a guard and not a prompt. The harness flags (part A's
// game-only launch mode) take the model's tools away; this layer makes the process itself unable to do anything else,
// so a churned flag, a harness bug or flags turned off still leave the AI inside the wall:
//
//   filesystem  the CLI's own install, read-only, plus the session's private directory, read and write; on top, only
//               the minimum the OS needs to load and run a program (macOS: Apple's system.sb; Linux: the dynamic
//               loader, the shared libraries and the CA certificates). No home, no /tmp, no /etc beyond that.
//   exec        only the harness binary. macOS: process-exec of that one path. Linux: seccomp allows exactly the
//               one execve the launcher makes and refuses every later one.
//   network     only TCP to loopback, to two ports: the game's MCP server and the egress proxy. macOS: sandbox-exec
//               `(remote tcp "localhost:P")`, a host and port guard. Linux: Landlock ABI 4 limits connect to the two
//               ports, and a seccomp user-notification gate checks every connect's address and performs the checked
//               connect itself (so no later change of the caller's memory can redirect it); where unprivileged user
//               namespaces work, the CLI also gets a private network namespace whose only listeners are ours.
//   egress      the proxy (egress_proxy.h) speaks HTTP CONNECT only, to an allow-list of host names per harness, on
//               port 443; it resolves names itself and refuses loopback, private, link-local, CGNAT and this
//               machine's own addresses.
//
// A host that cannot build the whole wall is refused (probe_wall, spawn_walled): the AI does not run unwalled.
#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace nexus::app::embed_wall {

enum class Harness { claude, codex, agy, probe };

const char* harness_name(Harness h);

// The host names each harness may reach through the egress proxy (port 443 only), exact and lower case. Taken from
// v2's drivers and the CLIs' own binaries, then confirmed by recorded runs (embed_wall_observe): see egress.cpp.
// `probe` has none: the refusal probe must reach nothing.
const std::vector<std::string>& provider_hosts(Harness h);

struct [[nodiscard]] Status {
    bool ok = true;
    std::string code;     // stable, machine-readable (e.g. "wall_unavailable")
    std::string message;  // the cause and how to fix it

    static Status good() { return {}; }
    static Status refused(std::string c, std::string m) { return Status{false, std::move(c), std::move(m)}; }
};

// What this host can build, probed with real system calls (functional; the plan builders take it as data).
struct WallHost {
    enum class Os { macos, linux_os, other };
    Os os = Os::other;
    bool arm64 = false;
    // macOS
    bool sandbox_exec = false;
    // Linux
    int landlock_abi = 0;           // 4 or more is needed (TCP connect by port)
    bool seccomp_filter = false;
    bool seccomp_user_notif = false;  // SECCOMP_FILTER_FLAG_NEW_LISTENER
    bool pidfd_getfd = false;         // the gate takes the caller's socket with pidfd_getfd (Linux 5.6)
    bool private_netns = false;       // unprivileged user + network namespace (Ubuntu's AppArmor rule can forbid it)
    std::string note;                 // what was found, one line
};

WallHost probe_wall();

// Whether `host` can build the whole wall; when it cannot, the refusal names what is missing.
Status wall_available(const WallHost& host);

// One session's wall.
struct WallConfig {
    Harness harness = Harness::probe;
    std::string binary;       // absolute path of the harness binary; must lie inside install_dir
    std::string install_dir;  // the CLI's own install: read-only (and executable) inside the wall
    std::string session_dir;  // private to this session: read and write; the CLI's HOME, config and TMPDIR live here
    std::uint16_t mcp_port = 0;    // 127.0.0.1 port of the game's MCP server (part A); 0 when there is none
    std::uint16_t proxy_port = 0;  // 127.0.0.1 port of this session's egress proxy
    // Linux: a private network namespace where unprivileged user namespaces work. `require` refuses to start without
    // one; `prefer` (the default) uses one when the probe found it and says so in the wall line; `off` never does.
    enum class Netns { prefer, require, off };
    Netns netns = Netns::prefer;
    // Values that must never appear in argv or env (the grant's token and its forms); checked before spawn.
    std::vector<std::string> secret_literals;
};

// The launch hook's input: what part A's launch mode builds (argv[0] is the harness binary).
struct LaunchRequest {
    std::vector<std::string> argv;
    std::vector<std::string> env;  // NAME=value, complete: nothing is inherited
    std::string cwd;               // inside session_dir; empty means session_dir
    // Descriptors the child keeps, as {parent fd, child fd}; for example the Claude token's socket at child fd 3.
    std::vector<std::pair<int, int>> pass_fds;
    // The child takes this process's own 0, 1 and 2 instead of new pipes (the exec helper), and is killed when the
    // thread that spawned it ends (Linux; meant for the single-threaded helper, never for a library thread).
    bool inherit_stdio = false;
    bool die_with_parent = false;
};

// Holds what keeps the wall alive in this process while the child runs (the Linux connect gate and the namespace
// relays). Destroy it after the child has exited.
class WallGuard {
public:
    virtual ~WallGuard() = default;
    // Connections the gate refused and allowed so far (Linux), and the refusals, one line each, for the log.
    virtual std::uint64_t refused_connects() const = 0;
    virtual std::uint64_t allowed_connects() const = 0;
    virtual std::vector<std::string> refusal_lines() const = 0;
};

struct WrappedSpawn {
    long pid = -1;
    int stdin_fd = -1;   // write end, owned by the caller
    int stdout_fd = -1;  // read end, owned by the caller
    int stderr_fd = -1;  // read end, owned by the caller
    std::string wall_line;  // one line naming what holds: "EMBED-WALL os=linux fs=landlock(abi 8) exec=seccomp ..."
    std::unique_ptr<WallGuard> guard;
};

// Spawns `req` inside the wall `cfg` describes, or refuses with the reason. Refuses when the host cannot build the
// whole wall, when argv[0] is not cfg.binary, when a path is not absolute or the binary is outside install_dir,
// when a secret literal is in argv or env, and when the plan cannot be built.
Status spawn_walled(const WallConfig& cfg, const WallHost& host, const LaunchRequest& req, WrappedSpawn& out);

// The launch hook for callers that let this library spawn: argv and env in, wrapped spawn out.
using LaunchHook = std::function<Status(const LaunchRequest&, WrappedSpawn&)>;
LaunchHook make_launch_hook(WallConfig cfg, WallHost host);

// For callers that spawn the process themselves (part A's nxe_launch_wrap_fn): the argv to run instead.
//   macOS  /usr/bin/sandbox-exec -D ... -p <profile> <argv...>
//   Linux  <helper> --harness H --install D --session D --proxy-port P --mcp-port Q --netns M --keep-fds 3,.. --
//          <argv...>: the helper (nexus-embed-wall-exec, a trusted binary outside the wall) forks, walls the child,
//          runs the connect gate and the namespace relays, passes stdio and the kept descriptors straight through,
//          and exits with the child's status (125 when the wall refused, the reason on stderr).
// The checks spawn_walled makes on the request are made here too, so a request the wall would refuse is refused now.
struct WrapRequest {
    std::vector<std::string> argv;
    std::vector<std::string> env;
    std::string cwd;
    std::vector<int> keep_fds;  // inherited at the same numbers
};
Status wrap_argv(const WallConfig& cfg, const WallHost& host, const std::string& helper_path, const WrapRequest& in,
                 std::vector<std::string>& out_argv);

// The helper's whole job, given its parsed arguments: spawn the walled child with this process's stdio and kept
// descriptors, run the gate until the child ends, and return the child's exit status (125 and `why` if refused).
int run_exec_helper(const WallConfig& cfg, const std::vector<std::string>& argv, const std::vector<std::string>& env,
                    const std::vector<int>& keep_fds, std::string& why);

}  // namespace nexus::app::embed_wall
