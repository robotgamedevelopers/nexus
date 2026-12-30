// Nexus v2 Engine Async Job Coordinator ("The engine can answer later").
// Owns off-loop execution, heap-owned completion queueing, cross-platform loop wakeup
// over Core Layer 1 local_pair, strict (AI, session, connection_id, generation) job
// ownership, at-most-once deferred reply delivery, and named drain refusals.
#pragma once

#include "app/engine/descriptor_slots.h"
#include "core/platform/platform.h"

#include <atomic>
#include <condition_variable>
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
#include <thread>
#include <vector>

namespace nexus::app::engine {

// At most this many worker threads run jobs' work (a bound on threads, not a refusal). A job submitted while every
// worker is busy is queued, in submission order, and starts when a worker frees: the only limit in nexus is 1,024
// children, and jobs are not children, so no job is refused for capacity (row 3.9).
inline constexpr std::size_t kMaxAsyncWorkers = 1024;
// Jobs with few_at_once that run at the same time, over all AIs (AsyncJobSpec::few_at_once).
inline constexpr std::size_t kFewAtOnce = 8;

struct AsyncConnectionTag {
    std::uint64_t connection_id = 0;
    std::uint64_t generation = 0;

    bool operator==(const AsyncConnectionTag& o) const noexcept {
        return connection_id == o.connection_id && generation == o.generation;
    }
    bool operator!=(const AsyncConnectionTag& o) const noexcept { return !(*this == o); }
};

enum class AsyncJobState : std::uint8_t {
    running = 0,
    finished = 1,
    failed = 2,
    timed_out = 3,
    cancelled = 4,
    conn_closed = 5,
    ai_stopped = 6,
    engine_closed = 7,
    // Submitted with work while every worker was busy: waits, in submission order, for a worker. It has no thread and
    // no process group yet; cancel, AI stop, connection close and shutdown end it as they end a running job.
    queued = 8,
};

const char* async_job_state_name(AsyncJobState state) noexcept;

struct AsyncJobSnapshot {
    std::uint64_t job_id = 0;
    std::string ai_name;
    std::string session_id;
    AsyncConnectionTag conn;
    std::string tool_name;
    std::uint64_t started_at_ms = 0;
    std::uint64_t deadline_ms = 0;
    AsyncJobState state = AsyncJobState::running;
    bool group_alive = false;
    bool worker_active = false;
    bool waiting = false;  // for a descriptor slot: its work has not begun
    std::uint32_t replies_delivered = 0;
};

struct AsyncJobSpec {
    std::string ai_name;
    std::string session_id = "0";
    AsyncConnectionTag conn;
    std::string tool_name;
    std::uint64_t started_at_ms = 0;
    // 0 means unbounded until explicit completion, cancellation, connection close, AI stop, or shutdown.
    // A deadline counts from the job's start, as v1.0.80's helper timeout starts when the helper is spawned
    // (drivers/claude/src/nova.ts runNovaOn, tools/reserve/run.go runProject): a job that is queued has none while
    // it waits, and when it starts (stamped by the next check_deadlines(now)) its started_at_ms becomes now and its
    // deadline now + (deadline_ms - started_at_ms).
    std::uint64_t deadline_ms = 0;

    // Off-loop work callback (heap-owned; never capture stack locals by reference).
    // Empty for pure event-driven waits completed via AsyncJobCoordinator::complete(job_id, payload).
    using WorkFn = std::function<std::string(const std::atomic<bool>& cancel_requested)>;
    WorkFn work;
    // The work holds a descriptor of its own for as long as it runs (an outbound call's socket). As many such jobs run
    // at once as set_descriptor_slots allows; the rest are queued until it is their turn (descriptor_slots.h), then take
    // their place in the queue for a worker. As for every queued job, the deadline counts from the start: the time spent
    // waiting never cuts the work short in the middle of what it does.
    bool holds_descriptor = false;
    // The work keeps a processor busy for as long as it runs (a search of the source): kFewAtOnce such jobs run at once,
    // in all, and the AIs take turns for them as for the descriptors, so that no AI's searches take every worker, the
    // machine's memory or the loop's own time. None is refused. Not with holds_descriptor.
    bool few_at_once = false;
    // A title read. The drain passes over the job and over its completion: an update, a stop, an account move and the
    // idle colour do not wait for it. The read is still delivered.
    bool passes_drain = false;

    // Its reply only begins the next job of the same call (nexus_ssh's read of the fleet, then its command). Until that reply is
    // given the call can still be ended: a cancel or a stop of its AI that comes when the work is done takes the reply's place.
    bool more_follows = false;

    // Invoked once, synchronously, when the job ends by cancel, timeout, worker exception, connection close, AI stop,
    // or engine shutdown: for a running job while its external resource / process group may still be alive (PR A2
    // hooks Process::kill_group here); for a queued job, which never started, there is no group yet, so it must
    // tolerate having nothing to stop.
    using CancelFn = std::function<void()>;
    CancelFn on_cancel;

    // Invoked at most once, strictly on the engine loop thread inside drain_completions(),
    // and only if `conn` (both connection_id and generation) is still open at delivery time.
    using ReplyFn = std::function<void(std::string)>;
    ReplyFn on_reply;

    // A job in a room of its own, with its own max_workers_ workers and its own queue: ordinary jobs that keep all of
    // theirs busy never hold it up, nor it them. The admin AI's shell guards' judgements (admin_guard_jobs.h) use it: a
    // guarded shell command must not wait for other AIs' work.
    bool reserved_room = false;
    // The same, a room for each AI: the commands an AI runs in its own shell. However many it leaves running, they
    // keep no worker from another AI's jobs, nor from its own other tools.
    bool own_room = false;

    // Optional formatted reply factories when terminated while connection remains open (invoked outside mu_).
    std::function<std::string()> make_timeout_reply;
    std::function<std::string()> make_cancel_reply;
    std::function<std::string()> make_stop_reply;
    std::function<std::string(const std::string& error)> make_error_reply;
};

// The seat a job of the server's own runs under when it is done for `ai`: an AI's stop ends that AI's jobs and refuses
// new ones, and must not end what the server does to start the AI again. ':' is in no AI's name, so none is this seat.
inline std::string server_job_owner(std::string_view ai) { return "nexus-server:" + std::string(ai); }

class AsyncJobCoordinator {
public:
    explicit AsyncJobCoordinator(bool manual_executor = false);
    ~AsyncJobCoordinator();

    AsyncJobCoordinator(const AsyncJobCoordinator&) = delete;
    AsyncJobCoordinator& operator=(const AsyncJobCoordinator&) = delete;

    // Initializes cross-platform loop wakeup handles via core::platform::local_pair.
    [[nodiscard]] core::platform::Status open_wakeup();

    // Registers or rotates `connection_id` to a fresh monotonic generation, cancelling any prior jobs on it.
    AsyncConnectionTag open_connection(std::uint64_t connection_id);
    // Returns the active generation for `connection_id`, opening one if none is currently active.
    AsyncConnectionTag ensure_connection(std::uint64_t connection_id);
    [[nodiscard]] bool is_connection_active(AsyncConnectionTag conn) const;
    [[nodiscard]] std::uint64_t active_generation(std::uint64_t connection_id) const;

    // Closes `connection_id`: immediately cancels/kills all running jobs on it and drops pending replies.
    void on_connection_closed(std::uint64_t connection_id);

    // "Stopped is stopped": cancels/kills all running jobs of `ai_name` and blocks new submissions until resumed.
    void on_ai_stopped(std::string_view ai_name);
    void on_ai_resumed(std::string_view ai_name);
    [[nodiscard]] bool is_ai_stopped(std::string_view ai_name) const;

    // Submits a new async job. Fails immediately (affecting only this submission) if `conn` is closed/stale,
    // `ai_name` is stopped, or the job could start now but its worker thread cannot be created. A job with work
    // submitted while all max_workers_ (1024) workers are busy is never refused: it is queued and starts, in
    // submission order, when a worker frees. A workerless wait (no `work`) never waits for a worker.
    [[nodiscard]] core::platform::Status submit(AsyncJobSpec spec, std::uint64_t* out_job_id = nullptr);

    // Completes a running job with `reply_payload` (thread-safe; returns false if already terminal).
    bool complete(std::uint64_t job_id, std::string reply_payload);

    // Cancels a single running or queued job, invoking `on_cancel` and queueing `make_cancel_reply` if connection is
    // open. A queued job leaves the queue and never starts. One that is done, with more_follows, is cancelled as long as its
    // reply is not given.
    bool cancel_job(std::uint64_t job_id);

    // Retires a running job silently without invoking `on_cancel` or queueing any completion reply
    // (used when post-submit setup rejects synchronously and the caller sends its own refusal reply).
    bool abort_without_reply(std::uint64_t job_id);

    // Checks `deadline_ms` against `now_ms`, cancelling expired jobs and queueing timeout replies. First stamps each
    // job started from the queue since the last call: its started_at_ms and deadline count from `now_ms`.
    std::size_t check_deadlines(std::uint64_t now_ms);

    // Ends the loop's wait, from any thread: another source has something for it.
    void wake() { signal_wakeup(); }

    // Drains non-blocking wakeup bytes and delivers all pending completions on the caller (engine loop) thread.
    std::size_t drain_completions();

    // Waits up to `timeout_ms` on the local_pair wakeup handle (loop thread only).
    void wait_for_wakeup(int timeout_ms);

    // The wakeup handle's read end, for a loop that waits on it among its other sources (invalid_handle when none);
    // drain_completions empties it. Loop thread only.
    [[nodiscard]] core::platform::native_handle wakeup_read_handle();

    // Deterministic manual executor hooks for unit tests and trace walks (zero real threads or sleeps). The manual
    // executor has max_workers_ simulated workers: a started job waits for one of these calls; finishing it frees its
    // worker for the oldest queued job. finish_manual_worker refuses a queued job (it has no worker).
    bool run_next_manual_work();
    bool finish_manual_worker(std::uint64_t job_id);

    [[nodiscard]] std::size_t running_job_count() const;
    [[nodiscard]] std::size_t queued_job_count() const;
    // The queued jobs' ids, oldest first (the order they start in).
    [[nodiscard]] std::vector<std::uint64_t> queued_job_ids() const;
    [[nodiscard]] std::size_t active_worker_count() const;
    [[nodiscard]] std::size_t worker_thread_count() const;
    [[nodiscard]] bool has_active_work() const;
    [[nodiscard]] bool has_pending_completions() const;
    [[nodiscard]] std::size_t pending_completion_count() const;
    [[nodiscard]] std::size_t tracked_job_count_for_test() const;

    // Non-empty iff any job that holds an upgrade is running or queued, any such worker is still unwinding, or such a
    // completion awaits flush. A title read is passed over, job and completion.
    [[nodiscard]] std::string format_drain_refusal(std::uint64_t now_ms) const;

    [[nodiscard]] std::vector<AsyncJobSnapshot> snapshot_jobs() const;
    [[nodiscard]] std::optional<AsyncJobSnapshot> snapshot_job(std::uint64_t job_id) const;

    // How many jobs with holds_descriptor run at once (at least 1); before the first such job is submitted.
    void set_descriptor_slots(std::size_t slots);

    // Sets the bound on workers (kMaxAsyncWorkers by default); raising it starts queued jobs.
    void set_max_workers_for_test(std::size_t workers);
    void set_thread_spawn_fault_for_test(bool fail);

    // Ends all running and queued jobs, drops undelivered completions, joins all worker threads, and closes wakeup
    // handles.
    // `join` false: every job is cancelled and none is taken any more, and the threads are left to end, for a caller that has
    // something else to wait for meanwhile; shutdown() follows.
    void shutdown(bool join = true);

private:
    struct JobRecord {
        std::uint64_t job_id = 0;
        std::string ai_key;
        std::string ai_name;
        std::string session_id;
        AsyncConnectionTag conn;
        std::string tool_name;
        std::uint64_t started_at_ms = 0;
        std::uint64_t deadline_ms = 0;
        AsyncJobState state = AsyncJobState::running;
        std::atomic<bool> cancel_requested{false};
        bool group_alive = true;
        bool worker_active = false;
        bool holds_slot = false;  // a descriptor slot, until its worker is released or it leaves the queue unstarted
        bool few_at_once = false; // the slot is one of few_slots_
        bool passes_drain = false;
        bool waiting = false;     // for one: in waiting_work_, not in its room's queue
        std::string room;  // rooms_
        bool reply_claimed = false;
        bool more_follows = false;
        // Started from the queue and not yet stamped by check_deadlines: started_at_ms and the deadline count from
        // the stamp. `timeout_after_start_ms` is deadline_ms - started_at_ms as submitted (with_deadline: one given).
        bool start_unstamped = false;
        bool with_deadline = false;
        std::uint64_t timeout_after_start_ms = 0;
        std::uint32_t replies_delivered = 0;
        AsyncJobSpec::CancelFn on_cancel;
        AsyncJobSpec::ReplyFn on_reply;
        std::function<std::string()> make_timeout_reply;
        std::function<std::string()> make_cancel_reply;
        std::function<std::string()> make_stop_reply;
        std::function<std::string(const std::string&)> make_error_reply;
        // Once a job has ended (one with more_follows: once its reply is given) only the one that says so is wanted, and it has been
        // taken: the record stays in the history,
        // and what these hold (a long answer whole) must not stay with it.
        void drop_endings() {
            make_timeout_reply = {};
            make_cancel_reply = {};
            make_stop_reply = {};
            make_error_reply = {};
        }
    };

    struct WorkItem {
        std::shared_ptr<JobRecord> rec;
        AsyncJobSpec::WorkFn work;
    };

    // The ordinary jobs' (""), the reserved one ("guard") and each AI's own ("ai:" and its key).
    struct Room {
        // Jobs whose worker_active is true: started and not yet released (at most max_workers_).
        std::size_t busy_workers = 0;
        // Queued jobs, oldest first: each is AsyncJobState::queued (every way a job ends takes it out). While a worker
        // is free it is empty.
        std::deque<WorkItem> queue;
    };

    struct PendingCompletion {
        std::shared_ptr<JobRecord> rec;
        std::string payload;
    };

    // The reply that waits for `rec`, one with more_follows whose work is done; null: there is none, or it was ended.
    [[nodiscard]] PendingCompletion* waiting_step_locked(const std::shared_ptr<JobRecord>& rec);
    static std::string canonical_ai(std::string_view ai_name);
    [[nodiscard]] bool is_connection_active_locked(AsyncConnectionTag conn) const;
    [[nodiscard]] std::size_t running_count_locked() const;
    // Jobs queued for a worker, in either room, or for a descriptor slot.
    [[nodiscard]] std::size_t queued_count_locked() const;
    void prune_retired_jobs_locked();
    [[nodiscard]] core::platform::Status ensure_thread_for_start_locked();
    void start_queued_locked(Room& room, bool caller_takes_one);
    [[nodiscard]] Room& room_of(const std::string& room) { return rooms_[room]; }
    void unqueue_ended_locked(std::vector<WorkItem>& dropped);
    // Gives the job's descriptor slot back; the waiting job whose turn it is takes it and joins its room's queue.
    void release_slot_locked(JobRecord& rec);
    void release_worker_locked(const std::shared_ptr<JobRecord>& rec, bool caller_takes_one);
    void fail_worker(std::uint64_t job_id, const std::string& err_msg);
    void release_worker(const std::shared_ptr<JobRecord>& rec, bool caller_takes_one);
    void execute_work_item(WorkItem& item, bool caller_takes_one);
    void worker_loop();
    void signal_wakeup();
    void drain_wake_pipe_nonblocking();

    const bool manual_executor_ = false;

    mutable std::mutex mu_;
    std::condition_variable worker_cv_;
    bool shutting_down_ = false;
    bool join_started_ = false;
    std::size_t max_workers_ = kMaxAsyncWorkers;
    bool force_thread_spawn_fault_ = false;
    std::size_t idle_workers_ = 0;
    std::map<std::string, Room> rooms_{{"", Room{}}, {"guard", Room{}}};

    std::uint64_t next_generation_ = 0;
    std::map<std::uint64_t, std::uint64_t> active_connections_;
    std::set<std::string> stopped_ais_;

    std::uint64_t next_job_id_ = 0;
    std::map<std::uint64_t, std::shared_ptr<JobRecord>> jobs_;
    std::deque<std::uint64_t> retired_order_;
    // Queued jobs that wait for a slot (a descriptor's, or few_at_once's) before a worker are in waiting_work_, by job id.
    DescriptorSlots descriptor_slots_{kMaxAsyncWorkers};
    // The same for the jobs with few_at_once, which wait in waiting_work_ too.
    DescriptorSlots few_slots_{kFewAtOnce};
    [[nodiscard]] DescriptorSlots& slots_of(const JobRecord& rec) noexcept { return rec.few_at_once ? few_slots_ : descriptor_slots_; }
    std::map<std::uint64_t, WorkItem> waiting_work_;
    // Started jobs waiting for a thread (or, with the manual executor, for run_next_manual_work/finish_manual_worker).
    std::deque<WorkItem> ready_;
    std::deque<PendingCompletion> completions_;
    std::vector<std::thread> workers_;

    std::mutex wake_read_mu_;
    std::mutex wake_write_mu_;
    core::platform::Handle wake_read_;
    core::platform::Handle wake_write_;
    std::atomic<bool> wake_armed_{false};
};

}  // namespace nexus::app::engine
