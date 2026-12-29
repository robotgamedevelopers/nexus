#pragma once

// Grok child-session batches: the nexus_child_batch tool a Grok AI runs flat batches of nexus-worker children with
// (Grok's own sub-agent depth limit is 1: a nexus-worker child cannot start children). Ported from v1's
// drivers/rpc/nexus_rpc/grok_batch.py, v1.0.80:
//
// - GrokBatchState: the pure state machine (no I/O, an injected clock): effective capacity, a first-in-first-out
//   queue with automatic refill, per-task identity, placement and progress, kept results, refusals with their reason
//   and next step, cancel, /stop, and the host's ends, each told its real cause (turn_end, host_end).
// - The batch ledger: each conversation's batch state in a private file of the driver's own under the account's home
//   (<home>/.nexus-grok-batches/<conversation>.json, the directory 0700, the file 0600), written on every change, so a
//   driver that restarts restores it: what ended keeps its result or reason, what was queued or running is reported
//   lost. The format is v1's, byte for byte in its fields, so a v2 driver reads the ledger a v1 driver left.
// - acp_session_params: the one session/new constructor an ACP harness's parent session and each Grok worker's are
//   both built by, so the two never drift (#2051: Grok refused every worker whose McpServer entry lacked name and env).
// - GrokWorkerSession: one worker's ACP conversation (initialize, session/new, the model, the effort, session/prompt), as a pure
//   line-in, lines-out machine; ProcessGrokWorkerHost runs one per task on an A8 ProcessHost.
// - GrokBatchRunner: the coordinator the tool calls reach: it starts a worker for each task the state starts, takes
//   their ends, answers `wait` when something changes or its deadline passes, and saves the ledger on each change.
//
// Bound to models/GrokChildBatch.tla by tests/grok_batch_walk.cpp (GrokChildBatchTrace.tla).

#include "json.h"
#include "child_process.h"
#include "status.h"
#include "wall_spec.h"

#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace nexus::app::drivers::grok_batch {

inline constexpr std::string_view kToolName = "nexus_child_batch";
inline constexpr int kSupportedDepth = 1;
inline constexpr std::size_t kMaxResultChars = 8000;
inline constexpr double kDefaultWaitSeconds = 30.0;

inline constexpr std::string_view kLedgerDir = ".nexus-grok-batches";
inline constexpr std::string_view kLedgerFormat = "nexus-grok-batch-ledger";
inline constexpr int kLedgerVersion = 1;
inline constexpr std::size_t kLedgerMaxBytes = std::size_t{64} << 20;

// What a task the old driver had queued or running becomes when the next driver restores the ledger.
inline constexpr std::string_view kLostRunning =
    "lost: the nexus driver restarted while it ran; its child process ended with the old driver";
inline constexpr std::string_view kLostQueued = "lost: the nexus driver restarted before it started";
inline constexpr std::string_view kLostNext = "resubmit with a new id if still needed";

// Why the children end when the turn's host ends: the real cause, never "conversation cleared" for another.
inline constexpr std::string_view kStoppedByUser = "stopped by user";
inline constexpr std::string_view kDriverStopped = "driver stopped";
inline constexpr std::string_view kTurnFailed = "the turn ended in an error; its Grok host ended with it";
inline constexpr std::string_view kHostEnded = "the Grok host ended at the turn's end";
inline constexpr std::string_view kConversationCleared = "conversation cleared";
inline constexpr std::string_view kCancelledByParent = "cancelled by parent";
inline constexpr std::string_view kWorkerExited = "grok worker exited before answering";
// A worker's turn is its task's result only when Grok ended it itself (stopReason end_turn). Any other stop (Grok
// cancels a worker's whole turn over one refused call) refuses the task with this and what ended it.
inline constexpr std::string_view kWorkerStopped = "grok worker stopped";

// The agent profile a worker runs with, under the account's home (v1 grok_account.WORKER).
inline constexpr std::string_view kWorkerProfile = ".grok/agents/nexus-worker.md";

enum class EndKind { Stop, Clear };

struct EndHow {
    EndKind kind = EndKind::Clear;
    std::string reason;
};

enum class TurnOutcome { Ok, Stopped, Error };

// How a turn's end that keeps no host ends the batch's children: Stop latches refill off, Clear does not; the reason
// is what happened.
EndHow turn_end(TurnOutcome outcome, bool abandoned);
// How a kept host's end with no turn open (the person's stop, the idle grace, a sign-out, the driver ending) ends them.
EndHow host_end(std::string_view why, bool person, bool abandoned);

enum class TaskState { Queued, Working, Waiting, Finished, Refused, Cancelled };

std::string_view state_name(TaskState s);
std::optional<TaskState> parse_state(std::string_view s);
inline bool is_active(TaskState s) { return s == TaskState::Working || s == TaskState::Waiting; }
inline bool is_terminal(TaskState s) {
    return s == TaskState::Finished || s == TaskState::Refused || s == TaskState::Cancelled;
}

struct BatchTask {
    std::string id;
    std::string batch_id;
    std::string label;
    std::string prompt;
    std::string placement = "local";
    std::string model;
    std::string effort;  // "": its worker type's, medium
    TaskState state = TaskState::Queued;
    std::string reason;
    std::string next_step;
    std::string result;
    double created_at = 0.0;
    std::optional<double> started_at;
    std::optional<double> finished_at;
};

using Clock = std::function<double()>;  // seconds, monotonic
Clock monotonic_clock();

struct Counts {
    std::size_t queued = 0, working = 0, waiting = 0, finished = 0, refused = 0, cancelled = 0;
};

struct SubmitResult {
    std::string batch_id;
    std::vector<std::string> submitted;  // accepted and refused, in order
    std::vector<std::string> promoted;   // newly started
};

// The pure state machine (zero I/O).
class GrokBatchState {
public:
    explicit GrokBatchState(unsigned max_subagents = 1024, Clock clock = monotonic_clock());

    void set_max_subagents(unsigned n);
    void set_native_running(unsigned n) { native_running_ = n; }
    void set_remote_shell_jobs(unsigned n) { remote_shell_jobs_ = n; }

    unsigned max_subagents() const { return max_subagents_; }
    unsigned limit() const { return limit_; }
    bool stopped() const { return stopped_; }
    std::uint64_t batch_seq() const { return batch_seq_; }
    unsigned effective_capacity() const;
    std::size_t active_count() const;
    std::vector<std::string> active_ids() const;
    std::vector<std::string> active_labels() const;
    std::vector<std::pair<std::string, std::string>> active_runs() const;  // each one's model and effort (/agents)
    Counts counts(std::string_view batch_id = {}) const;
    const std::deque<std::string>& queue() const { return queue_; }
    const std::vector<std::string>& order() const { return order_; }
    const BatchTask* task(std::string_view id) const;
    double now() const { return clock_(); }

    // Submits a batch of independent assignments (the tool's `tasks`, `limit`). A malformed call is refused whole
    // with its reason (Status::refused); a malformed entry is refused alone, with its reason and next step.
    Status submit(const JsonValue& raw_tasks, const JsonValue* limit, std::string_view default_model,
                  SubmitResult& out);
    std::vector<std::string> refill();
    void mark_waiting(std::string_view id, std::string_view reason, std::string_view next_step = {});
    void mark_working(std::string_view id);
    std::vector<std::string> complete(std::string_view id, std::string_view result);
    std::vector<std::string> refuse(std::string_view id, std::string_view reason, std::string_view next_step = {});
    // Cancels matching queued and active tasks, keeping finished results; returns the active ones to terminate.
    std::vector<std::string> cancel(std::string_view task_id = {}, std::string_view batch_id = {},
                                    std::string_view reason = kCancelledByParent);
    std::vector<std::string> stop(std::string_view reason = kStoppedByUser);
    std::vector<std::string> reconcile_clear(std::string_view reason = kConversationCleared);

    // The ledger's record (every task but its prompt), and its restore after a driver restart (returns the tasks
    // found lost while running). `record` must have passed check_ledger.
    JsonValue to_record(std::string_view conversation) const;
    std::vector<std::string> restore(const JsonValue& record);
    void unread(std::string_view why);
    void set_save_problem(std::string problem) { save_problem_ = std::move(problem); }
    const std::string& save_problem() const { return save_problem_; }
    const std::string& restart_note() const { return restart_note_; }

    std::optional<double> throughput_per_min() const;
    std::string format_status(std::string_view batch_id = {}, std::string_view task_id = {},
                              bool include_results = false, std::size_t max_lines = 80) const;
    std::string format_results(std::string_view batch_id = {}, std::string_view task_id = {}) const;
    std::string health_line() const;

private:
    BatchTask& add(BatchTask t);
    std::vector<std::string> ledger_lines() const;
    bool matches(const BatchTask& t, std::string_view batch_id, std::string_view task_id) const;

    unsigned max_subagents_;
    Clock clock_;
    std::uint64_t batch_seq_ = 0;
    std::uint64_t task_seq_ = 0;
    std::map<std::string, BatchTask, std::less<>> tasks_;
    std::vector<std::string> order_;
    std::deque<std::string> queue_;
    unsigned limit_;
    bool stopped_ = false;
    unsigned native_running_ = 0;
    unsigned remote_shell_jobs_ = 0;
    std::optional<double> first_started_at_;
    std::string restart_note_;
    std::string restart_health_;
    std::string save_problem_;
};

// ---- the ledger ----

bool valid_conversation(std::string_view conversation);
// Checks a parsed record is a ledger the driver wrote for `conversation`; refused with the reason otherwise.
Status check_ledger(const JsonValue& record, std::string_view conversation);
// Writes the record's conversation's ledger: a new 0600 file beside it, renamed over it.
Status save_ledger(std::string_view home, const JsonValue& record);
// Reads the conversation's ledger: Ok with `found` false when there is none; Refused (unread, with the reason) when
// it is there but not the driver's own private file, or not a ledger it wrote for this conversation.
Status load_ledger(std::string_view home, std::string_view conversation, JsonValue& out, bool& found);

// ---- the sweep of workers a dead driver left running ----

struct ProcRow {
    std::int64_t pid = 0, ppid = 0, pgid = 0;
    std::string command;
};
// The process groups of nexus-worker children (`marker`: their agent profile's path) whose parent is no longer a
// nexus driver (`driver_marker` on its command line); one whose parent is a live driver is that driver's. With `server`,
// the pid of the server that starts them itself: whose parent is not it.
std::vector<std::int64_t> orphaned_workers(const std::vector<ProcRow>& rows, std::string_view marker,
                                           std::string_view driver_marker, std::int64_t server = 0);
// Ends (SIGKILL to the group) every worker of this account a previous driver left running; returns how many.
int end_orphaned_workers(std::string_view home, std::string_view driver_marker, std::int64_t server = 0);

// ---- the shared session/new constructor and a worker's ACP conversation ----

struct McpCommand {
    std::string command;
    std::vector<std::string> args;
};
// session/new's params for an ACP harness (Grok, Antigravity): {cwd, mcpServers}. ACP's stdio McpServer has four
// required fields, name, command, args and env; Grok refuses the whole session/new without any one of them.
JsonValue acp_session_params(std::string_view cwd, const McpCommand* mcp);

// Whether a worker's session/request_permission may go ahead: only a served nexus_project tool, on its own session.
// A served tool's bare name (use_tool "project_shell") goes ahead too: Grok has no tool of that name and fails the call
// itself, which the worker reads and goes on from, where a refusal here cancels its whole turn.
JsonValue grok_permission_outcome(const JsonValue& params, std::string_view session,
                                  const std::set<std::string>& served_tools);

class GrokWorkerSession {
public:
    enum class Phase { Init, SessionNew, Model, Effort, Prompt, Done };
    struct Event {
        enum class Kind { None, Waiting, Finished, Failed } kind = Kind::None;
        std::string text;  // Waiting: why; Finished: the output; Failed: the cause
    };

    GrokWorkerSession(std::string room, std::optional<McpCommand> mcp, std::set<std::string> served_tools,
                      std::string model, std::string effort, std::string prompt);

    std::string begin();  // the initialize line
    // One stdout line from the worker: the lines to write back, and what it meant for the task.
    Event feed(std::string_view line, std::vector<std::string>& write_out);
    Event eof();
    std::optional<std::string> cancel_line() const;  // session/cancel once the session is known
    Phase phase() const { return phase_; }

private:
    std::string request(std::string_view method, JsonValue params);
    std::string set_option(std::string_view id, const std::string& value);
    std::string prompt_or_effort();  // the line after the model: the effort while it is not asked, else the prompt
    std::string stopped_reason(const JsonValue& answer) const;

    std::string room_;
    std::optional<McpCommand> mcp_;
    std::set<std::string> served_tools_;
    std::string model_;
    std::string effort_;
    std::string prompt_;
    std::string sid_;
    std::uint64_t next_id_ = 0;
    std::uint64_t awaiting_ = 0;
    Phase phase_ = Phase::Init;
    std::string chunks_;
    std::size_t ran_ = 0;                // the tool calls it ran to their end
    std::vector<std::string> refused_;  // the tools nexus refused it, each once
};

// The worker's launch: the parent's Grok launch spec with its agent profile swapped for the worker's.
Status build_grok_worker_launch_spec(const HarnessLaunchSpec& parent, std::string_view account_home,
                                     HarnessLaunchSpec& out);

// ---- the runner ----

// Starts and ends worker children for the runner; their ends come back through GrokBatchRunner::worker_*.
class GrokWorkerHost {
public:
    virtual ~GrokWorkerHost() = default;
    virtual void start(const BatchTask& task) = 0;
    virtual void terminate(const std::string& task_id) = 0;
};

struct ToolResult {
    bool is_error = false;
    std::string text;
    JsonValue to_json() const;
};

class GrokBatchRunner {
public:
    using Sweep = std::function<int(const std::string& home)>;
    using Answer = std::function<void(std::uint64_t call_id, const ToolResult&)>;
    using Completion = std::function<void(const ToolResult&)>;

    GrokBatchRunner(unsigned max_subagents, GrokWorkerHost* host, Clock clock = monotonic_clock(),
                    Sweep sweep = nullptr);

    GrokBatchState& state() { return state_; }
    const GrokBatchState& state() const { return state_; }
    void set_host(GrokWorkerHost* host) { host_ = host; }
    void set_native_running(unsigned n);
    void set_default_model(std::string model) { default_model_ = std::move(model); }
    void set_task_timeout(double seconds) { task_timeout_ = seconds; }
    void set_on_change(std::function<void()> cb) { on_change_ = std::move(cb); }
    void set_on_answer(Answer cb) { on_answer_ = std::move(cb); }
    int swept() const { return swept_; }
    bool running(const std::string& id) const { return jobs_.count(id) != 0; }

    // Binds the batch to its conversation's ledger under the account's home; restores it when this runner holds
    // nothing running and the ledger is there. The same conversation again changes nothing.
    void attach_ledger(std::string home, std::string conversation);

    // The tool: an answer now, or nothing for a `wait` that is answered later through on_answer (call_id).
    std::optional<ToolResult> handle_tool(const JsonValue& args, std::uint64_t call_id = 0);
    // An answer now, or an accepted wait whose completion belongs to this request alone.
    std::optional<ToolResult> handle_tool_with_reply(const JsonValue& args, Completion complete);

    // The workers' ends and progress.
    void worker_waiting(const std::string& id, std::string_view why);
    void worker_finished(const std::string& id, std::string_view output);
    void worker_failed(const std::string& id, std::string_view cause);

    // While one stands, changes are neither saved, answered nor told: all of them at once when it goes, saved first, so
    // that nothing the AI sees is not in the ledger yet.
    class Hold {
    public:
        explicit Hold(GrokBatchRunner& r) : r_(r) { ++r_.held_; }
        ~Hold() {
            if (--r_.held_ == 0 && std::exchange(r_.owed_, false)) r_.notify();
        }
        Hold(const Hold&) = delete;
        Hold& operator=(const Hold&) = delete;

    private:
        GrokBatchRunner& r_;
    };

    // The host's ends.
    void stop(std::string_view reason = kStoppedByUser);
    void reconcile_clear(std::string_view reason = kConversationCleared);
    void end(const EndHow& how);

    // Time passes: answers waits past their deadline and ends workers past the task timeout.
    void poll();

private:
    struct PendingWait {
        std::uint64_t call_id = 0;
        Completion complete;
        std::string batch_id, task_id;
        bool all = false;
        std::size_t finished_before = 0;
        double deadline = 0.0;
    };

    void notify();
    void save();
    void launch(const std::vector<std::string>& promoted);
    void launch_unstarted();
    void terminate(const std::vector<std::string>& ids);
    void answer_waits(bool deadline_only);
    bool wait_done(const PendingWait& w) const;
    ToolResult wait_answer(const PendingWait& w) const;
    std::optional<ToolResult> dispatch_tool(const JsonValue& args, std::uint64_t call_id, Completion complete);

    GrokBatchState state_;
    GrokWorkerHost* host_;
    Sweep sweep_;
    std::string default_model_;
    std::optional<double> task_timeout_;
    std::deque<std::string> pending_launches_;
    bool launching_ = false;
    std::set<std::string> jobs_;
    std::function<void()> on_change_;
    Answer on_answer_;
    std::vector<PendingWait> waits_;
    std::string home_;
    std::string conversation_;
    bool bound_ = false;
    int swept_ = 0;
    int held_ = 0;
    bool owed_ = false;
};

// Runs each task as a real Grok nexus-worker, one process each, started by `spawn` in a wall of its own and reaching the
// tools by `mcp`. Nothing here waits: at most kStartsPerPump start from one pump to the next (the others at the ones
// after: every one starts), and a pump reads at most kReadsPerPump, in turn.
class ProcessGrokWorkerHost : public GrokWorkerHost {
public:
    using Spawn = std::function<Status(std::unique_ptr<ProcessHandle>& out)>;
    static constexpr std::size_t kStartsPerPump = 2;
    static constexpr std::size_t kReadsPerPump = 64;
    static constexpr std::uint64_t kEndGraceMs = 2000;  // from SIGTERM to SIGKILL, v1's (grok_batch.py)

    explicit ProcessGrokWorkerHost(Spawn spawn) : spawn_(std::move(spawn)) {}
    // Every worker by one launch, on `host`.
    ProcessGrokWorkerHost(ProcessHost& host, HarnessLaunchSpec worker_spec, std::string room,
                          std::optional<McpCommand> mcp, std::set<std::string> served_tools,
                          std::vector<int> preserve_fds = {});

    void bind(GrokBatchRunner* runner) { runner_ = runner; }
    // The parent's, for the workers started from here on: its room, its command for the tools, and its model.
    void set_session(std::string room, std::optional<McpCommand> mcp, std::string model);
    void set_served_tools(std::function<std::set<std::string>()> tools) { served_tools_ = std::move(tools); }  // asked at each start
    void start(const BatchTask& task) override;
    void terminate(const std::string& task_id) override;
    // Starts workers, reads their lines and hands their ends to the runner, and ends those told to go.
    void pump(std::uint64_t now_ms = 0);
    std::size_t live() const { return workers_.size() + starts_.size(); }

private:
    struct Worker {
        std::unique_ptr<ProcessHandle> proc;
        std::unique_ptr<GrokWorkerSession> session;
    };
    struct Start {
        std::string id, model, effort, prompt;
    };
    struct Ending {
        std::unique_ptr<ProcessHandle> proc;
        std::optional<std::uint64_t> since_ms;  // the first pump that saw it end
    };
    void launch(const Start& task);
    void finish(const std::string& id, const GrokWorkerSession::Event& ev);

    Spawn spawn_;
    std::string room_;
    std::optional<McpCommand> mcp_;
    std::string model_;
    std::function<std::set<std::string>()> served_tools_;
    std::deque<Start> starts_;
    std::size_t started_ = 0;  // since the last pump
    std::vector<Ending> ending_;
    std::string read_after_;
    GrokBatchRunner* runner_ = nullptr;
    std::map<std::string, Worker> workers_;
};

} // namespace nexus::app::drivers::grok_batch
