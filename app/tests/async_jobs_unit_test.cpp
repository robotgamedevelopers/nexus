// Portable C++17 unit tests for AsyncJobCoordinator (zero real time, threads, or sockets).
// Compiled and run on Linux (GCC/Clang), macOS, and Windows (MSVC/ClangCL).
#include "app/engine/async_jobs.h"
#include "tests/check.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace engine = nexus::app::engine;

namespace {

void test_state_machine_and_worker_active_and_drain_refusal() {
    engine::AsyncJobCoordinator coord(/*manual_executor=*/true);
    const auto conn = coord.open_connection(1);
    CHECK(conn.connection_id == 1 && conn.generation == 1);

    std::vector<std::string> replies;
    int cancels = 0;

    engine::AsyncJobSpec spec;
    spec.ai_name = "emma";
    spec.session_id = "s1";
    spec.conn = conn;
    spec.tool_name = "project_shell";
    spec.started_at_ms = 1000;
    spec.deadline_ms = 11000;
    spec.work = [](const std::atomic<bool>&) { return std::string("shell-done"); };
    spec.on_cancel = [&cancels]() { ++cancels; };
    spec.on_reply = [&replies](std::string p) { replies.push_back(std::move(p)); };
    // Verify make_*_reply executes OUTSIDE mu_ by calling coord.snapshot_job() inside it!
    std::uint64_t j1 = 0;
    spec.make_timeout_reply = [&coord, &j1]() {
        const auto snap = coord.snapshot_job(j1);
        return snap ? std::string("timeout-outside-mu") : std::string("missing");
    };

    CHECK(coord.submit(std::move(spec), &j1).ok());
    CHECK(j1 == 1);
    CHECK(coord.running_job_count() == 1);
    CHECK(coord.active_worker_count() == 1);
    CHECK(coord.format_drain_refusal(6000) == "async jobs in flight: emma project_shell 5s");

    // 1. Deadline expires while worker is still active -> state is timed_out, worker_active stays true!
    CHECK(coord.check_deadlines(11000) == 1);
    CHECK(cancels == 1);
    CHECK(coord.running_job_count() == 0);
    CHECK(coord.active_worker_count() == 1);
    // Both stopping worker AND pending completion are reported in drain refusal!
    CHECK(coord.format_drain_refusal(11000) ==
          "async jobs in flight: emma project_shell 10s (stopping); async completions pending flush: 1");

    CHECK(coord.drain_completions() == 1);
    CHECK(replies.size() == 1 && replies[0] == "timeout-outside-mu");

    // Even after timeout reply delivered, drain STILL refuses while worker_active is true!
    CHECK(coord.format_drain_refusal(12000) ==
          "async jobs in flight: emma project_shell 11s (stopping)");

    // Late worker unwind finishes -> 0 duplicate replies, worker_active clears, drain allowed!
    CHECK(coord.finish_manual_worker(j1));
    CHECK(coord.active_worker_count() == 0);
    CHECK(coord.drain_completions() == 0);
    CHECK(replies.size() == 1);
    CHECK(coord.format_drain_refusal(12000).empty());

    // 2. Normal finish -> while completion is queued before drain_completions(), drain refuses!
    engine::AsyncJobSpec s2;
    s2.ai_name = "rowan";
    s2.conn = conn;
    s2.tool_name = "nexus_fleet";
    s2.started_at_ms = 20000;
    s2.work = [](const std::atomic<bool>&) { return std::string("fleet-ok"); };
    s2.on_reply = [&replies](std::string p) { replies.push_back(std::move(p)); };
    std::uint64_t j2 = 0;
    CHECK(coord.submit(std::move(s2), &j2).ok());
    CHECK(coord.run_next_manual_work());
    CHECK(coord.running_job_count() == 0);
    CHECK(coord.active_worker_count() == 0);
    CHECK(coord.format_drain_refusal(21000) == "async completions pending flush: 1");
    CHECK(coord.drain_completions() == 1);
    CHECK(replies.size() == 2 && replies[1] == "fleet-ok");
    CHECK(coord.format_drain_refusal(21000).empty());
}

void test_throwing_worker_and_throwing_reply_and_abort_silent() {
    engine::AsyncJobCoordinator coord(/*manual_executor=*/true);
    const auto conn = coord.open_connection(5);

    int cleanup_calls = 0;
    std::vector<std::string> got;

    // 1. Worker throws std::runtime_error -> state failed (never cancelled!), make_error_reply runs outside mu_!
    std::uint64_t j_err = 0;
    engine::AsyncJobSpec s_err;
    s_err.ai_name = "emma";
    s_err.conn = conn;
    s_err.tool_name = "nexus_ssh";
    s_err.work = [](const std::atomic<bool>&) -> std::string {
        throw std::runtime_error("remote disk full");
    };
    s_err.on_cancel = [&cleanup_calls]() { ++cleanup_calls; };
    s_err.make_cancel_reply = []() { return std::string("WRONG_CANCELLED_PATH"); };
    s_err.make_error_reply = [&coord, &j_err](const std::string& msg) {
        const auto snap = coord.snapshot_job(j_err);
        const std::string state = snap ? engine::async_job_state_name(snap->state) : "none";
        return "ERROR[" + state + "]: " + msg;
    };
    s_err.on_reply = [&got](std::string p) {
        got.push_back(std::move(p));
        // Throw inside the first reply callback to prove drain_completions() still delivers sibling replies!
        throw std::runtime_error("reply callback threw");
    };
    CHECK(coord.submit(std::move(s_err), &j_err).ok());

    // Sibling normal job in same batch:
    engine::AsyncJobSpec s_ok;
    s_ok.ai_name = "emma";
    s_ok.conn = conn;
    s_ok.tool_name = "nexus_health";
    s_ok.work = [](const std::atomic<bool>&) { return std::string("sibling-ok"); };
    s_ok.on_reply = [&got](std::string p) { got.push_back(std::move(p)); };
    CHECK(coord.submit(std::move(s_ok)).ok());

    CHECK(coord.run_next_manual_work());
    CHECK(coord.run_next_manual_work());
    CHECK(cleanup_calls == 1);
    const auto err_snap = coord.snapshot_job(j_err);
    CHECK(err_snap.has_value() && err_snap->state == engine::AsyncJobState::failed);
    CHECK(!err_snap->worker_active && !err_snap->group_alive);

    CHECK(coord.drain_completions() == 2);
    CHECK(got.size() == 2);
    CHECK(got[0] == "ERROR[failed]: remote disk full");
    CHECK(got[0].find("CANCELLED") == std::string::npos);
    CHECK(got[1] == "sibling-ok");

    // 2. abort_without_reply: retires silently with 0 on_cancel calls and 0 queued completions!
    int silent_cancels = 0;
    int silent_replies = 0;
    engine::AsyncJobSpec s_abort;
    s_abort.ai_name = "emma";
    s_abort.conn = conn;
    s_abort.tool_name = "nexus_child_batch";
    s_abort.on_cancel = [&silent_cancels]() { ++silent_cancels; };
    s_abort.on_reply = [&silent_replies](std::string) { ++silent_replies; };
    s_abort.make_cancel_reply = []() { return std::string("should-not-run"); };
    std::uint64_t j_abort = 0;
    CHECK(coord.submit(std::move(s_abort), &j_abort).ok());
    CHECK(coord.abort_without_reply(j_abort));
    CHECK(silent_cancels == 0);
    CHECK(!coord.has_pending_completions());
    CHECK(coord.drain_completions() == 0);
    CHECK(silent_replies == 0);

    // 3. abort_without_reply MUST refuse a worker-backed job (work != nullptr), and direct cancel_job
    //    transitions running -> cancelled, runs on_cancel once, queues 1 cancel reply, and keeps
    //    worker_active true until finish_manual_worker completes unwinding!
    int cancel_calls = 0;
    std::vector<std::string> cancel_replies;
    engine::AsyncJobSpec s_cancel;
    s_cancel.ai_name = "emma";
    s_cancel.conn = conn;
    s_cancel.tool_name = "project_shell";
    s_cancel.started_at_ms = 1000;
    s_cancel.deadline_ms = 60000;
    s_cancel.work = [](const std::atomic<bool>&) { return std::string("late-work"); };
    s_cancel.on_cancel = [&cancel_calls]() { ++cancel_calls; };
    s_cancel.on_reply = [&cancel_replies](std::string r) { cancel_replies.push_back(std::move(r)); };
    s_cancel.make_cancel_reply = []() { return std::string("CANCELLED: explicit cancel_job"); };
    std::uint64_t j_cancel = 0;
    CHECK(coord.submit(std::move(s_cancel), &j_cancel).ok());
    CHECK(!coord.abort_without_reply(j_cancel));  // refused because worker_active == true!
    CHECK(coord.cancel_job(j_cancel));
    CHECK(!coord.cancel_job(j_cancel));  // idempotent: second cancel returns false!
    CHECK(cancel_calls == 1);
    const auto snap_c = coord.snapshot_job(j_cancel);
    CHECK(snap_c.has_value());
    CHECK(snap_c->state == engine::AsyncJobState::cancelled);
    CHECK(!snap_c->group_alive);
    CHECK(snap_c->worker_active);
    CHECK(coord.format_drain_refusal(5000) ==
          "async jobs in flight: emma project_shell 4s (stopping); async completions pending flush: 1");
    CHECK(coord.drain_completions() == 1);
    CHECK(cancel_replies.size() == 1 && cancel_replies[0] == "CANCELLED: explicit cancel_job");
    CHECK(coord.format_drain_refusal(5000) == "async jobs in flight: emma project_shell 4s (stopping)");
    CHECK(coord.finish_manual_worker(j_cancel));
    CHECK(coord.format_drain_refusal(5000).empty());
    CHECK(coord.drain_completions() == 0);
}

void test_pruning_dropped_completions_and_limits_and_stop() {
    engine::AsyncJobCoordinator coord(/*manual_executor=*/true);

    // 1. Over 4,300 completions dropped by connection close / rotate MUST be retired and pruned!
    for (int i = 0; i < 4300; ++i) {
        const auto tag = coord.open_connection(99);
        engine::AsyncJobSpec s;
        s.ai_name = "emma";
        s.conn = tag;
        s.tool_name = "fast";
        s.on_reply = [](std::string) {};
        std::uint64_t jid = 0;
        CHECK(coord.submit(std::move(s), &jid).ok());
        CHECK(coord.complete(jid, "done"));
        if ((i & 1) == 0) {
            coord.on_connection_closed(99);
        }
    }
    coord.on_connection_closed(99);
    CHECK(coord.tracked_job_count_for_test() <= 4100);

    // 2. No count of jobs refuses one (row 3.9): with the workers bounded at 2, 2,048 workerless waits and a third,
    //    fourth job with work are all accepted; the jobs with work past the 2 busy workers are queued, not refused.
    const auto c1 = coord.open_connection(1);
    coord.set_max_workers_for_test(2);
    for (int i = 0; i < 2048; ++i) {
        engine::AsyncJobSpec s;
        s.ai_name = "emma";
        s.conn = c1;
        s.tool_name = "t";
        CHECK_OK(coord.submit(std::move(s)));
    }
    CHECK(coord.running_job_count() == 2048);
    CHECK(coord.queued_job_count() == 0);
    for (int i = 0; i < 4; ++i) {
        engine::AsyncJobSpec s;
        s.ai_name = "emma";
        s.conn = c1;
        s.tool_name = "w";
        s.work = [](const std::atomic<bool>&) { return std::string("w"); };
        CHECK_OK(coord.submit(std::move(s)));
    }
    CHECK(coord.running_job_count() == 2050);
    CHECK(coord.queued_job_count() == 2);
    CHECK(coord.active_worker_count() == 2);
    coord.on_connection_closed(1);
    CHECK(coord.running_job_count() == 0);
    CHECK(coord.queued_job_count() == 0);

    // Non-manual coordinator reports the thread-spawn fault message.
    engine::AsyncJobCoordinator live_coord(/*manual_executor=*/false);
    const auto lc = live_coord.open_connection(1);
    live_coord.set_thread_spawn_fault_for_test(true);
    engine::AsyncJobSpec fault_spec;
    fault_spec.ai_name = "emma";
    fault_spec.conn = lc;
    fault_spec.tool_name = "t";
    fault_spec.work = [](const std::atomic<bool>&) { return std::string("x"); };
    const auto st_fault = live_coord.submit(std::move(fault_spec));
    CHECK(!st_fault.ok() && st_fault.code == nexus::core::platform::Code::os);
    live_coord.shutdown();
}

// One AI asks for many searches at once: kFewAtOnce run, the rest wait, none is refused; another AI's one goes next, not
// after them all; and ordinary jobs and descriptors' are not held up by any of it.
void test_few_at_once_and_in_turns() {
    engine::AsyncJobCoordinator coord(/*manual_executor=*/true);
    const auto conn = coord.open_connection(1);
    const auto other = coord.open_connection(2);
    const auto submit = [&](const char* ai, engine::AsyncConnectionTag on, bool few, bool holds) {
        engine::AsyncJobSpec spec;
        spec.ai_name = ai;
        spec.conn = on;
        spec.tool_name = "nexus_source";
        spec.few_at_once = few;
        spec.holds_descriptor = holds;
        spec.work = [](const std::atomic<bool>&) { return std::string("found"); };
        spec.on_reply = [](std::string) {};
        std::uint64_t id = 0;
        CHECK(coord.submit(std::move(spec), &id).ok());
        return id;
    };
    const auto waiting = [&](std::uint64_t id) {
        const auto s = coord.snapshot_job(id);
        return s.has_value() && s->waiting;
    };
    std::vector<std::uint64_t> many;
    for (std::size_t i = 0; i < 3000; ++i) many.push_back(submit("emma", conn, true, false));
    CHECK(coord.active_worker_count() == engine::kFewAtOnce);
    CHECK(!waiting(many[engine::kFewAtOnce - 1]) && waiting(many[engine::kFewAtOnce]));
    const auto theirs = submit("ada", other, true, false);
    CHECK(waiting(theirs));
    CHECK(!waiting(submit("ada", other, false, false)) && !waiting(submit("ada", other, false, true)));
    CHECK(coord.active_worker_count() == engine::kFewAtOnce + 2);
    CHECK(coord.finish_manual_worker(many[0]));
    CHECK(!waiting(theirs) && waiting(many[engine::kFewAtOnce]));
    // The many go with their connection; once the workers that ran are done, every slot is free again: exactly
    // kFewAtOnce of a new AI's run, though others were cancelled or their AI stopped while they waited.
    coord.on_connection_closed(conn.connection_id);
    CHECK(!waiting(many.back()));
    CHECK(coord.finish_manual_worker(theirs));
    for (std::size_t i = 1; i <= engine::kFewAtOnce; ++i) (void)coord.finish_manual_worker(many[i]);
    std::vector<std::uint64_t> held;
    for (std::size_t i = 0; i < engine::kFewAtOnce; ++i) held.push_back(submit("ivy", other, true, false));
    for (const std::uint64_t id : held) CHECK(!waiting(id));
    const auto cancelled = submit("ivy", other, true, false);
    const auto stopped = submit("zed", other, true, false);
    const auto last = submit("ada", other, true, false);
    CHECK(waiting(cancelled) && waiting(stopped) && waiting(last));
    CHECK(coord.cancel_job(cancelled));
    coord.on_ai_stopped("zed");
    CHECK(!waiting(cancelled) && !waiting(stopped) && waiting(last));
    CHECK(coord.finish_manual_worker(held[0]));
    CHECK(!waiting(last));
    coord.shutdown();
}

// Jobs that wait for a descriptor slot. The time spent waiting never cuts the work short (a mail call stopped in the
// middle of its send would be told as refused, and sent twice); it has no deadline while it waits; and each way out of the
// wait but its turn (cancel, connection, AI stop, shutdown) leaves the slots right.
void test_waiting_for_a_descriptor_slot() {
    engine::AsyncJobCoordinator coord(/*manual_executor=*/true);
    coord.set_descriptor_slots(1);
    const auto conn = coord.open_connection(1);
    const auto other = coord.open_connection(2);
    std::vector<std::string> replies;
    int ran = 0;
    const auto submit = [&](const char* ai, engine::AsyncConnectionTag on, std::uint64_t now) {
        engine::AsyncJobSpec spec;
        spec.ai_name = ai;
        spec.conn = on;
        spec.tool_name = "nexus_mail";
        spec.started_at_ms = now;
        spec.deadline_ms = now + 32000;
        spec.holds_descriptor = true;
        spec.work = [&ran](const std::atomic<bool>&) {
            ++ran;
            return std::string("sent");
        };
        spec.on_reply = [&replies](std::string p) { replies.push_back(std::move(p)); };
        spec.make_timeout_reply = [] { return std::string("deadline"); };
        spec.make_cancel_reply = [] { return std::string("cancelled"); };
        std::uint64_t id = 0;
        CHECK(coord.submit(std::move(spec), &id).ok());
        return id;
    };
    const auto waiting = [&](std::uint64_t id) {
        const auto s = coord.snapshot_job(id);
        return s.has_value() && s->waiting;
    };

    // It waits 29 of its 32 seconds, then starts: at 33 it is well inside its own time, at 61 no longer.
    const auto a = submit("emma", conn, 1000);
    const auto b = submit("ada", other, 1000);
    CHECK(!waiting(a) && waiting(b));
    CHECK(coord.finish_manual_worker(a));
    CHECK(!waiting(b));
    CHECK(coord.check_deadlines(30000) == 0);
    CHECK(coord.check_deadlines(34000) == 0);
    CHECK(coord.check_deadlines(61999) == 0);
    CHECK(coord.check_deadlines(62000) == 1);
    (void)coord.drain_completions();
    CHECK(!replies.empty() && replies.back() == "deadline");
    CHECK(coord.finish_manual_worker(b));

    // Its whole deadline passes while it waits: it is not ended for that. Cancelled in the wait, it never runs.
    replies.clear();
    const auto c = submit("emma", conn, 100000);
    const auto d = submit("ada", other, 90000);
    CHECK(waiting(d));
    CHECK(coord.check_deadlines(122000) == 0);
    CHECK(waiting(d));
    CHECK(coord.cancel_job(d));
    (void)coord.drain_completions();
    CHECK(replies.size() == 1 && replies[0] == "cancelled");
    // Its connection closes, or its AI is stopped, while it waits.
    const auto e = submit("ada", other, 122000);
    const auto f = submit("ivy", conn, 122000);
    const auto g = submit("emma", conn, 122000);
    CHECK(waiting(e) && waiting(f) && waiting(g));
    coord.on_connection_closed(other.connection_id);
    coord.on_ai_stopped("ivy");
    CHECK(!waiting(e) && !waiting(f) && waiting(g));
    ran = 0;
    CHECK(coord.finish_manual_worker(c));
    CHECK(!waiting(g));
    CHECK(coord.finish_manual_worker(g));
    CHECK(coord.active_worker_count() == 0);
    CHECK(ran == 2);  // c and g; never the three that left the wait
    const auto h = submit("ada", conn, 130000);
    CHECK(!waiting(h));  // the slot came back
    const auto i = submit("ada", conn, 130000);
    CHECK(waiting(i));
    // A slot is held by a job queued for a worker too, and comes back when that job ends unstarted.
    CHECK(coord.finish_manual_worker(h));
    coord.set_max_workers_for_test(1);
    CHECK(coord.finish_manual_worker(i));
    engine::AsyncJobSpec plain;
    plain.ai_name = "ivy2";
    plain.conn = conn;
    plain.tool_name = "project_shell";
    plain.work = [](const std::atomic<bool>&) { return std::string("ok"); };
    std::uint64_t p = 0;
    CHECK(coord.submit(std::move(plain), &p).ok());
    const auto k = submit("ada", conn, 140000);  // has the slot, waits for the one worker
    const auto l = submit("emma", conn, 140000);
    CHECK(!waiting(k) && waiting(l));
    CHECK(coord.cancel_job(k));
    CHECK(!waiting(l));
    CHECK(coord.queued_job_count() == 1);
    CHECK(coord.finish_manual_worker(p));
    CHECK(coord.finish_manual_worker(l));
    const auto m = submit("ada", conn, 150000);
    const auto n = submit("ada", conn, 150000);
    CHECK(!waiting(m) && waiting(n));
    coord.shutdown();
    CHECK(coord.active_worker_count() == 0);
}

// Submits `n` jobs with work on one connection (manual executor, default 1,024 workers) and runs them all: every one
// completes with exactly one reply, at most 1,024 run at once, and the queued ones start in submission order.
void check_all_complete(std::size_t n) {
    engine::AsyncJobCoordinator coord(/*manual_executor=*/true);
    const auto conn = coord.open_connection(1);
    std::vector<std::size_t> ran;
    std::vector<int> replies(n, 0);
    for (std::size_t i = 0; i < n; ++i) {
        engine::AsyncJobSpec s;
        s.ai_name = i % 2 == 0 ? "emma" : "rowan";
        s.conn = conn;
        s.tool_name = "project_shell";
        s.work = [&ran, i](const std::atomic<bool>&) {
            ran.push_back(i);
            return std::to_string(i);
        };
        s.on_reply = [&replies, i](std::string p) {
            if (p == std::to_string(i)) ++replies[i];
        };
        std::uint64_t jid = 0;
        CHECK_OK(coord.submit(std::move(s), &jid));
        CHECK(jid == i + 1);
    }
    const std::size_t running = n < engine::kMaxAsyncWorkers ? n : engine::kMaxAsyncWorkers;
    CHECK(coord.running_job_count() == running);
    CHECK(coord.active_worker_count() == running);
    CHECK(coord.queued_job_count() == n - running);
    const auto ids = coord.queued_job_ids();
    CHECK(ids.size() == n - running);
    CHECK(ids.empty() || (ids.front() == running + 1 && ids.back() == n));
    if (n > running) {
        const auto first_queued = coord.snapshot_job(running + 1);
        CHECK(first_queued.has_value() && first_queued->state == engine::AsyncJobState::queued);
        CHECK(first_queued.has_value() && !first_queued->worker_active && !first_queued->group_alive);
        CHECK(!coord.finish_manual_worker(running + 1));  // a queued job has no worker to finish
    }
    std::size_t steps = 0;
    std::size_t delivered = 0;
    while (coord.run_next_manual_work()) {
        ++steps;
        if (steps % 64 == 0) {
            CHECK(coord.active_worker_count() <= engine::kMaxAsyncWorkers);
            delivered += coord.drain_completions();
        }
        if (steps > n) break;
    }
    delivered += coord.drain_completions();
    CHECK(steps == n);
    CHECK(delivered == n);
    CHECK(ran.size() == n);
    bool in_order = ran.size() == n;
    for (std::size_t i = 0; in_order && i < n; ++i) in_order = ran[i] == i;
    CHECK(in_order);
    bool once_each = true;
    for (std::size_t i = 0; i < n; ++i) once_each = once_each && replies[i] == 1;
    CHECK(once_each);
    CHECK(coord.running_job_count() == 0);
    CHECK(coord.queued_job_count() == 0);
    CHECK(coord.active_worker_count() == 0);
    CHECK(coord.format_drain_refusal(0).empty());
}

void test_1025_and_2048_jobs_all_complete() {
    check_all_complete(1025);
    check_all_complete(2048);
}

// One worker; jobs queue behind it. A queued job is cancelled, stopped, closed or shut down exactly as a running one:
// one reply (or none when its connection is gone), its work never runs, and it leaves the queue so the rest keep
// their order. Its deadline counts from its start.
void test_queued_cancel_stop_close_and_deadline_from_start() {
    engine::AsyncJobCoordinator coord(/*manual_executor=*/true);
    coord.set_max_workers_for_test(1);
    const auto c1 = coord.open_connection(1);
    const auto c2 = coord.open_connection(2);

    struct Seen {
        int ran = 0;
        int cancels = 0;
        std::vector<std::string> replies;
    };
    std::vector<Seen> seen(8);
    auto submit = [&](std::size_t k, const char* ai, engine::AsyncConnectionTag conn, std::uint64_t started,
                      std::uint64_t deadline) {
        engine::AsyncJobSpec s;
        s.ai_name = ai;
        s.conn = conn;
        s.tool_name = "project_shell";
        s.started_at_ms = started;
        s.deadline_ms = deadline;
        s.work = [&seen, k](const std::atomic<bool>&) {
            ++seen[k].ran;
            return std::string("done");
        };
        s.on_cancel = [&seen, k]() { ++seen[k].cancels; };
        s.on_reply = [&seen, k](std::string p) { seen[k].replies.push_back(std::move(p)); };
        s.make_cancel_reply = []() { return std::string("cancel"); };
        s.make_stop_reply = []() { return std::string("stop"); };
        s.make_timeout_reply = []() { return std::string("timeout"); };
        std::uint64_t jid = 0;
        CHECK_OK(coord.submit(std::move(s), &jid));
        CHECK(jid == k);
        return jid;
    };

    const auto a = submit(1, "emma", c1, 1000, 0);         // runs
    const auto b = submit(2, "emma", c1, 1000, 0);         // queued: cancelled
    const auto c = submit(3, "emma", c1, 1000, 6000);      // queued: 5 s from its start
    const auto d = submit(4, "emma", c2, 1000, 0);         // queued: its connection closes
    const auto e = submit(5, "rowan", c1, 1000, 0);        // queued: its AI is stopped
    CHECK(coord.queued_job_ids() == (std::vector<std::uint64_t>{b, c, d, e}));
    CHECK(coord.format_drain_refusal(3000) ==
          "async jobs in flight: emma project_shell 2s, emma project_shell 2s (queued), "
          "emma project_shell 2s (queued), emma project_shell 2s (queued), rowan project_shell 2s (queued)");

    // A queued job's deadline does not run while it waits.
    const auto c_queued = coord.snapshot_job(c);
    CHECK(c_queued.has_value() && c_queued->deadline_ms == 0);
    CHECK(coord.check_deadlines(100000) == 0);
    CHECK(coord.snapshot_job(c)->state == engine::AsyncJobState::queued);

    // Cancel while queued: one cancel reply, on_cancel once, out of the queue, never runs.
    CHECK(coord.cancel_job(b));
    CHECK(!coord.cancel_job(b));
    CHECK(coord.snapshot_job(b)->state == engine::AsyncJobState::cancelled);
    CHECK(coord.queued_job_ids() == (std::vector<std::uint64_t>{c, d, e}));
    CHECK(coord.drain_completions() == 1);
    CHECK(seen[2].replies == std::vector<std::string>{"cancel"});
    CHECK(seen[2].cancels == 1);

    // Connection close while queued: no reply, out of the queue.
    coord.on_connection_closed(2);
    CHECK(coord.snapshot_job(d)->state == engine::AsyncJobState::conn_closed);
    CHECK(coord.queued_job_ids() == (std::vector<std::uint64_t>{c, e}));
    CHECK(coord.drain_completions() == 0);

    // AI stopped while queued: one stop reply, out of the queue; the other AI's queued job keeps its place.
    coord.on_ai_stopped("rowan");
    CHECK(coord.snapshot_job(e)->state == engine::AsyncJobState::ai_stopped);
    CHECK(coord.queued_job_ids() == (std::vector<std::uint64_t>{c}));
    CHECK(coord.drain_completions() == 1);
    CHECK(seen[5].replies == std::vector<std::string>{"stop"});
    coord.on_ai_resumed("rowan");

    // The running job finishes: its worker takes the oldest queued job still waiting (c).
    CHECK(coord.finish_manual_worker(a));
    const auto c_started = coord.snapshot_job(c);
    CHECK(c_started.has_value() && c_started->state == engine::AsyncJobState::running);
    CHECK(c_started.has_value() && c_started->worker_active && c_started->group_alive);
    CHECK(coord.queued_job_count() == 0);
    CHECK(coord.drain_completions() == 1);
    CHECK(seen[1].replies == std::vector<std::string>{"done"});

    // Its deadline counts from its start: stamped at the first check after it started (200 s), so 5 s later.
    CHECK(coord.check_deadlines(200000) == 0);
    CHECK(coord.snapshot_job(c)->started_at_ms == 200000);
    CHECK(coord.snapshot_job(c)->deadline_ms == 205000);
    CHECK(coord.check_deadlines(204999) == 0);
    CHECK(coord.check_deadlines(205000) == 1);
    CHECK(coord.drain_completions() == 1);
    CHECK(seen[3].replies == std::vector<std::string>{"timeout"});
    CHECK(coord.finish_manual_worker(c));  // its worker unwinds; the late result is no second reply
    CHECK(coord.drain_completions() == 0);

    // Engine shutdown with a job queued: it ends with no reply and never runs.
    const auto f = submit(6, "emma", c1, 300000, 0);  // runs
    const auto g = submit(7, "emma", c1, 300000, 0);  // queued
    CHECK(coord.snapshot_job(f)->state == engine::AsyncJobState::running);
    CHECK(coord.snapshot_job(g)->state == engine::AsyncJobState::queued);
    coord.shutdown();
    CHECK(coord.snapshot_job(g)->state == engine::AsyncJobState::engine_closed);
    CHECK(coord.drain_completions() == 0);

    // Each job: at most one reply; no queued job that ended ever ran.
    for (const auto& one : seen) CHECK(one.replies.size() <= 1);
    CHECK(seen[2].ran == 0 && seen[3].ran == 0 && seen[4].ran == 0 && seen[5].ran == 0 && seen[7].ran == 0);
    CHECK(seen[1].ran == 1);
}

// Two workers, five jobs: whichever worker frees first takes the oldest queued job.
void test_queued_jobs_start_in_submission_order() {
    engine::AsyncJobCoordinator coord(/*manual_executor=*/true);
    coord.set_max_workers_for_test(2);
    const auto conn = coord.open_connection(1);
    for (int i = 0; i < 5; ++i) {
        engine::AsyncJobSpec s;
        s.ai_name = "emma";
        s.conn = conn;
        s.tool_name = "t";
        s.work = [](const std::atomic<bool>&) { return std::string("x"); };
        s.on_reply = [](std::string) {};
        CHECK_OK(coord.submit(std::move(s)));
    }
    CHECK(coord.queued_job_ids() == (std::vector<std::uint64_t>{3, 4, 5}));
    CHECK(coord.finish_manual_worker(2));
    CHECK(coord.snapshot_job(3)->state == engine::AsyncJobState::running);
    CHECK(coord.queued_job_ids() == (std::vector<std::uint64_t>{4, 5}));
    CHECK(coord.cancel_job(4));
    CHECK(coord.queued_job_ids() == (std::vector<std::uint64_t>{5}));
    CHECK(coord.finish_manual_worker(3));
    CHECK(coord.snapshot_job(5)->state == engine::AsyncJobState::running);
    CHECK(coord.snapshot_job(1)->state == engine::AsyncJobState::running);
    CHECK(coord.active_worker_count() == 2);
    CHECK(coord.finish_manual_worker(1));
    CHECK(coord.finish_manual_worker(5));
    CHECK(coord.active_worker_count() == 0);
    // Raising the bound starts what waits; nothing waits now.
    coord.set_max_workers_for_test(3);
    CHECK(coord.queued_job_count() == 0);
}

void test_a_title_read_does_not_hold_the_drain() {
    engine::AsyncJobCoordinator coord(/*manual_executor=*/true);
    const auto conn = coord.open_connection(1);
    engine::AsyncJobSpec title;
    title.ai_name = "emma";
    title.conn = conn;
    title.tool_name = "claude_session_title";
    title.started_at_ms = 1000;
    title.passes_drain = true;
    title.work = [](const std::atomic<bool>&) { return std::string("title"); };
    title.on_reply = [](std::string) {};
    std::uint64_t title_id = 0;
    CHECK(coord.submit(std::move(title), &title_id).ok());
    CHECK(coord.format_drain_refusal(5000).empty());
    CHECK(coord.run_next_manual_work());
    CHECK(coord.format_drain_refusal(6000).empty());

    engine::AsyncJobSpec shell;
    shell.ai_name = "emma";
    shell.conn = conn;
    shell.tool_name = "project_shell";
    shell.started_at_ms = 7000;
    shell.work = [](const std::atomic<bool>&) { return std::string("shell"); };
    shell.on_reply = [](std::string) {};
    CHECK(coord.submit(std::move(shell)).ok());
    CHECK(coord.format_drain_refusal(8000) == "async jobs in flight: emma project_shell 1s");
    CHECK(coord.run_next_manual_work());
    CHECK(coord.format_drain_refusal(9000) == "async completions pending flush: 1");
}

// A job that has ended stays in the history, by itself: whatever its callbacks held is let go, however it ended, and before
// thousands more have.
void test_an_ended_job_holds_nothing_of_its_callbacks() {
    enum End { done, failed, late, cancelled, stopped, closed, reopened, aborted, shut };
    for (const End how : {done, failed, late, cancelled, stopped, closed, reopened, aborted, shut}) {
        for (const bool queued : {false, true}) {  // ended while it ran, or before it had a worker
            if (queued && (how == done || how == failed || how == late || how == aborted)) continue;
            engine::AsyncJobCoordinator coord(/*manual_executor=*/true);
            const auto conn = coord.open_connection(1), other = coord.open_connection(2);
            if (queued) {
                coord.set_max_workers_for_test(1);
                engine::AsyncJobSpec first;
                first.ai_name = "rowan";
                first.conn = other;
                first.tool_name = "busy";
                first.work = [](const std::atomic<bool>&) { return std::string(); };
                CHECK(coord.submit(std::move(first)).ok());
            }
            auto answer = std::make_shared<const std::string>("a long answer");
            const std::weak_ptr<const std::string> held = answer;
            std::vector<std::string> said;
            std::uint64_t id = 0;
            {
                engine::AsyncJobSpec spec;
                spec.ai_name = "emma";
                spec.conn = conn;
                spec.tool_name = "nexus_registry";
                spec.started_at_ms = 1000;
                spec.deadline_ms = 2000;
                if (how != aborted) {
                    spec.work = [answer, how](const std::atomic<bool>&) {
                        if (how == failed) throw std::runtime_error("no");
                        return *answer;
                    };
                }
                spec.on_cancel = [answer] {};
                spec.on_reply = [answer, &said](std::string text) { said.push_back(std::move(text)); };
                spec.make_timeout_reply = spec.make_cancel_reply = spec.make_stop_reply = [answer] { return "ended: " + *answer; };
                spec.make_error_reply = [answer](const std::string&) { return "ended: " + *answer; };
                CHECK(coord.submit(std::move(spec), &id).ok());
            }
            answer.reset();
            CHECK(!held.expired());
            if (how == late) CHECK(coord.check_deadlines(2000) == 1);
            if (how == cancelled) CHECK(coord.cancel_job(id));
            if (how == stopped) coord.on_ai_stopped("emma");
            if (how == closed) coord.on_connection_closed(1);
            if (how == reopened) (void)coord.open_connection(1);
            if (how == aborted) CHECK(coord.abort_without_reply(id));
            if (how == shut) coord.shutdown(/*join=*/false);
            while (coord.run_next_manual_work()) {}
            (void)coord.drain_completions();
            CHECK(held.expired());
            CHECK(coord.snapshot_job(id).has_value());  // still in the history
            const bool told = how == done || how == failed || how == late || how == cancelled || how == stopped;
            CHECK(said.size() == (told ? 1u : 0u));
            if (told) CHECK(said[0] == (how == done ? "a long answer" : "ended: a long answer"));
        }
    }
}

}  // namespace

int main() {
    test_state_machine_and_worker_active_and_drain_refusal();
    test_a_title_read_does_not_hold_the_drain();
    test_throwing_worker_and_throwing_reply_and_abort_silent();
    test_pruning_dropped_completions_and_limits_and_stop();
    test_few_at_once_and_in_turns();
    test_waiting_for_a_descriptor_slot();
    test_1025_and_2048_jobs_all_complete();
    test_queued_cancel_stop_close_and_deadline_from_start();
    test_queued_jobs_start_in_submission_order();
    test_an_ended_job_holds_nothing_of_its_callbacks();
    return check::finish("app_async_jobs_unit_test");
}
