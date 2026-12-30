// Nexus v2 Off-Loop Caller-Walled Process Runner (Row 1.4 PR A2, `t-sp-broker-runner`).
//
// Security & Concurrency Invariants:
//  1. Single Shared Seat-Wall Definition: Non-admin `SeatWorkspace` runs never construct a second
//     sandbox policy; they resolve the connection-authenticated caller's authoritative server-side
//     seat configuration (`SeatConfigLookup`), enforce strict canonical narrowing-only path
//     confinement (refusing symlinks, sibling seats, personal TCC folders, `~/.ssh`, and
//     `~/.nexus/core`), and delegate directly to `SeatWallBuilder` (`PlatformWallEnforcer::wrap_argv`).
//  2. Single Pinned Helper Directory: `PinnedHelper` runs resolve binaries strictly inside one
//     trusted helper directory (explicit `WalledRunnerConfig::pinned_helper_dir` or derived from
//     `core::platform::self_path`), checked via `lstat` (regular executable file, non-symlink,
//     owned by engine UID or root, not group/world-writable), with zero `PATH` or environment fallback.
//  3. Secrets & Streaming Redaction: Untrusted argv and environment entries pass `wall::EnvArgvGuard`
//     before plan construction; authorized secrets are named at submit (`secret_names`, checked then)
//     and fetched as `vault::SecretBytes` only when the run starts (`fetch_secrets`, inside the job's
//     work, never while it waits for a worker), registered in a per-run `vault::Redactor`, injected
//     post-plan into the child spawn buffer, wiped from parent RAM immediately after `Process::spawn`,
//     and scrubbed across arbitrary chunk boundaries via chained `vault::StreamRedactor`s (per-run
//     secrets + shared vault redactor).
//  4. Bounded Head+Tail Capture: Stdout and stderr are truncated incrementally in O(head + tail) RAM
//     matching v1's per-tool byte limits (`project_shell` 12288+4096, `nexus_fleet`/`nexus_sandbox`/
//     `nexus_go_cache_clean` 0+131072, the tools v1 ran through its own helpers 1 MiB+0, the others 131072+0).
//     A helper runs only while its file has the SHA-256 it had when the server started (engine/helper_pins.h).
//  5. Worker Thread Bound: `WalledProcessRunner` starts one short-lived thread, which takes the
//     helpers' pins at start, and no other. Every job executes
//     inside `AsyncJobCoordinator`'s shared worker pool of at most 1,024 threads (`kMaxAsyncWorkers`, a
//     bound on threads, never a refusal): a run submitted while every worker is busy is queued in
//     submission order and starts when one frees (row 3.9). A queued run holds no wall plan, no
//     descriptor and no secret: the plan is built, the secrets fetched and the deadline taken
//     (`clock_ms() + timeout_ms`) inside its work, when it starts. The seat itself (its roots, denies and
//     siblings) is read at submit, on the loop, and carried by value: the work reads none of the engine's state.
//     Submit still checks the request
//     in full (it builds the plan once and releases it at once), so refusals stay synchronous.
#pragma once

#include "app/engine/async_jobs.h"
#include "app/engine/helper_pins.h"
#include "app/wall/wall.h"
#include "core/platform/platform.h"
#include "nexus/vault/redactor.h"
#include "nexus/vault/types.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace nexus::app::engine {

enum class WalledRunMode : std::uint8_t {
    SeatWorkspace = 0,
    PinnedHelper = 1,
    AdminUnwalled = 2,
    // The broker's own run on a caller's behalf (nexus_ssh, nexus_github; v1 runs them outside the AI's sandbox):
    // never the caller's wall or roots, and never unwalled. It runs under a wall of its own that grants only a fresh
    // per-run scratch directory (read-write, its working directory and HOME, removed when the run ends) and the
    // server-chosen `broker_grant` (read-only directories inside `WalledRunnerConfig::broker_root`, and TCP ports).
    BrokerOwned = 3,
};

const char* walled_run_mode_name(WalledRunMode mode) noexcept;

enum class WalledStreamKind : std::uint8_t {
    Stdout = 0,
    Stderr = 1,
};

struct OutputCapSpec {
    std::size_t head_bytes = 131072;
    std::size_t tail_bytes = 0;
    bool project_shell_marker = false;
    bool tail_cut_marker = false;

    [[nodiscard]] static OutputCapSpec for_tool(std::string_view tool_name) noexcept;
};

// Incremental O(head_bytes + tail_bytes) stream accumulator matching v1's per-tool output markers.
class BoundedOutputCapture {
public:
    explicit BoundedOutputCapture(OutputCapSpec spec = {}, std::string command_hint = "<command>");

    void feed(std::string_view chunk);
    [[nodiscard]] std::string finish() const;

    [[nodiscard]] std::uint64_t total_bytes() const noexcept { return total_bytes_; }
    [[nodiscard]] bool truncated() const noexcept {
        return total_bytes_ > static_cast<std::uint64_t>(spec_.head_bytes + spec_.tail_bytes);
    }

private:
    OutputCapSpec spec_;
    std::string command_hint_;
    std::string head_;
    std::string tail_;
    std::uint64_t total_bytes_ = 0;
};

struct SeatWallRequest {
    std::string seat_name;
    std::string account_home;
    std::string working_directory;
    std::vector<std::string> rw_paths;
    std::vector<std::string> ro_paths;
    std::vector<std::string> keep_out;
    std::vector<std::string> deny_write;
    std::vector<std::string> net_tcp;
    // Other AIs' directories, as WalledSeatConfig::sibling_homes: the builder keeps them out, and asks no one else.
    std::vector<std::string> sibling_homes;
    // As WalledSeatConfig::written_dirs: where a link may be the AI's own. The builder asks no one else.
    std::vector<std::string> written_dirs;
    // An AI's own shell command (WalledRunRequest::own_command).
    bool own_command = false;
    std::string stand_in_dir;
    std::vector<std::string> own_harness_reads;
    std::string session_notes_dir;     // WalledRunRequest::session_notes_dir
    std::string* wall_line = nullptr;  // filled with the wall's own line of what it grants
};

// The wall of a `BrokerOwned` run: its scratch directory (read-write), the read-only directories of its grant, and
// its TCP ports. Nothing of any seat.
struct BrokerWallRequest {
    std::string run_name;
    std::string scratch_dir;
    std::vector<std::string> read_dirs;
    std::vector<std::string> net_tcp;
};

// Bridge interface implemented by `PlatformWallEnforcer` so `WalledProcessRunner` reuses the
// single driver OS wall builder (`build_driver_policy`) without a second wall definition.
class SeatWallBuilder {
public:
    virtual ~SeatWallBuilder() = default;

    [[nodiscard]] virtual core::platform::Status wrap_seat_argv(const SeatWallRequest& req,
                                                                std::vector<std::string>& argv,
                                                                std::vector<std::string>& environment,
                                                                std::vector<int>& preserve_fds) const = 0;
    // The other AIs' directories the seat is kept out of, read from the engine's live state: engine loop only.
    // `wrap_seat_argv` may run on a worker and reads none of that state; it is given this list in the request.
    [[nodiscard]] virtual std::vector<std::string> sibling_homes_of(std::string_view /*seat_name*/) const { return {}; }
    // Every directory the seat's own sessions write, from the same live state: engine loop only, as above.
    [[nodiscard]] virtual std::vector<std::string> written_dirs_of(std::string_view /*seat_name*/) const { return {}; }

    // The broker's own wall (WalledRunMode::BrokerOwned). A builder that has none refuses, so the run fails closed.
    [[nodiscard]] virtual core::platform::Status wrap_broker_argv(const BrokerWallRequest& req,
                                                                  std::vector<std::string>& argv,
                                                                  std::vector<std::string>& environment,
                                                                  std::vector<int>& preserve_fds) const;
};

struct WalledSeatConfig {
    std::string seat_name;
    std::string session_id = "0";
    bool is_admin = false;
    bool of_admin = false;  // the AI is admin, whether it asks itself or a sub-agent of it does
    std::string account_home;
    std::vector<std::string> rw_roots;
    std::vector<std::string> ro_roots;
    std::vector<std::string> keep_out;
    std::vector<std::string> deny_write;
    std::vector<std::string> net_tcp{"443"};
    std::vector<std::string> sibling_homes;  // filled by the runner at submit (SeatWallBuilder::sibling_homes_of)
    std::vector<std::string> written_dirs;   // likewise (SeatWallBuilder::written_dirs_of)
    // Every directory any session of this AI writes, this one's and its other tabs', account homes with them: where a
    // link may be the AI's own (WalledRunRequest::server_ro_roots). Grants nothing.
    std::vector<std::string> ai_writes;
};

// Resolves the seat and session strictly from the server-side connection tag (never caller arguments). It reads the
// engine's live sessions, vault and roster, which only the engine loop may touch: the runner calls it in `submit`
// alone and keeps the answer by value for the run's start on a worker.
using SeatConfigLookup =
    std::function<std::optional<WalledSeatConfig>(std::string_view caller_ai, AsyncConnectionTag conn)>;

struct WalledPreparedSpawn {
    WalledRunMode mode = WalledRunMode::SeatWorkspace;
    bool unwalled = false;
    std::string resolved_session_id = "0";
    std::vector<std::string> argv;
    std::vector<std::string> base_environment;
    std::string working_directory;
    std::vector<int> preserve_fds;
    // A pinned helper's own path: checked against its pin (engine/helper_pins.h) on the worker, just before the spawn.
    std::string pinned_helper_path;
    std::string stdin_data;
    std::vector<std::string> net_tcp;
    // BrokerOwned: the run's scratch directory, made by the plan and removed once the program has ended.
    std::string scratch_dir;
    // BrokerOwned with a key (WalledRunRequest::broker_key_secret, row 1.12 part 5). Linux: key_fd is the child's
    // descriptor (NEXUS_BROKER_KEY_FD; kept across the wall's close-all), and key_parent_fd the sealed
    // 0600 memfd the worker fills just before spawn. Elsewhere: key_file is the 0600 file in the scratch directory the
    // worker writes, removed with the directory.
    int key_fd = -1;
    int key_parent_fd = -1;
    std::string key_file;
    // WalledRunRequest::broker_stdio: the program's standard input and output, still the request's; -1: none.
    int stdio_fd = -1;
    // WalledRunRequest::own_command: one stream, in the order written, and an end that takes the whole process tree.
    bool own_command = false;
    bool one_stream = false;
    bool whole_tree = false;
    std::string wall_line;
};

struct WalledBackendCallbacks {
    // Invoked immediately after Process::spawn returns so parent-held wall-plan fds and
    // temporary SecretBytes copies in RunState are released before waiting for child exit.
    std::function<void()> on_spawned;
    std::function<void(WalledStreamKind stream, std::string_view raw_chunk)> on_raw_chunk;
    // Installs a live process-group kill hook; returns false if cancellation already occurred
    // before registration (in which case the caller kills the newly spawned group immediately).
    std::function<bool(AsyncJobSpec::CancelFn fn)> register_live_cancel;
    std::function<void()> clear_live_cancel;
    std::function<std::uint64_t()> now_ms;
};

struct WalledBackendOutcome {
    bool launched = false;
    bool timed_out = false;
    bool cancelled = false;
    int exit_code = -1;
    bool signaled = false;
    std::string os_error;
};

// Process execution seam: production uses `make_os_walled_process_backend()` (`core::platform::Process`
// with non-blocking pipe drain, `waitid(WNOWAIT)` leader detection, unreaped `kill_group()` daemon sweep,
// and immediate post-spawn secret buffer wiping); unit tests inject a deterministic in-memory fake with
// zero OS processes, zero real clocks, and zero sleeps.
class WalledProcessBackend {
public:
    virtual ~WalledProcessBackend() = default;

    [[nodiscard]] virtual core::platform::Status execute(
        const WalledPreparedSpawn& prepared,
        const std::vector<std::pair<std::string, vault::SecretBytes>>& injected_secrets,
        std::uint64_t deadline_ms,
        const std::atomic<bool>& cancel_requested,
        const WalledBackendCallbacks& callbacks,
        WalledBackendOutcome& out) = 0;
};

[[nodiscard]] std::shared_ptr<WalledProcessBackend> make_os_walled_process_backend();

struct WalledRunRequest {
    // Connection-authenticated caller identity (session is resolved server-side from `conn`).
    std::string caller_ai;
    AsyncConnectionTag conn;
    std::string tool_name;

    WalledRunMode mode = WalledRunMode::SeatWorkspace;

    // For SeatWorkspace / AdminUnwalled: full argv (`argv[0]` is program path).
    // For PinnedHelper: `helper_name` is the single-segment binary name in the pinned helper dir,
    // and `argv` holds the arguments passed after `argv[0]`.
    std::string helper_name;
    std::vector<std::string> argv;

    // Optional tool-requested working directory and narrower read-write / read-only roots.
    // For non-admin seats, every requested path must canonicalize without symlinks strictly inside
    // the seat's pre-configured roots (narrowing only, never widening or dropping keep_out/deny_write).
    std::string working_directory;
    std::vector<std::string> narrow_rw_paths;
    std::vector<std::string> narrow_ro_paths;
    // Directories the SERVER names for this one run, read only, beside the seat's own (never from a caller's request):
    // an AI's home checkout as nova-config names it, when it is not where the AI works. The grant is its real path and
    // passes the same checks as the seat's own read roots; one reached through a link the AI could have made (in a
    // directory any of its sessions writes) that leads out of its directories is refused.
    std::vector<std::string> server_ro_roots;
    // PinnedHelper only: the notes the server keeps for the session that asks (<state_dir>/cairn/<session>), read only, for
    // that one run. The server names it, never a caller; the wall builder holds it to that exact place.
    std::string session_notes_dir;
    // The server's own run, behind the seat's wall but not among the AI's jobs (server_job_owner): a stop of the AI
    // neither ends nor refuses it. Never set from a caller's request.
    bool server_job = false;
    // Default false denies all outbound TCP (`net_tcp = {}`); true inherits at most the session's
    // configured `net_tcp` egress ports and never opens unrestricted network access.
    bool inherit_session_net_tcp = false;
    // Server-derived TCP egress ports (`"5432"`, `"6379"`, `"443"`) for non-admin walled PinnedHelper runs ONLY;
    // refused if non-empty on SeatWorkspace or AdminUnwalled.
    std::vector<std::string> pinned_helper_net_tcp;

    // AsyncJobSpec::more_follows: what it answers begins the call's next run.
    bool more_follows = false;

    // Whether the program may be running, or have run: set before its start can happen, taken back when it could not be
    // started, and true from then on. A run ended before that is not started. For whoever has to know of it when no result
    // comes. Any thread.
    std::shared_ptr<std::atomic<bool>> may_have_run;

    // Asked on the worker just before the program starts; a non-empty answer is why it does not.
    std::function<std::string()> check_before_start;

    // PinnedHelper only: the server's own run of the helper for this AI, as v1's were: outside the seat's wall, with the
    // login's HOME, since it is handed a credential of the server's, which never enters a seat's wall. The caller chooses the
    // program, checks every argument against v1's rule for that AI, and names a directory no seat writes.
    bool server_helper = false;

    // Names copied from the server's own environment for an unwalled helper; refused for a walled run.
    std::vector<std::string> admin_login_env;

    // Optional stdin bytes fed non-blockingly to the child's stdin pipe (empty binds stdin to /dev/null).
    std::string stdin_data;

    // Untrusted/caller environment (`NAME=VALUE`), scanned by `wall::EnvArgvGuard` before plan build.
    std::vector<std::string> untrusted_env;

    // Trusted server-owned base environment (`NAME=VALUE`, e.g. for PinnedHelper / admin unwalled runs).
    std::vector<std::string> server_env;

    // Authorized server-injected secrets (e.g. `nexus_secrets exec` or `GH_TOKEN`). Their names are checked at
    // submit. Their values are fetched by `fetch_secrets` only when the run starts, inside the job's work on a
    // worker thread (never while the run waits for a worker); it must give exactly `secret_names`. They are
    // appended post-plan, wiped from parent RAM right after `Process::spawn`, and scrubbed across all output.
    std::vector<std::string> secret_names;
    std::function<core::platform::Status(std::vector<std::pair<std::string, vault::SecretBytes>>& out)>
        fetch_secrets;

    // 0 means unbounded (`deadline_ms = 0`); > 0 produces `"Timed out after N s"` on expiry. It counts from the
    // run's start (its work), as v1.0.80's helper timeout starts at spawn, never from submit.
    std::uint64_t timeout_ms = 0;

    // Optional override for output truncation; `std::nullopt` uses `OutputCapSpec::for_tool(tool_name)`.
    std::optional<OutputCapSpec> output_cap_override;
    std::string command_hint;

    // BrokerOwned only (refused in every other mode): what the broker's wall grants besides its scratch directory.
    // Server-chosen, never from a tool's arguments: each read dir lies inside `WalledRunnerConfig::broker_root` and
    // outside its runs/ directory.
    struct BrokerGrant {
        std::vector<std::string> read_dirs;
        std::vector<std::string> net_tcp;
    } broker_grant;
    // BrokerOwned only (refused in every other mode), run on the worker thread, never on the loop:
    // `cancel` is set at the run's deadline, a cancel, a stop, a closed connection and shutdown: a hook that can take
    // long looks at it.
    // `broker_before` fills the scratch directory before the program is spawned (a copy_to's staged file); not ok:
    // nothing is spawned and the run fails with its words. `broker_after` reads it once the program has ended and
    // before the directory is removed (a copy_from's landed file); not ok: the run fails with its words.
    std::function<core::platform::Status(const std::string& scratch_dir, const std::atomic<bool>& cancel)> broker_before;
    std::function<core::platform::Status(const std::string& scratch_dir, const WalledBackendOutcome& outcome,
                                         const std::atomic<bool>& cancel)>
        broker_after;
    // BrokerOwned only (refused in every other mode): a key the program reads as a file (row 1.12 part 5: an AI's
    // login key for ssh). broker_key_secret runs on the worker thread first, before broker_before, and gives the
    // bytes. On Linux they go into a sealed 0600 memfd the program inherits at the descriptor its environment names
    // (NEXUS_BROKER_KEY_FD; a process of the run that holds it can be opened as /proc/<pid>/fd/<n>); elsewhere into a
    // 0600 file in the run's scratch directory (NEXUS_BROKER_KEY_FILE, quoted for ssh), removed with the directory.
    // Never in argv or the environment; redacted from what the program prints. Not ok: nothing is spawned, the run
    // fails with its words.
    std::function<core::platform::Status(vault::SecretBytes& out)> broker_key_secret;
    // BrokerOwned only (refused in every other mode): a connection that is the program's standard input and output
    // (git's own protocol, git_grant.h). What passes there is neither kept nor redacted; standard error is as ever. It
    // is given up once a program that was started has ended, and left to the caller when none was.
    std::shared_ptr<core::platform::Handle> broker_stdio;
    // Worker: called with that connection once a program that was started has ended, before it is given up.
    std::function<void(core::platform::Handle& connection, const WalledBackendOutcome& outcome)> broker_stdio_end;
    // BrokerOwned only: the run is in the AI's own room of workers (AsyncJobSpec::own_room).
    bool own_room = false;

    // An AI's own shell command (project_shell), for SeatWorkspace runs only. Its words are the AI's, in its own wall:
    // neither the secret patterns nor the wall's reading of a command line refuse them (project_shell asks v1's root
    // rule itself); the environment is checked as ever. stderr is stdout's stream, as v1 gives it. HOME is the AI's own
    // tmp. A timeout, a cancel, a stop and a closed connection end every process it started, not its group alone.
    bool own_command = false;
    // own_command only: what the run's start adds, on the worker, once and before the wall is planned; not ok: nothing
    // is spawned and the run fails with its words. It may fill server_env and the fields below, never the command.
    // `seat` is the run's own copy: it may take a grant away (deny_write).
    std::function<core::platform::Status(WalledRunRequest& run, WalledSeatConfig& seat, const std::atomic<bool>& cancel)>
        at_start;
    std::vector<std::string> server_read_dirs;  // server-chosen, read only, beside the seat's roots
    std::string stand_in_dir;                   // the ssh stand-ins, first on PATH
    std::vector<std::string> own_harness_reads;  // server-chosen folders of the AI's own harness home, read only
    // own_command only: the result, on the worker, once every process of the run has ended, or none was started after an
    // at_start that was ok. `cancel` may be set while it works: a stop, or the engine's close, then waits for it.
    std::function<void(struct WalledRunResult& result, const std::atomic<bool>& cancel)> at_end;
    // How much longer the coordinator waits than the run may take, so that the run's own end answers, with all it had
    // printed (v1's margin over a helper's own deadline).
    std::uint64_t reply_margin_ms = 0;
    // BrokerOwned only (refused in every other mode): files the program reads its secrets from (gh's hosts.yml), written on
    // the worker before broker_before into the run's scratch directory, 0600, and removed with it. A secret stands in no
    // process's arguments or environment then, both of which another program of this login can read on macOS, wall or
    // none (app/wall/policy.cpp, at sysctl-read); the walls of the AIs' seats deny the server's directory. `value` is
    // redacted from what the program prints, as `name`; an empty one is a file of `before` and `after` alone.
    struct BrokerSecretFile {
        std::string file;  // its name in the scratch directory, one part
        std::string name;
        std::string before, after;
        vault::SecretBytes value;
    };
    std::vector<BrokerSecretFile> broker_secret_files;

    // Optional streaming callback delivered strictly on the engine loop thread while `conn` stays open.
    std::function<void(WalledStreamKind stream, std::string_view redacted_chunk)> on_output;
};

struct WalledRunResult {
    bool ok = false;
    bool launched = false;
    bool timed_out = false;
    bool cancelled = false;
    bool stopped = false;
    int exit_code = -1;
    bool signaled = false;
    std::string stdout_text;
    std::string stderr_text;
    std::uint64_t stdout_total_bytes = 0;
    std::uint64_t stderr_total_bytes = 0;
    bool stdout_truncated = false;
    bool stderr_truncated = false;
    std::string error;
    std::string wall_line;  // own_command: what its wall grants
};

using WalledRunCallback = std::function<void(WalledRunResult)>;

struct WalledRunnerConfig {
    std::string state_dir;
    // Explicit pinned helper directory; if empty, derived strictly from `core::platform::self_path`
    // with zero fallback to `PATH` or runtime environment variables.
    std::string pinned_helper_dir;
    // Where the login's own nova-tools are installed (~/.local/bin; nova-fleet install puts and updates them): a helper that
    // is not in the pinned directory is taken from here, and nova-fleet always, as v1 did (tools/nova/main.go resolve). What
    // is here is read anew at each run, never held to the bytes it had when the server started. Empty: nowhere else.
    std::string login_helper_dir;
    const SeatWallBuilder* wall_builder = nullptr;
    SeatConfigLookup seat_lookup;
    // Who a BrokerOwned run is for: its seat's name, session and admin mark only, since it is given none of the seat's
    // roots. So an AI with several tabs is answered on a connection bound to none of them, where seat_lookup refuses
    // rather than choose a tab's roots. Unset: seat_lookup.
    SeatConfigLookup broker_caller_lookup;
    const vault::Redactor* shared_redactor = nullptr;
    const wall::SecretDetector* secret_detector = nullptr;
    std::function<std::uint64_t()> clock_ms;
    std::shared_ptr<WalledProcessBackend> backend;
    // The broker's own directory (BrokerOwned): every grant lies inside it, and each run's scratch directory is made
    // in its runs/ directory. Empty: BrokerOwned runs are refused. It may not be state_dir or contain it.
    std::string broker_root;
};

[[nodiscard]] core::platform::Status resolve_pinned_helper_dir(const std::string& configured_dir,
                                                               std::string& out_dir);

// The helper directory of a program at `program_path`: in an app bundle the first of Contents/Resources/bin, Contents/bin and
// bin beside the bundle that holds a helper; else the program's own.
[[nodiscard]] core::platform::Status helper_dir_beside(const std::string& program_path, std::string& out_dir);

[[nodiscard]] core::platform::Status validate_pinned_helper_binary(const std::string& pinned_dir,
                                                                   std::string_view helper_name,
                                                                   std::string& out_binary_path);

[[nodiscard]] std::string format_walled_timeout_message(std::uint64_t timeout_ms);

class WalledProcessRunner {
public:
    WalledProcessRunner(AsyncJobCoordinator& coordinator, WalledRunnerConfig config);
    ~WalledProcessRunner();

    WalledProcessRunner(const WalledProcessRunner&) = delete;
    WalledProcessRunner& operator=(const WalledProcessRunner&) = delete;

    // Validates mode, seat confinement, helper binary trust, and `EnvArgvGuard` fail-closed before
    // spawning, then submits off-loop execution onto `AsyncJobCoordinator`.
    [[nodiscard]] core::platform::Status submit(WalledRunRequest req,
                                                WalledRunCallback on_complete,
                                                std::uint64_t* out_job_id = nullptr);

    // Drains queued streaming `on_output` chunks strictly on the engine loop thread.
    std::size_t drain_stream_chunks();

    [[nodiscard]] const std::string& pinned_helper_dir() const noexcept { return resolved_helper_dir_; }
    // The directory this run of a helper is taken from; "" when neither place has it (missing_helper says so by name).
    [[nodiscard]] std::string helper_dir_of(const std::string& helper_name) const;
    [[nodiscard]] std::string missing_helper(const std::string& helper_name) const;

private:
    struct StreamHub;
    // Lets a started job's work reach this runner (to build its plan) only while the runner lives.
    struct Link;

    [[nodiscard]] std::uint64_t now_ms() const;
    [[nodiscard]] core::platform::Status prepare_request(const WalledRunRequest& req,
                                                         const WalledSeatConfig& seat,
                                                         WalledPreparedSpawn& out_prepared) const;
    // Engine loop only: the caller's seat as it is now, by value.
    [[nodiscard]] core::platform::Status resolve_seat(const WalledRunRequest& req, WalledSeatConfig& out) const;
    std::size_t drain_stream_chunks_internal(std::optional<std::uint64_t> only_job_id);

    AsyncJobCoordinator& coordinator_;
    WalledRunnerConfig cfg_;
    std::string resolved_helper_dir_;
    core::platform::Status helper_dir_status_;
    std::shared_ptr<const HelperPins> helper_pins_;
    std::shared_ptr<WalledProcessBackend> backend_;
    std::shared_ptr<StreamHub> stream_hub_;
    std::shared_ptr<Link> link_;
};

}  // namespace nexus::app::engine
