#include "app/engine/async_jobs.h"

#include <algorithm>
#include <cerrno>
#include <exception>
#include <limits>
#include <system_error>
#include <utility>

namespace nexus::app::engine {

namespace {
using Code = core::platform::Code;
using Status = core::platform::Status;
constexpr std::size_t kMaxRetiredHistory = 4096;

// Not yet ended: running, or queued for a worker.
bool is_live(AsyncJobState state) {
    return state == AsyncJobState::running || state == AsyncJobState::queued;
}
}  // namespace

const char* async_job_state_name(AsyncJobState state) noexcept {
    switch (state) {
        case AsyncJobState::running: return "running";
        case AsyncJobState::finished: return "finished";
        case AsyncJobState::failed: return "failed";
        case AsyncJobState::timed_out: return "timed_out";
        case AsyncJobState::cancelled: return "cancelled";
        case AsyncJobState::conn_closed: return "conn_closed";
        case AsyncJobState::ai_stopped: return "ai_stopped";
        case AsyncJobState::engine_closed: return "engine_closed";
        case AsyncJobState::queued: return "queued";
    }
    return "unknown";
}

AsyncJobCoordinator::AsyncJobCoordinator(bool manual_executor)
    : manual_executor_(manual_executor) {}

AsyncJobCoordinator::~AsyncJobCoordinator() {
    shutdown();
}

std::string AsyncJobCoordinator::canonical_ai(std::string_view ai_name) {
    std::string out;
    out.reserve(ai_name.size());
    for (char ch : ai_name) {
        if (ch >= 'A' && ch <= 'Z') out.push_back(static_cast<char>(ch - 'A' + 'a'));
        else out.push_back(ch);
    }
    return out;
}

Status AsyncJobCoordinator::open_wakeup() {
    std::scoped_lock lock(wake_read_mu_, wake_write_mu_);
    if (wake_read_.valid() && wake_write_.valid()) return Status{};
    wake_read_.reset();
    wake_write_.reset();
    wake_armed_.store(false, std::memory_order_release);
    return core::platform::local_pair(wake_read_, wake_write_);
}

void AsyncJobCoordinator::signal_wakeup() {
    if (wake_armed_.exchange(true, std::memory_order_acq_rel)) return;
    std::lock_guard<std::mutex> lock(wake_write_mu_);
    if (!wake_write_.valid()) return;
    const char byte = 'w';
    (void)core::platform::write_all_timeout(wake_write_, &byte, 1, 0);
}

void AsyncJobCoordinator::drain_wake_pipe_nonblocking() {
    std::lock_guard<std::mutex> lock(wake_read_mu_);
    if (!wake_read_.valid()) return;
    char scratch[64];
    for (;;) {
        std::size_t got = 0;
        const Status rs = core::platform::read_some_timeout(wake_read_, scratch, sizeof(scratch), 0, got);
        if (!rs.ok() || got == 0) break;
    }
}

core::platform::native_handle AsyncJobCoordinator::wakeup_read_handle() {
    std::lock_guard<std::mutex> lock(wake_read_mu_);
    return wake_read_.valid() ? wake_read_.get() : core::platform::invalid_handle;
}

void AsyncJobCoordinator::wait_for_wakeup(int timeout_ms) {
    {
        std::lock_guard<std::mutex> lock(wake_read_mu_);
        if (!wake_read_.valid()) return;
        char scratch[64];
        std::size_t got = 0;
        (void)core::platform::read_some_timeout(wake_read_, scratch, sizeof(scratch), timeout_ms, got);
    }
    std::lock_guard<std::mutex> lock(mu_);
    if (completions_.empty()) {
        wake_armed_.store(false, std::memory_order_release);
    }
}

bool AsyncJobCoordinator::is_connection_active_locked(AsyncConnectionTag conn) const {
    if (conn.generation == 0) return false;
    const auto it = active_connections_.find(conn.connection_id);
    return it != active_connections_.end() && it->second == conn.generation;
}

bool AsyncJobCoordinator::is_connection_active(AsyncConnectionTag conn) const {
    std::lock_guard<std::mutex> lock(mu_);
    return is_connection_active_locked(conn);
}

std::uint64_t AsyncJobCoordinator::active_generation(std::uint64_t connection_id) const {
    std::lock_guard<std::mutex> lock(mu_);
    const auto it = active_connections_.find(connection_id);
    return it != active_connections_.end() ? it->second : 0;
}

AsyncConnectionTag AsyncJobCoordinator::open_connection(std::uint64_t connection_id) {
    std::vector<AsyncJobSpec::CancelFn> cancels;
    std::vector<WorkItem> dropped;
    AsyncConnectionTag tag{connection_id, 0};
    {
        std::lock_guard<std::mutex> lock(mu_);
        if (shutting_down_) return tag;
        // Cancel any lingering jobs on a replaced connection slot before rotating generation.
        for (auto& [jid, rec] : jobs_) {
            (void)jid;
            if (is_live(rec->state) && rec->conn.connection_id == connection_id) {
                rec->state = AsyncJobState::conn_closed;
                rec->cancel_requested.store(true, std::memory_order_release);
                rec->group_alive = false;
                rec->on_reply = {};
                rec->drop_endings();
                if (rec->on_cancel) {
                    cancels.push_back(std::move(rec->on_cancel));
                    rec->on_cancel = {};
                }
                if (!rec->worker_active) {
                    retired_order_.push_back(rec->job_id);
                }
            }
        }
        for (auto it = completions_.begin(); it != completions_.end();) {
            if (it->rec->conn.connection_id == connection_id) {
                it->rec->on_reply = {};
                it->rec->drop_endings();
                if (!it->rec->worker_active) {
                    retired_order_.push_back(it->rec->job_id);
                }
                it = completions_.erase(it);
            } else {
                ++it;
            }
        }
        unqueue_ended_locked(dropped);
        const std::uint64_t gen = ++next_generation_;
        active_connections_[connection_id] = gen;
        tag.generation = gen;
        prune_retired_jobs_locked();
    }
    for (auto& fn : cancels) {
        try { fn(); } catch (...) {}
    }
    return tag;
}

AsyncConnectionTag AsyncJobCoordinator::ensure_connection(std::uint64_t connection_id) {
    std::lock_guard<std::mutex> lock(mu_);
    if (shutting_down_) return {connection_id, 0};
    const auto it = active_connections_.find(connection_id);
    if (it != active_connections_.end()) {
        return {connection_id, it->second};
    }
    const std::uint64_t gen = ++next_generation_;
    active_connections_[connection_id] = gen;
    return {connection_id, gen};
}

void AsyncJobCoordinator::on_connection_closed(std::uint64_t connection_id) {
    std::vector<AsyncJobSpec::CancelFn> cancels;
    std::vector<WorkItem> dropped;
    {
        std::lock_guard<std::mutex> lock(mu_);
        active_connections_.erase(connection_id);
        for (auto& [jid, rec] : jobs_) {
            (void)jid;
            if (is_live(rec->state) && rec->conn.connection_id == connection_id) {
                rec->state = AsyncJobState::conn_closed;
                rec->cancel_requested.store(true, std::memory_order_release);
                rec->group_alive = false;
                rec->on_reply = {};
                rec->drop_endings();
                if (rec->on_cancel) {
                    cancels.push_back(std::move(rec->on_cancel));
                    rec->on_cancel = {};
                }
                if (!rec->worker_active) {
                    retired_order_.push_back(rec->job_id);
                }
            }
        }
        for (auto it = completions_.begin(); it != completions_.end();) {
            if (it->rec->conn.connection_id == connection_id) {
                it->rec->on_reply = {};
                it->rec->drop_endings();
                if (!it->rec->worker_active) {
                    retired_order_.push_back(it->rec->job_id);
                }
                it = completions_.erase(it);
            } else {
                ++it;
            }
        }
        unqueue_ended_locked(dropped);
        prune_retired_jobs_locked();
    }
    for (auto& fn : cancels) {
        try { fn(); } catch (...) {}
    }
}

void AsyncJobCoordinator::on_ai_stopped(std::string_view ai_name) {
    const std::string key = canonical_ai(ai_name);
    if (key.empty()) return;
    struct PendingStopReply {
        std::shared_ptr<JobRecord> rec;
        std::function<std::string()> factory;
    };
    std::vector<AsyncJobSpec::CancelFn> cancels;
    std::vector<PendingStopReply> to_format;
    std::vector<WorkItem> dropped;
    {
        std::lock_guard<std::mutex> lock(mu_);
        stopped_ais_.insert(key);
        for (PendingCompletion& c : completions_) {
            if (c.rec->ai_key != key || waiting_step_locked(c.rec) == nullptr) continue;
            c.rec->state = AsyncJobState::ai_stopped;
            c.payload = c.rec->make_stop_reply ? c.rec->make_stop_reply() : "STOPPED: AI seat was stopped";
        }
        for (auto& [jid, rec] : jobs_) {
            (void)jid;
            if (is_live(rec->state) && rec->ai_key == key) {
                rec->state = AsyncJobState::ai_stopped;
                rec->cancel_requested.store(true, std::memory_order_release);
                rec->group_alive = false;
                if (rec->on_cancel) {
                    cancels.push_back(std::move(rec->on_cancel));
                    rec->on_cancel = {};
                }
                if (!shutting_down_ && is_connection_active_locked(rec->conn) &&
                    !rec->reply_claimed && rec->on_reply && rec->make_stop_reply) {
                    rec->reply_claimed = true;
                    to_format.push_back(PendingStopReply{rec, std::move(rec->make_stop_reply)});
                } else {
                    rec->on_reply = {};
                    if (!rec->worker_active) {
                        retired_order_.push_back(rec->job_id);
                    }
                }
                rec->drop_endings();
            }
        }
        unqueue_ended_locked(dropped);
        prune_retired_jobs_locked();
    }
    for (auto& fn : cancels) {
        try { fn(); } catch (...) {}
    }
    std::vector<PendingCompletion> formatted;
    formatted.reserve(to_format.size());
    for (auto& item : to_format) {
        std::string text = "STOPPED: AI seat was stopped";
        try { text = item.factory(); } catch (...) {}
        formatted.push_back(PendingCompletion{std::move(item.rec), std::move(text)});
    }
    bool need_wake = false;
    if (!formatted.empty()) {
        std::lock_guard<std::mutex> lock(mu_);
        for (auto& item : formatted) {
            if (!shutting_down_ && is_connection_active_locked(item.rec->conn) && item.rec->on_reply) {
                completions_.push_back(std::move(item));
                need_wake = true;
            } else {
                item.rec->on_reply = {};
                if (!item.rec->worker_active) {
                    retired_order_.push_back(item.rec->job_id);
                }
            }
        }
        prune_retired_jobs_locked();
    }
    if (need_wake) signal_wakeup();
}

void AsyncJobCoordinator::on_ai_resumed(std::string_view ai_name) {
    const std::string key = canonical_ai(ai_name);
    if (key.empty()) return;
    std::lock_guard<std::mutex> lock(mu_);
    stopped_ais_.erase(key);
}

bool AsyncJobCoordinator::is_ai_stopped(std::string_view ai_name) const {
    const std::string key = canonical_ai(ai_name);
    if (key.empty()) return false;
    std::lock_guard<std::mutex> lock(mu_);
    return stopped_ais_.count(key) > 0;
}

std::size_t AsyncJobCoordinator::queued_count_locked() const {
    std::size_t n = waiting_work_.size();
    for (auto& [room_name, room] : rooms_) n += room.queue.size();
    return n;
}

std::size_t AsyncJobCoordinator::running_count_locked() const {
    std::size_t n = 0;
    for (const auto& [jid, rec] : jobs_) {
        (void)jid;
        if (rec->state == AsyncJobState::running) ++n;
    }
    return n;
}

void AsyncJobCoordinator::prune_retired_jobs_locked() {
    while (retired_order_.size() > kMaxRetiredHistory) {
        const std::uint64_t old_id = retired_order_.front();
        retired_order_.pop_front();
        const auto it = jobs_.find(old_id);
        if (it != jobs_.end() &&
            !is_live(it->second->state) &&
            !it->second->worker_active &&
            !it->second->on_reply) {
            jobs_.erase(it);
        }
    }
}

Status AsyncJobCoordinator::ensure_thread_for_start_locked() {
    if (manual_executor_) return Status{};
    if (force_thread_spawn_fault_) {
        return {Code::os, EAGAIN, "async job thread spawn refused: resource temporarily unavailable"};
    }
    // An idle thread takes it, or, with every room's threads there already, one not running a job does: a thread runs
    // only a job whose worker is busy, and a room starts a job only when fewer than max_workers_ of its own are.
    if (idle_workers_ > ready_.size() || workers_.size() >= rooms_.size() * max_workers_) return Status{};
    try {
        workers_.emplace_back(&AsyncJobCoordinator::worker_loop, this);
    } catch (const std::system_error& e) {
        return {Code::os, e.code().value(), std::string("async job thread spawn refused: ") + e.what()};
    } catch (...) {
        return {Code::os, EAGAIN, "async job thread spawn refused"};
    }
    return Status{};
}

// Starts queued jobs, oldest first, while a worker is free. With caller_takes_one, the calling worker thread (which
// has just freed its worker) takes the first itself, so no thread is created or woken for it.
void AsyncJobCoordinator::start_queued_locked(Room& room, bool caller_takes_one) {
    while (!shutting_down_ && !room.queue.empty() && room.busy_workers < max_workers_) {
        WorkItem item = std::move(room.queue.front());
        room.queue.pop_front();
        auto& rec = item.rec;
        rec->state = AsyncJobState::running;
        rec->worker_active = true;
        rec->group_alive = true;
        rec->start_unstamped = true;
        ++room.busy_workers;
        if (!caller_takes_one) (void)ensure_thread_for_start_locked();
        ready_.push_back(std::move(item));
        if (!manual_executor_ && !caller_takes_one) worker_cv_.notify_one();
        caller_takes_one = false;
    }
}

// Takes every job that has ended while queued out of the queue (it never starts); the items go to `dropped`, so
// their closures are destroyed after mu_ is released.
void AsyncJobCoordinator::unqueue_ended_locked(std::vector<WorkItem>& dropped) {
    for (auto it = waiting_work_.begin(); it != waiting_work_.end();) {
        if (it->second.rec->state != AsyncJobState::queued) {
            (void)slots_of(*it->second.rec).drop(it->first);
            it->second.rec->waiting = false;
            dropped.push_back(std::move(it->second));
            it = waiting_work_.erase(it);
        } else {
            ++it;
        }
    }
    const std::size_t from_queue = dropped.size();
    for (auto& [room_name, room] : rooms_) {
        for (auto it = room.queue.begin(); it != room.queue.end();) {
            if (it->rec->state != AsyncJobState::queued) {
                dropped.push_back(std::move(*it));
                it = room.queue.erase(it);
            } else {
                ++it;
            }
        }
    }
    // Only now, as it appends to a room's queue. Every worker of that room is busy (a job was
    // queued for one), so nothing starts here.
    for (std::size_t i = from_queue; i < dropped.size(); ++i) release_slot_locked(*dropped[i].rec);
}

Status AsyncJobCoordinator::submit(AsyncJobSpec spec, std::uint64_t* out_job_id) {
    if (out_job_id) *out_job_id = 0;
    const std::string key = canonical_ai(spec.ai_name);
    if (key.empty() || spec.tool_name.empty()) {
        return {Code::invalid, 0, "async job submit: missing AI seat or tool name"};
    }
    std::lock_guard<std::mutex> lock(mu_);
    if (shutting_down_) {
        return {Code::closed, 0, "async job submit: engine shutting down"};
    }
    if (stopped_ais_.count(key) > 0) {
        return {Code::busy, 0, "async job submit: AI seat '" + spec.ai_name + "' is stopped"};
    }
    if (!is_connection_active_locked(spec.conn)) {
        return {Code::closed, 0, "async job submit: connection is closed or generation expired"};
    }
    // No count of jobs refuses one: a job with work starts now if a worker is free and none waits, else it is
    // queued behind the others (row 3.9).
    const bool with_work = static_cast<bool>(spec.work);
    // One that holds a descriptor needs a slot first (descriptor_slots.h).
    const bool holds = with_work && (spec.holds_descriptor || spec.few_at_once);
    const bool waits = holds && !(spec.few_at_once ? few_slots_ : descriptor_slots_).has_room();
    const std::string room_name = spec.reserved_room ? "guard" : spec.own_room ? "ai:" + key : std::string();
    Room& room = room_of(room_name);
    const bool start_now = with_work && !waits && room.queue.empty() && room.busy_workers < max_workers_;
    if (start_now) {
        if (Status ws = ensure_thread_for_start_locked(); !ws.ok()) return ws;
    }

    auto rec = std::make_shared<JobRecord>();
    rec->job_id = ++next_job_id_;
    rec->room = room_name;
    rec->few_at_once = spec.few_at_once;
    rec->passes_drain = spec.passes_drain;
    rec->ai_key = key;
    rec->ai_name = std::move(spec.ai_name);
    rec->session_id = std::move(spec.session_id);
    rec->conn = spec.conn;
    rec->tool_name = std::move(spec.tool_name);
    rec->started_at_ms = spec.started_at_ms;
    rec->deadline_ms = spec.deadline_ms;
    rec->worker_active = start_now;
    if (with_work && !start_now) {
        // Its deadline counts from its start: none while it waits.
        rec->state = AsyncJobState::queued;
        rec->group_alive = false;
        rec->with_deadline = spec.deadline_ms != 0;
        rec->timeout_after_start_ms =
            spec.deadline_ms > spec.started_at_ms ? spec.deadline_ms - spec.started_at_ms : 0;
        rec->deadline_ms = 0;
    }
    rec->more_follows = spec.more_follows;
    rec->on_cancel = std::move(spec.on_cancel);
    rec->on_reply = std::move(spec.on_reply);
    rec->make_timeout_reply = std::move(spec.make_timeout_reply);
    rec->make_cancel_reply = std::move(spec.make_cancel_reply);
    rec->make_stop_reply = std::move(spec.make_stop_reply);
    rec->make_error_reply = std::move(spec.make_error_reply);

    const std::uint64_t jid = rec->job_id;
    jobs_.emplace(jid, rec);
    if (out_job_id) *out_job_id = jid;

    if (holds) {
        rec->holds_slot = slots_of(*rec).admit(jid, key);
        rec->waiting = !rec->holds_slot;
    }
    if (rec->waiting) {
        waiting_work_.emplace(jid, WorkItem{rec, std::move(spec.work)});
    } else if (start_now) {
        ++room.busy_workers;
        ready_.push_back(WorkItem{rec, std::move(spec.work)});
        if (!manual_executor_) worker_cv_.notify_one();
    } else if (with_work) {
        room.queue.push_back(WorkItem{rec, std::move(spec.work)});
    }
    return Status{};
}

void AsyncJobCoordinator::release_slot_locked(JobRecord& rec) {
    if (!rec.holds_slot) return;
    rec.holds_slot = false;
    const auto next = slots_of(rec).finish(rec.ai_key);
    if (!next) return;
    const auto it = waiting_work_.find(*next);
    if (it == waiting_work_.end()) return;  // never: a job leaves both together
    it->second.rec->waiting = false;
    it->second.rec->holds_slot = true;
    room_of(it->second.rec->room).queue.push_back(std::move(it->second));
    waiting_work_.erase(it);
}

// The job's worker is free again (its work returned, or it ended before a thread took it): the oldest queued job
// takes it.
void AsyncJobCoordinator::release_worker_locked(const std::shared_ptr<JobRecord>& rec, bool caller_takes_one) {
    if (!rec || !rec->worker_active) return;
    rec->worker_active = false;
    Room& room = room_of(rec->room);
    if (room.busy_workers > 0) --room.busy_workers;
    if (rec->state != AsyncJobState::running && !rec->on_reply) {
        retired_order_.push_back(rec->job_id);
        prune_retired_jobs_locked();
    }
    release_slot_locked(*rec);
    start_queued_locked(room, caller_takes_one);
    // The slot may have gone to a job of the other room, which has a worker free.
    for (auto& [other_name, other] : rooms_) start_queued_locked(other, /*caller_takes_one=*/false);
}

void AsyncJobCoordinator::release_worker(const std::shared_ptr<JobRecord>& rec, bool caller_takes_one) {
    std::lock_guard<std::mutex> lock(mu_);
    release_worker_locked(rec, caller_takes_one);
}

void AsyncJobCoordinator::fail_worker(std::uint64_t job_id, const std::string& err_msg) {
    AsyncJobSpec::CancelFn cancel_fn;
    std::function<std::string(const std::string&)> make_err_fn;
    std::shared_ptr<JobRecord> target;
    bool send_reply = false;
    {
        std::lock_guard<std::mutex> lock(mu_);
        const auto it = jobs_.find(job_id);
        if (it == jobs_.end() || it->second->state != AsyncJobState::running) return;
        target = it->second;
        target->state = AsyncJobState::failed;
        target->cancel_requested.store(true, std::memory_order_release);
        target->group_alive = false;
        cancel_fn = std::move(target->on_cancel);
        target->on_cancel = {};
        if (!shutting_down_ && is_connection_active_locked(target->conn) &&
            !target->reply_claimed && target->on_reply) {
            target->reply_claimed = true;
            send_reply = true;
            make_err_fn = std::move(target->make_error_reply);
        } else {
            target->on_reply = {};
        }
        if (!target->more_follows) target->drop_endings();
    }
    if (cancel_fn) {
        try { cancel_fn(); } catch (...) {}
    }
    if (!send_reply || !target) return;

    std::string payload = "ERROR: async worker threw exception: " + err_msg;
    if (make_err_fn) {
        try { payload = make_err_fn(err_msg); } catch (...) {}
    }
    bool need_wake = false;
    {
        std::lock_guard<std::mutex> lock(mu_);
        if (!shutting_down_ && is_connection_active_locked(target->conn) && target->on_reply) {
            completions_.push_back(PendingCompletion{target, std::move(payload)});
            need_wake = true;
        } else {
            target->on_reply = {};
        }
    }
    if (need_wake) signal_wakeup();
}

void AsyncJobCoordinator::execute_work_item(WorkItem& item, bool caller_takes_one) {
    struct WorkerScope {
        AsyncJobCoordinator* self;
        std::shared_ptr<JobRecord> rec;
        bool caller_takes_one;
        ~WorkerScope() { self->release_worker(rec, caller_takes_one); }
    } scope{this, item.rec, caller_takes_one};

    std::string payload;
    bool ok = false;
    std::string err_msg;
    try {
        payload = item.work(item.rec->cancel_requested);
        ok = true;
    } catch (const std::exception& e) {
        err_msg = e.what() ? e.what() : "std::exception";
    } catch (...) {
        err_msg = "unknown exception";
    }
    if (ok) {
        (void)complete(item.rec->job_id, std::move(payload));
    } else {
        fail_worker(item.rec->job_id, err_msg);
    }
}

void AsyncJobCoordinator::worker_loop() {
    std::unique_lock<std::mutex> lock(mu_);
    for (;;) {
        if (shutting_down_) return;
        if (ready_.empty()) {
            ++idle_workers_;
            worker_cv_.wait(lock, [this] { return shutting_down_ || !ready_.empty(); });
            --idle_workers_;
            continue;
        }
        WorkItem item = std::move(ready_.front());
        ready_.pop_front();
        if (item.rec->state != AsyncJobState::running) {
            // Ended (cancel, timeout, stop, close) before a thread took it: its work never runs.
            release_worker_locked(item.rec, /*caller_takes_one=*/true);
            lock.unlock();
            item = {};
            lock.lock();
            continue;
        }
        lock.unlock();
        // This thread frees the job's worker at the end and takes the next started job itself.
        execute_work_item(item, /*caller_takes_one=*/true);
        item = {};
        lock.lock();
    }
}

bool AsyncJobCoordinator::run_next_manual_work() {
    WorkItem item;
    std::vector<WorkItem> dropped;
    {
        std::lock_guard<std::mutex> lock(mu_);
        while (!ready_.empty()) {
            item = std::move(ready_.front());
            ready_.pop_front();
            if (item.rec->state == AsyncJobState::running) break;
            release_worker_locked(item.rec, /*caller_takes_one=*/false);
            dropped.push_back(std::move(item));
            item = {};
        }
        if (!item.rec) return false;
    }
    execute_work_item(item, /*caller_takes_one=*/false);
    return true;
}

bool AsyncJobCoordinator::finish_manual_worker(std::uint64_t job_id) {
    WorkItem item;
    bool was_running = false;
    {
        std::lock_guard<std::mutex> lock(mu_);
        for (auto it = ready_.begin(); it != ready_.end(); ++it) {
            if (it->rec && it->rec->job_id == job_id) {
                item = std::move(*it);
                ready_.erase(it);
                was_running = (item.rec->state == AsyncJobState::running);
                if (!was_running) release_worker_locked(item.rec, /*caller_takes_one=*/false);
                break;
            }
        }
        if (!item.rec) {
            // A queued job has no worker to finish.
            const auto jit = jobs_.find(job_id);
            if (jit == jobs_.end() || !jit->second->worker_active) return false;
            release_worker_locked(jit->second, /*caller_takes_one=*/false);
            return true;
        }
    }
    if (was_running) {
        execute_work_item(item, /*caller_takes_one=*/false);
    }
    return true;
}

bool AsyncJobCoordinator::complete(std::uint64_t job_id, std::string reply_payload) {
    bool need_wake = false;
    {
        std::lock_guard<std::mutex> lock(mu_);
        const auto it = jobs_.find(job_id);
        if (it == jobs_.end() || it->second->state != AsyncJobState::running) return false;
        auto& rec = it->second;
        rec->state = AsyncJobState::finished;
        rec->group_alive = false;
        rec->on_cancel = {};
        if (!rec->more_follows) rec->drop_endings();
        if (!shutting_down_ && is_connection_active_locked(rec->conn) && !rec->reply_claimed && rec->on_reply) {
            rec->reply_claimed = true;
            completions_.push_back(PendingCompletion{rec, std::move(reply_payload)});
            need_wake = true;
        } else {
            rec->on_reply = {};
            if (!rec->worker_active) {
                retired_order_.push_back(rec->job_id);
                prune_retired_jobs_locked();
            }
        }
    }
    if (need_wake) signal_wakeup();
    return true;
}

AsyncJobCoordinator::PendingCompletion* AsyncJobCoordinator::waiting_step_locked(const std::shared_ptr<JobRecord>& rec) {
    const bool done = rec->state == AsyncJobState::finished || rec->state == AsyncJobState::failed || rec->state == AsyncJobState::timed_out;
    if (!rec->more_follows || !done) return nullptr;
    for (PendingCompletion& c : completions_) {
        if (c.rec == rec) return &c;
    }
    return nullptr;
}

bool AsyncJobCoordinator::cancel_job(std::uint64_t job_id) {
    AsyncJobSpec::CancelFn cancel_fn;
    std::function<std::string()> make_cancel_fn;
    std::shared_ptr<JobRecord> target;
    std::vector<WorkItem> dropped;
    bool send_reply = false;
    {
        std::lock_guard<std::mutex> lock(mu_);
        const auto it = jobs_.find(job_id);
        if (it == jobs_.end()) return false;
        if (!is_live(it->second->state)) {
            PendingCompletion* step = waiting_step_locked(it->second);
            if (step == nullptr) return false;
            it->second->state = AsyncJobState::cancelled;
            step->payload = it->second->make_cancel_reply ? it->second->make_cancel_reply() : "CANCELLED: async job cancelled";
            return true;
        }
        target = it->second;
        const bool was_queued = target->state == AsyncJobState::queued;
        target->state = AsyncJobState::cancelled;
        if (was_queued) unqueue_ended_locked(dropped);
        target->cancel_requested.store(true, std::memory_order_release);
        target->group_alive = false;
        cancel_fn = std::move(target->on_cancel);
        target->on_cancel = {};
        if (!shutting_down_ && is_connection_active_locked(target->conn) &&
            !target->reply_claimed && target->on_reply && target->make_cancel_reply) {
            target->reply_claimed = true;
            send_reply = true;
            make_cancel_fn = std::move(target->make_cancel_reply);
        } else {
            target->on_reply = {};
            if (!target->worker_active) {
                retired_order_.push_back(target->job_id);
                prune_retired_jobs_locked();
            }
        }
        target->drop_endings();
    }
    if (cancel_fn) {
        try { cancel_fn(); } catch (...) {}
    }
    if (!send_reply || !target) return true;

    std::string text = "CANCELLED: async job cancelled";
    try { text = make_cancel_fn(); } catch (...) {}
    bool need_wake = false;
    {
        std::lock_guard<std::mutex> lock(mu_);
        if (!shutting_down_ && is_connection_active_locked(target->conn) && target->on_reply) {
            completions_.push_back(PendingCompletion{target, std::move(text)});
            need_wake = true;
        } else {
            target->on_reply = {};
            if (!target->worker_active) {
                retired_order_.push_back(target->job_id);
                prune_retired_jobs_locked();
            }
        }
    }
    if (need_wake) signal_wakeup();
    return true;
}

bool AsyncJobCoordinator::abort_without_reply(std::uint64_t job_id) {
    std::lock_guard<std::mutex> lock(mu_);
    const auto it = jobs_.find(job_id);
    if (it == jobs_.end() || it->second->state != AsyncJobState::running) return false;
    auto& rec = it->second;
    // Strictly for synchronous post-submit rejection of pure event-driven waits (no worker thread).
    if (rec->worker_active) return false;
    rec->state = AsyncJobState::cancelled;
    rec->cancel_requested.store(true, std::memory_order_release);
    rec->group_alive = false;
    rec->reply_claimed = true;
    rec->on_cancel = {};
    rec->on_reply = {};
    rec->drop_endings();
    retired_order_.push_back(rec->job_id);
    prune_retired_jobs_locked();
    return true;
}

std::size_t AsyncJobCoordinator::check_deadlines(std::uint64_t now_ms) {
    struct PendingTimeoutReply {
        std::shared_ptr<JobRecord> rec;
        std::function<std::string()> factory;
    };
    std::vector<AsyncJobSpec::CancelFn> cancels;
    std::vector<PendingTimeoutReply> to_format;
    std::size_t expired = 0;
    {
        std::lock_guard<std::mutex> lock(mu_);
        for (auto& [jid, rec] : jobs_) {
            (void)jid;
            if (rec->state == AsyncJobState::running && rec->start_unstamped) {
                // Started from the queue since the last check: it started now, and its deadline counts from now.
                rec->start_unstamped = false;
                rec->started_at_ms = now_ms;
                if (rec->with_deadline) {
                    const std::uint64_t t = rec->timeout_after_start_ms;
                    constexpr std::uint64_t kMax = std::numeric_limits<std::uint64_t>::max();
                    rec->deadline_ms = now_ms <= kMax - t ? now_ms + t : kMax;
                    if (rec->deadline_ms == 0) rec->deadline_ms = 1;
                }
            }
            if (rec->state == AsyncJobState::running && rec->deadline_ms > 0 && now_ms >= rec->deadline_ms) {
                rec->state = AsyncJobState::timed_out;
                rec->cancel_requested.store(true, std::memory_order_release);
                rec->group_alive = false;
                if (rec->on_cancel) {
                    cancels.push_back(std::move(rec->on_cancel));
                    rec->on_cancel = {};
                }
                ++expired;
                if (!shutting_down_ && is_connection_active_locked(rec->conn) &&
                    !rec->reply_claimed && rec->on_reply && rec->make_timeout_reply) {
                    rec->reply_claimed = true;
                    to_format.push_back(PendingTimeoutReply{rec, std::move(rec->make_timeout_reply)});
                } else {
                    rec->on_reply = {};
                    if (!rec->worker_active) {
                        retired_order_.push_back(rec->job_id);
                    }
                }
                if (!rec->more_follows) rec->drop_endings();
            }
        }
        if (expired > 0) prune_retired_jobs_locked();
    }
    for (auto& fn : cancels) {
        try { fn(); } catch (...) {}
    }
    std::vector<PendingCompletion> formatted;
    formatted.reserve(to_format.size());
    for (auto& item : to_format) {
        std::string text = "TIMEOUT: async job exceeded deadline";
        try { text = item.factory(); } catch (...) {}
        formatted.push_back(PendingCompletion{std::move(item.rec), std::move(text)});
    }
    bool need_wake = false;
    if (!formatted.empty()) {
        std::lock_guard<std::mutex> lock(mu_);
        for (auto& item : formatted) {
            if (!shutting_down_ && is_connection_active_locked(item.rec->conn) && item.rec->on_reply) {
                completions_.push_back(std::move(item));
                need_wake = true;
            } else {
                item.rec->on_reply = {};
                if (!item.rec->worker_active) {
                    retired_order_.push_back(item.rec->job_id);
                }
            }
        }
        prune_retired_jobs_locked();
    }
    if (need_wake) signal_wakeup();
    return expired;
}

std::size_t AsyncJobCoordinator::drain_completions() {
    drain_wake_pipe_nonblocking();

    // One at a time, those that are there now: what a reply ends (a connection, a call with a step to come) is ended for the
    // ones behind it.
    std::size_t left = 0, given = 0;
    {
        std::lock_guard<std::mutex> lock(mu_);
        wake_armed_.store(false, std::memory_order_release);
        left = completions_.size();
    }
    for (; left > 0; --left) {
        AsyncJobSpec::ReplyFn fn, dropped;
        std::string payload;
        {
            std::lock_guard<std::mutex> lock(mu_);
            if (completions_.empty()) break;
            PendingCompletion item = std::move(completions_.front());
            completions_.pop_front();
            auto& rec = item.rec;
            if (!shutting_down_ && is_connection_active_locked(rec->conn) && rec->replies_delivered == 0 && rec->on_reply) {
                rec->replies_delivered = 1;
                fn = std::move(rec->on_reply);
                payload = std::move(item.payload);
            } else {
                dropped = std::move(rec->on_reply);
            }
            rec->on_reply = {};
            rec->drop_endings();
            if (!rec->worker_active) {
                retired_order_.push_back(rec->job_id);
            }
            prune_retired_jobs_locked();
        }
        if (!fn) continue;
        ++given;
        try {
            fn(std::move(payload));
        } catch (...) {
        }
    }
    return given;
}

std::size_t AsyncJobCoordinator::running_job_count() const {
    std::lock_guard<std::mutex> lock(mu_);
    return running_count_locked();
}

std::size_t AsyncJobCoordinator::queued_job_count() const {
    std::lock_guard<std::mutex> lock(mu_);
    return queued_count_locked();
}

std::vector<std::uint64_t> AsyncJobCoordinator::queued_job_ids() const {
    std::lock_guard<std::mutex> lock(mu_);
    std::vector<std::uint64_t> out;
    out.reserve(queued_count_locked());
    for (auto& [room_name, room] : rooms_) {
        for (const auto& item : room.queue) out.push_back(item.rec->job_id);
    }
    return out;
}

std::size_t AsyncJobCoordinator::worker_thread_count() const {
    std::lock_guard<std::mutex> lock(mu_);
    return workers_.size();
}

std::size_t AsyncJobCoordinator::active_worker_count() const {
    std::lock_guard<std::mutex> lock(mu_);
    std::size_t n = 0;
    for (const auto& [jid, rec] : jobs_) {
        (void)jid;
        if (rec->worker_active) ++n;
    }
    return n;
}

bool AsyncJobCoordinator::has_active_work() const {
    std::lock_guard<std::mutex> lock(mu_);
    if (!completions_.empty()) return true;
    for (const auto& [jid, rec] : jobs_) {
        (void)jid;
        if (is_live(rec->state) || rec->worker_active) return true;
    }
    return false;
}

bool AsyncJobCoordinator::has_pending_completions() const {
    std::lock_guard<std::mutex> lock(mu_);
    return !completions_.empty();
}

std::size_t AsyncJobCoordinator::pending_completion_count() const {
    std::lock_guard<std::mutex> lock(mu_);
    return completions_.size();
}

std::size_t AsyncJobCoordinator::tracked_job_count_for_test() const {
    std::lock_guard<std::mutex> lock(mu_);
    return jobs_.size();
}

std::string AsyncJobCoordinator::format_drain_refusal(std::uint64_t now_ms) const {
    std::lock_guard<std::mutex> lock(mu_);
    std::string out;
    bool first = true;
    for (const auto& [jid, rec] : jobs_) {
        (void)jid;
        if (rec->passes_drain) continue;
        if (!is_live(rec->state) && !rec->worker_active) continue;
        if (first) {
            out = "async jobs in flight: ";
            first = false;
        } else {
            out += ", ";
        }
        const std::uint64_t elapsed_s = (now_ms >= rec->started_at_ms) ? ((now_ms - rec->started_at_ms) / 1000ULL) : 0ULL;
        out += rec->ai_name + " " + rec->tool_name + " " + std::to_string(elapsed_s) + "s";
        if (rec->state == AsyncJobState::queued) {
            out += " (queued)";
        } else if (rec->state != AsyncJobState::running && rec->worker_active) {
            out += " (stopping)";
        }
    }
    std::size_t pending = 0;
    for (const auto& item : completions_) {
        if (item.rec && item.rec->passes_drain) continue;
        ++pending;
    }
    if (pending != 0) {
        if (!out.empty()) out += "; ";
        out += "async completions pending flush: " + std::to_string(pending);
    }
    return out;
}

std::vector<AsyncJobSnapshot> AsyncJobCoordinator::snapshot_jobs() const {
    std::lock_guard<std::mutex> lock(mu_);
    std::vector<AsyncJobSnapshot> out;
    out.reserve(jobs_.size());
    for (const auto& [jid, rec] : jobs_) {
        (void)jid;
        out.push_back(AsyncJobSnapshot{
            rec->job_id, rec->ai_name, rec->session_id, rec->conn, rec->tool_name,
            rec->started_at_ms, rec->deadline_ms, rec->state,
            rec->group_alive, rec->worker_active, rec->waiting, rec->replies_delivered});
    }
    return out;
}

std::optional<AsyncJobSnapshot> AsyncJobCoordinator::snapshot_job(std::uint64_t job_id) const {
    std::lock_guard<std::mutex> lock(mu_);
    const auto it = jobs_.find(job_id);
    if (it == jobs_.end()) return std::nullopt;
    const auto& rec = it->second;
    return AsyncJobSnapshot{
        rec->job_id, rec->ai_name, rec->session_id, rec->conn, rec->tool_name,
        rec->started_at_ms, rec->deadline_ms, rec->state,
        rec->group_alive, rec->worker_active, rec->waiting, rec->replies_delivered};
}

void AsyncJobCoordinator::set_max_workers_for_test(std::size_t workers) {
    std::lock_guard<std::mutex> lock(mu_);
    max_workers_ = workers;
    for (auto& [room_name, room] : rooms_) start_queued_locked(room, /*caller_takes_one=*/false);
}

void AsyncJobCoordinator::set_descriptor_slots(std::size_t slots) {
    std::lock_guard<std::mutex> lock(mu_);
    if (descriptor_slots_.running() != 0 || descriptor_slots_.waiting() != 0) return;
    descriptor_slots_ = DescriptorSlots(slots);
}

void AsyncJobCoordinator::set_thread_spawn_fault_for_test(bool fail) {
    std::lock_guard<std::mutex> lock(mu_);
    force_thread_spawn_fault_ = fail;
}

void AsyncJobCoordinator::shutdown(bool join) {
    std::vector<AsyncJobSpec::CancelFn> cancels;
    std::vector<std::thread> to_join;
    std::vector<WorkItem> dropped;
    {
        std::lock_guard<std::mutex> lock(mu_);
        // Even a server that never started a worker owns its wakeup handles until the joining call.
        if (join_started_ || (shutting_down_ && !join)) return;
        join_started_ = join;
        shutting_down_ = true;
        active_connections_.clear();
        // Started jobs no thread has taken, and queued ones, never run.
        for (auto& wi : ready_) {
            if (wi.rec && wi.rec->worker_active) {
                wi.rec->worker_active = false;
                Room& room = room_of(wi.rec->room);
                if (room.busy_workers > 0) --room.busy_workers;
            }
            dropped.push_back(std::move(wi));
        }
        ready_.clear();
        for (auto& [room_name, room] : rooms_) {
            for (auto& wi : room.queue) dropped.push_back(std::move(wi));
            room.queue.clear();
        }
        for (auto& [jid, wi] : waiting_work_) {
            (void)jid;
            wi.rec->waiting = false;
            dropped.push_back(std::move(wi));
        }
        waiting_work_.clear();
        descriptor_slots_ = DescriptorSlots(descriptor_slots_.slots());
        few_slots_ = DescriptorSlots(few_slots_.slots());
        for (auto& [jid, rec] : jobs_) {
            (void)jid;
            if (is_live(rec->state)) {
                rec->state = AsyncJobState::engine_closed;
                rec->cancel_requested.store(true, std::memory_order_release);
                rec->group_alive = false;
                if (rec->on_cancel) {
                    cancels.push_back(std::move(rec->on_cancel));
                    rec->on_cancel = {};
                }
            }
            rec->on_reply = {};
            rec->drop_endings();
        }
        completions_.clear();
        if (join) to_join.swap(workers_);
        worker_cv_.notify_all();
    }
    for (auto& fn : cancels) {
        try { fn(); } catch (...) {}
    }
    dropped.clear();
    if (!join) return;
    for (auto& worker : to_join) {
        if (worker.joinable()) worker.join();
    }
    {
        std::scoped_lock wlock(wake_read_mu_, wake_write_mu_);
        wake_write_.reset();
        wake_read_.reset();
    }
    {
        std::lock_guard<std::mutex> lock(mu_);
        // Release any remaining callback closures after all worker threads have joined.
        for (auto& [room_name, room] : rooms_) room.busy_workers = 0;
        for (auto& [jid, rec] : jobs_) {
            (void)jid;
            rec->worker_active = false;
            rec->on_reply = {};
            rec->on_cancel = {};
            rec->drop_endings();
        }
    }
}

}  // namespace nexus::app::engine
