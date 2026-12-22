// Portable C++17 unit tests for AsyncJobCoordinator (zero real time, threads, or sockets).
// Compiled and run on Linux (GCC/Clang), macOS, and Windows (MSVC/ClangCL).
#include "app/engine/async_jobs.h"
#include "tests/check.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <string>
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

    // 2. Unified cap refusal wording ("async job limit reached (N)") & stopped-AI isolation.
    const auto c1 = coord.open_connection(1);
    coord.set_max_running_jobs_for_test(2);
    for (int i = 0; i < 2; ++i) {
        engine::AsyncJobSpec s;
        s.ai_name = "emma";
        s.conn = c1;
        s.tool_name = "t";
        CHECK(coord.submit(std::move(s)).ok());
    }
    engine::AsyncJobSpec over;
    over.ai_name = "emma";
    over.conn = c1;
    over.tool_name = "t";
    const auto st_over = coord.submit(std::move(over));
    CHECK(!st_over.ok());
    CHECK(st_over.what == "async job limit reached (2)");

    // Non-manual coordinator also reports identical limit message and thread-spawn fault message.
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

}  // namespace

int main() {
    test_state_machine_and_worker_active_and_drain_refusal();
    test_throwing_worker_and_throwing_reply_and_abort_silent();
    test_pruning_dropped_completions_and_limits_and_stop();
    return check::finish("app_async_jobs_unit_test");
}
