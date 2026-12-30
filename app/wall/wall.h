// nexus engine, layer A5: per-AI & per-child sandbox wall (docs/design/nexus-2-layers.md, "A5 Wall",
// docs/security.md, docs/ai-users.md). Standalone C++17, zero UI, zero external libraries.
//
// Security guarantees modeled by app/wall/models/AppWall.tla and bound by app/wall/tests/wall_walk.cpp:
//   - Admin seat (first AI) explicitly audited; non-admin AI and every child subagent/job receive ONLY own
//     ai_home + dedicated tmp_dir (r+w) and allow-listed SDK/harness reads, never sibling AI homes, ~/.ssh,
//     ~/.nexus/server, or personal TCC folders.
//   - No raw ssh client, keys (ID_*), agent sockets (SSH_AUTH_SOCK, SSH_AGENT_PID), askpass helpers, or port 22.
//   - Deterministic command/argv pre-flight floor blocking root/home/parent walks and mdfind before spawn.
//   - Kernel egress allow-list (net_deny + loopback net_allow host:port) and git push_guard hook wiring.
//   - Pre-spawn EnvArgvGuard (narrow A3 SecretDetector trait) refusing any secret or private key in env or argv.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace nexus::app::wall {

enum class SeatRole { admin, ai, child };

enum class TargetOS { macos, linux_os };

enum class CpuArch { x86_64, arm64, unknown };

struct Refusal {
    std::string code;
    std::string detail;
};

struct [[nodiscard]] RefusalStatus {
    bool ok = true;
    std::string code;
    std::string message;
};

// Narrow A3 Vault integration trait: inspects strings for raw secret values, keys, or tokens without ever
// printing or storing the raw secret bytes in diagnostic reasons.
struct SecretFinding {
    std::string location;  // e.g. "env:ANTHROPIC_API_KEY" or "argv[2]"
    std::string reason;    // redacted explanation, never raw secret bytes
};

class SecretDetector {
public:
    virtual ~SecretDetector() = default;
    virtual bool contains_secret(const std::string& text, std::string& out_reason) const = 0;
};

const SecretDetector& default_secret_detector();

// Vault-supplied literal secret scanner combined cleanly with the built-in heuristic scanner.
class LiteralSecretDetector : public SecretDetector {
public:
    explicit LiteralSecretDetector(std::vector<std::string> literals, bool include_defaults = true);
    bool contains_secret(const std::string& text, std::string& out_reason) const override;

private:
    std::vector<std::string> literals_;
    bool include_defaults_ = true;
};

class EnvArgvGuard {
public:
    [[nodiscard]] static bool check(const std::vector<std::string>& argv, const std::vector<std::string>& env,
                      const SecretDetector& detector, std::vector<SecretFinding>& out_findings);
};

// Pre-flight wall floor for directory grants (`src/policy/host.cpp` `wallFloor` semantics).
// Whether `path` is, or is in, a push guard's folder of `nexus_dir` (~/.nexus): <nexus_dir>/push-guard or
// <nexus_dir>/<a folder>/push-guard, where a link to one may lead; not in a folder of the AIs' own or of secrets. Every
// walled git reads it (app/engine/git_grant.h) and none writes it. Without case.
[[nodiscard]] bool push_guard_place(const std::string& path, const std::string& nexus_dir);

[[nodiscard]] std::vector<std::string> wall_floor(const std::vector<std::string>& paths, const std::string& ai_home,
                                    const std::string& login_home, const std::vector<std::string>& extra_protected = {},
                                    std::vector<std::string>* dropped = nullptr);

// Deterministic command & argv pre-flight floor blocking root, login home, parent walks, and mdfind before spawn.
[[nodiscard]] RefusalStatus check_command_line(const std::string& shell_line, const std::string& cwd, const std::string& ai_home,
                                 const std::string& login_home, const std::string& tmp_dir = {},
                                 const std::string& core_root = {}, const std::vector<std::string>& own_dirs = {});
[[nodiscard]] RefusalStatus check_exec_argv(const std::vector<std::string>& argv, const std::string& cwd, const std::string& ai_home,
                              const std::string& login_home, const std::string& tmp_dir = {},
                              const std::string& core_root = {}, const std::vector<std::string>& own_dirs = {});

// Writes 0700 executable stand-in scripts (ssh, scp, sftp, slogin, ssh-add, ssh-keygen, ssh-agent, ssh-keyscan)
// that guide the AI to use nexus_ssh and exit 255.
[[nodiscard]] RefusalStatus write_ssh_stand_ins(const std::string& dir);
std::string ssh_stand_in_script(const std::string& program);

// Verifies push-guard directory integrity (real dir, safe permissions/owner) and wires GIT_CONFIG_* hooksPath
// after existing git config entries plus a read-only grant.
[[nodiscard]] RefusalStatus wire_push_guard(const std::string& guard_dir, std::vector<std::string>& env,
                              std::vector<std::string>& read_dirs, std::string& notice,
                              bool require_present = false);

struct HostCapabilities {
    TargetOS os = TargetOS::linux_os;
    CpuArch arch = CpuArch::x86_64;
    bool sandbox_exec_available = false;
    bool landlock_available = false;
    int landlock_abi = 0;
    bool seccomp_available = false;
    std::string resolver_dir;
    std::vector<std::string> darwin_opt_roots;
    std::string note;
    // Linux: the ports the system gives a bind to port 0 (/proc/sys/net/ipv4/ip_local_port_range); 0, 0 when unread.
    std::uint16_t ephemeral_low = 0;
    std::uint16_t ephemeral_high = 0;
};

[[nodiscard]] HostCapabilities probe_host_wall();

struct WallPolicySpec {
    SeatRole role = SeatRole::ai;
    bool admin_unwalled = false;  // allowed ONLY when role == SeatRole::admin
    std::string seat_name;
    std::string login_home;
    std::string core_root;
    std::string state_dir;  // the running server's own (its --state-dir), wherever it is
    std::string ai_home;
    std::string tmp_dir;
    std::string cwd;
    std::string own_harness_home;
    std::string own_account_home;
    bool ai_home_read_only = false;  // a managed harness room, with writes granted to separate data directories
    std::vector<std::string> sibling_homes;
    std::vector<std::string> extra_read_dirs;
    std::vector<std::string> extra_exec_files;
    std::vector<std::string> extra_write_dirs;
    // Those of extra_write_dirs checked by their real path already: one that has since come to resolve elsewhere is refused.
    std::vector<std::string> real_write_dirs;
    std::vector<std::string> deny_dirs;
    // Never granted, nor any directory holding one (wall_floor's protected list): the vault's seat-key wrapping
    // directories the server resolved (app/vault/include/nexus/vault/wrap.h).
    std::vector<std::string> protected_dirs;
    std::vector<std::string> deny_sockets;
    std::vector<std::string> outer_read_dirs;   // for SeatRole::child containment
    std::vector<std::string> outer_write_dirs;  // for SeatRole::child containment
    bool net_deny = true;
    std::vector<std::string> net_allow;  // loopback host:port
    // Outbound TCP to any host on these ports, with net_deny (v1's --net-tcp): Landlock filters TCP by port, not
    // host, and macOS allows "*:<port>". Name resolution stays reachable: UDP datagram sockets on Linux (the
    // resolver speaks UDP, which Landlock does not filter), the system resolver on macOS. No listen, no accept.
    std::vector<std::uint16_t> net_egress_tcp;
    // A listener of the program's own, with net_egress_tcp: the TCP ports it may bind, listen and accept on; 0 is a
    // port the system gives it (v1's --net-tcp ephemeral), and it may then connect to such a port too: on macOS on the
    // loopback, on Linux on any host, as Landlock filters by port alone. Landlock cannot see the listener's address
    // either: there the program is trusted to bind the loopback, as in v1.
    std::vector<std::uint16_t> net_listen_tcp;
    // The listener is wanted though the outbound ports are not named, for the network is open (Antigravity's own server).
    // With net_deny and no outbound port it opens nothing: a program that may reach no port may not listen either.
    bool listen_without_egress = false;
    // The terminal the program runs under (/dev/ttysN), which it may read, write and set. macOS alone needs it: there
    // the wall judges the program's inherited descriptors too, and a CLI that asks for a code reads it from one.
    std::string terminal;
    // Directories that stay readable but are never writable, even inside a write grant (v1's --deny-write).
    std::vector<std::string> deny_write;
    // Places kept out that lie inside a grant (macOS only; the Linux wall refuses them, deny_inside, as it cannot hold a
    // hole in a grant). The directories between the grant and each cannot be moved or removed, or a rename would take
    // the place out from under its path.
    std::vector<std::string> inner_deny_dirs;
    // Paths that cannot be moved or removed, though what is in them can be written (macOS only).
    std::vector<std::string> keep_in_place;
    bool no_ssh = true;
    bool strip_agent_env = true;
    bool no_unix_sockets_in_writes = true;
    bool allow_gpu = false;
    bool preflight_command = true;
    // The secret patterns are looked for in argv. Off only for the server's own runs (its gh and ssh), whose words are an
    // AI's text for a remote machine and whose secrets the walled runner checks for exactly; the environment always is.
    bool scan_argv_for_secrets = true;
    std::string shell_line_to_check;  // optional explicit shell line (e.g. "/bin/sh -c <line>")
    std::string ssh_stand_in_dir;
    std::string mcp_config_dir;               // engine-owned read-only per-seat MCP config dir (e.g. Claude --mcp-config)
    // The notes the server itself keeps for the session that asks (<state_dir>/cairn/<session>), read only: for that one
    // run of the AI's nexus_cairn. The engine holds it to that exact place.
    std::string session_notes_dir;
    std::vector<std::string> allow_unix_sockets; // per-seat literal Unix sockets allowed on macOS Seatbelt
    std::vector<std::string> helper_exec_files;  // trusted single-file helper binaries allowed read+exec on Linux Landlock
    std::string push_guard_dir;
    bool require_push_guard = false;
    std::vector<std::string> pass_env;
    std::vector<std::string> caller_env;  // ambient/caller env from which pass_env draws
    std::vector<std::string> explicit_env;
    std::vector<int> dial_fds;  // explicit --dial-fd whitelist (>= 3) preserved across execve
    std::vector<std::string> argv;
    std::vector<int> preserve_fds;  // other explicit descriptors (>= 3) kept by the wall
};

struct BpfInsn {
    std::uint16_t code = 0;
    std::uint8_t jt = 0;
    std::uint8_t jf = 0;
    std::uint32_t k = 0;
};

struct LandlockRule {
    std::string path;
    std::uint64_t access = 0;
    bool must = false;
};

struct LinuxWallPlan {
    int abi = 0;
    std::uint64_t handled_fs = 0;
    std::uint64_t handled_net = 0;
    std::uint64_t scoped = 0;
    std::vector<LandlockRule> rules;
    std::vector<std::uint16_t> connect_ports;
    std::vector<std::uint16_t> bind_ports;  // 0: a port the system gives
    std::vector<BpfInsn> seccomp_program;
    std::vector<std::string> seccomp_descriptions;
    // Caller-requested fds >= 3 (e.g. driver dial/IPC fds) preserved across nexus-wall-exec close-all.
    std::vector<int> keep_fds;
    // Every Linux wall build_plan makes has a seccomp program (it refuses a host without seccomp). The flag travels in
    // the plan text, and both the helper's parser and apply_kernel_wall_in_child refuse a required program that is
    // missing, so no damaged or truncated plan runs on Landlock alone.
    bool seccomp_required = true;
};

struct DarwinWallPlan {
    std::string profile_text;
    std::vector<std::string> params;
};

struct [[nodiscard]] WallPlan {
    SeatRole role = SeatRole::ai;
    bool unwalled = false;
    TargetOS os = TargetOS::linux_os;
    std::vector<std::string> read_dirs;
    std::vector<std::string> exec_files;
    std::vector<std::string> write_dirs;
    std::vector<std::string> link_spellings;
    std::vector<std::string> deny_dirs;
    std::vector<std::string> deny_sockets;
    std::vector<std::string> allow_unix_sockets;
    std::vector<std::string> helper_exec_files;
    bool net_deny = true;
    bool no_ssh = true;
    bool no_unix_in_writes = true;
    bool ssh_env_stripped = true;
    std::vector<std::uint16_t> net_ports;         // loopback ports (net_allow)
    std::vector<std::uint16_t> net_egress_ports;  // any-host ports (net_egress_tcp)
    std::vector<std::uint16_t> net_listen_ports;  // its own listener's ports, 0 among them (net_listen_tcp)
    std::vector<std::string> deny_write;          // readable, never writable (clean and real spellings)
    std::string resolved_cwd;
    std::string resolved_command;
    std::vector<int> dial_fds;
    std::vector<std::string> argv;
    std::vector<std::string> env;
    std::string wall_line;
    std::vector<std::string> warnings;
    std::vector<Refusal> refusals;
    DarwinWallPlan darwin;
    LinuxWallPlan linux_plan;

    bool ok() const { return refusals.empty(); }
};

enum class WallStep {
    select_seat = 1,
    plan_wall,
    preflight,
    spawn,
    child_read,
    child_write,
    finish,
};

class WallObserver {
public:
    virtual ~WallObserver() = default;
    virtual void on_step(WallStep step, const WallPlan* plan, const std::string& detail = {}) = 0;
};

[[nodiscard]] WallPlan build_plan(const WallPolicySpec& spec, const HostCapabilities& host,
                    const SecretDetector& detector = default_secret_detector(),
                    WallObserver* observer = nullptr);

const std::vector<std::string>& darwin_system_roots();
const std::vector<std::string>& linux_system_roots();
const std::vector<std::string>& linux_proc_ro_files();

struct [[nodiscard]] RunResult {
    bool launched = false;
    int exit_code = -1;
    int signal = 0;
    std::string stdout_text;
    std::string stderr_text;
    WallPlan plan;
};

[[nodiscard]] RunResult run_walled(const WallPolicySpec& spec, const SecretDetector& detector = default_secret_detector(),
                     bool capture_output = true, WallObserver* observer = nullptr);

// The plan text handed to nexus-wall-exec. It is line based, so serialisation is the choke point: a rule path that is
// not absolute or holds a control character (the line and field separators among them) is refused, whatever its
// source, as is a plan whose required seccomp program is empty. The header counts every section; the parser refuses a
// plan whose sections do not match them.
[[nodiscard]] bool serialize_linux_plan(const LinuxWallPlan& plan, std::string& out, std::string* err = nullptr);
[[nodiscard]] bool deserialize_linux_plan(std::string_view encoded, LinuxWallPlan& out, std::string* err = nullptr);

}  // namespace nexus::app::wall
