// Portable C++17 functional tests for AsyncJobCoordinator with real threads & local_pair wakeup.
// Compiled and run on Linux, macOS, and Windows (MSVC & ClangCL).
#include "app/engine/async_jobs.h"
#include "tests/check.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <stdexcept>
#include <string>
#include <vector>

namespace engine = nexus::app::engine;

namespace {

void test_ordered_stop_before_first_job() {
    engine::AsyncJobCoordinator coord(false);
    CHECK(coord.open_wakeup().ok());
    CHECK(coord.wakeup_read_handle() != nexus::core::platform::invalid_handle);
    coord.shutdown(false);
    coord.shutdown();
    CHECK(coord.wakeup_read_handle() == nexus::core::platform::invalid_handle);
}

void test_nonblocking_wakeup_drain_5000_without_wait_for_wakeup() {
    // MERGE AFTER #5: SSP loop calls drain_completions() without ever calling wait_for_wakeup().
    // Verify 5,000 wakeup-armed completions never fill the local_pair buffer or block signal_wakeup()!
    engine::AsyncJobCoordinator coord(/*manual_executor=*/false);
    CHECK(coord.open_wakeup().ok());
    const auto conn = coord.open_connection(1);

    std::size_t delivered = 0;
    for (int i = 0; i < 5000; ++i) {
        engine::AsyncJobSpec s;
        s.ai_name = "emma";
        s.conn = conn;
        s.tool_name = "ssp_ping";
        s.on_reply = [&delivered](std::string) { ++delivered; };
        std::uint64_t jid = 0;
        CHECK(coord.submit(std::move(s), &jid).ok());
        CHECK(coord.complete(jid, "ok"));
        // Drain every 4 completions without ever calling wait_for_wakeup:
        if ((i & 3) == 3) {
            delivered += 0;
            CHECK(coord.drain_completions() == 4);
        }
    }
    (void)coord.drain_completions();
    CHECK(delivered == 5000);
    coord.shutdown();
}

void test_real_worker_throw_and_shutdown_join_active_worker() {
    engine::AsyncJobCoordinator coord(/*manual_executor=*/false);
    CHECK(coord.open_wakeup().ok());
    const auto conn = coord.open_connection(2);

    // 1. Real worker thread throws an exception -> wakes loop and delivers ERROR (never CANCELLED).
    std::vector<std::string> got;
    engine::AsyncJobSpec s_throw;
    s_throw.ai_name = "emma";
    s_throw.conn = conn;
    s_throw.tool_name = "project_shell";
    s_throw.work = [](const std::atomic<bool>&) -> std::string {
        throw std::runtime_error("worker thread exception");
    };
    s_throw.on_reply = [&got](std::string p) { got.push_back(std::move(p)); };
    CHECK(coord.submit(std::move(s_throw)).ok());

    for (int tries = 0; tries < 500 && got.empty(); ++tries) {
        coord.wait_for_wakeup(10);
        (void)coord.drain_completions();
    }
    CHECK(got.size() == 1);
    CHECK(got[0].find("ERROR:") != std::string::npos);
    CHECK(got[0].find("worker thread exception") != std::string::npos);

    // 2. Real worker blocked on latch when shutdown() runs -> on_cancel releases latch, shutdown() joins cleanly!
    std::mutex mu;
    std::condition_variable cv;
    bool entered = false;
    bool released = false;
    bool exited = false;

    engine::AsyncJobSpec s_block;
    s_block.ai_name = "rowan";
    s_block.conn = conn;
    s_block.tool_name = "nexus_ssh";
    s_block.work = [&](const std::atomic<bool>& cancel_req) -> std::string {
        std::unique_lock<std::mutex> lk(mu);
        entered = true;
        cv.notify_all();
        cv.wait(lk, [&] { return released || cancel_req.load(); });
        exited = true;
        return "done";
    };
    s_block.on_cancel = [&]() {
        std::lock_guard<std::mutex> lk(mu);
        released = true;
        cv.notify_all();
    };
    CHECK(coord.submit(std::move(s_block)).ok());
    {
        std::unique_lock<std::mutex> lk(mu);
        cv.wait(lk, [&] { return entered; });
    }
    coord.shutdown();
    CHECK(exited);
    CHECK(coord.active_worker_count() == 0);
}

// Real threads, workers bounded at 2: six jobs that block until released. Two run at once, four wait queued (never
// refused), at most 2 threads exist, and when released all six reply once each. Every wait is bounded.
void test_real_threads_queue_past_busy_workers() {
    engine::AsyncJobCoordinator coord(/*manual_executor=*/false);
    CHECK(coord.open_wakeup().ok());
    coord.set_max_workers_for_test(2);
    const auto conn = coord.open_connection(3);

    std::mutex mu;
    std::condition_variable cv;
    int inside = 0;
    int most_inside = 0;
    bool released = false;
    std::vector<int> replies(6, 0);
    for (int i = 0; i < 6; ++i) {
        engine::AsyncJobSpec s;
        s.ai_name = "emma";
        s.conn = conn;
        s.tool_name = "project_shell";
        s.work = [&, i](const std::atomic<bool>& cancel_req) -> std::string {
            std::unique_lock<std::mutex> lk(mu);
            ++inside;
            if (inside > most_inside) most_inside = inside;
            cv.notify_all();
            cv.wait_for(lk, std::chrono::seconds(30), [&] { return released || cancel_req.load(); });
            --inside;
            return std::to_string(i);
        };
        s.on_reply = [&replies, i](std::string p) {
            if (p == std::to_string(i)) ++replies[static_cast<std::size_t>(i)];
        };
        CHECK(coord.submit(std::move(s)).ok());
    }
    {
        std::unique_lock<std::mutex> lk(mu);
        CHECK(cv.wait_for(lk, std::chrono::seconds(30), [&] { return inside == 2; }));
    }
    CHECK(coord.queued_job_count() == 4);
    CHECK(coord.worker_thread_count() <= 2);
    {
        std::lock_guard<std::mutex> lk(mu);
        released = true;
        cv.notify_all();
    }
    int delivered = 0;
    for (int tries = 0; tries < 3000 && delivered < 6; ++tries) {
        coord.wait_for_wakeup(10);
        delivered += static_cast<int>(coord.drain_completions());
    }
    CHECK(delivered == 6);
    bool once_each = true;
    for (int n : replies) once_each = once_each && n == 1;
    CHECK(once_each);
    CHECK(most_inside <= 2);
    CHECK(coord.worker_thread_count() <= 2);
    CHECK(coord.queued_job_count() == 0);
    coord.shutdown();
    CHECK(coord.active_worker_count() == 0);
}

/**
 * Each room counts its own workers: a guard job (reserved_room) holding a worker never keeps an ordinary job from its
 * worker, and the reverse. (The ordinary room's limit counted every worker, the guard room's too.)
 */
void test_each_room_counts_its_own_workers() {
    for (const bool blocked_is_guard : {true, false}) {
        engine::AsyncJobCoordinator coord(/*manual_executor=*/false);
        CHECK(coord.open_wakeup().ok());
        coord.set_max_workers_for_test(1);
        const auto conn = coord.open_connection(3);
        std::mutex mu;
        std::condition_variable cv;
        bool entered = false;
        bool released = false;
        engine::AsyncJobSpec held;
        held.ai_name = "rowan";
        held.conn = conn;
        held.tool_name = blocked_is_guard ? "admin_guards" : "nexus_child_batch";
        held.reserved_room = blocked_is_guard;
        held.work = [&](const std::atomic<bool>& cancel_req) -> std::string {
            std::unique_lock<std::mutex> lk(mu);
            entered = true;
            cv.notify_all();
            cv.wait_for(lk, std::chrono::seconds(30), [&] { return released || cancel_req.load(); });
            return "held";
        };
        held.on_cancel = [&]() {
            std::lock_guard<std::mutex> lk(mu);
            released = true;
            cv.notify_all();
        };
        std::vector<std::string> got;
        held.on_reply = [&got](std::string p) { got.push_back(std::move(p)); };
        CHECK(coord.submit(std::move(held)).ok());
        {
            std::unique_lock<std::mutex> lk(mu);
            CHECK(cv.wait_for(lk, std::chrono::seconds(30), [&] { return entered; }));
        }
        // The held job's room is full; the other room still gets a worker.
        engine::AsyncJobSpec other;
        other.ai_name = "rowan";
        other.conn = conn;
        other.tool_name = blocked_is_guard ? "nexus_child_batch" : "admin_guards";
        other.reserved_room = !blocked_is_guard;
        other.work = [](const std::atomic<bool>&) -> std::string { return "other"; };
        other.on_reply = [&got](std::string p) { got.push_back(std::move(p)); };
        CHECK(coord.submit(std::move(other)).ok());
        engine::AsyncJobSpec same;
        same.ai_name = "rowan";
        same.conn = conn;
        same.tool_name = "same_room";
        same.reserved_room = blocked_is_guard;
        same.work = [](const std::atomic<bool>&) -> std::string { return "same"; };
        CHECK(coord.submit(std::move(same)).ok());
        CHECK(coord.queued_job_count() == 1);  // its own room's bound still holds: it waits for that room's worker
        for (int tries = 0; tries < 3000 && got.empty(); ++tries) {
            coord.wait_for_wakeup(10);
            (void)coord.drain_completions();
        }
        CHECK(got.size() == 1 && got[0].find("other") != std::string::npos);
        {
            std::lock_guard<std::mutex> lk(mu);
            released = true;
            cv.notify_all();
        }
        coord.shutdown();
        CHECK(coord.active_worker_count() == 0);
    }
}

/** An AI's own room (own_room): one that leaves its commands running keeps no worker from another AI, nor from its own
 *  other tools. */
void test_an_ai_fills_only_its_own_room() {
    engine::AsyncJobCoordinator coord(/*manual_executor=*/false);
    CHECK(coord.open_wakeup().ok());
    coord.set_max_workers_for_test(1);
    const auto conn = coord.open_connection(4);
    std::vector<std::string> got;
    auto submit = [&](const char* ai, bool own, bool hangs, const std::string& says) {
        engine::AsyncJobSpec job;
        job.ai_name = ai;
        job.conn = conn;
        job.tool_name = says;
        job.own_room = own;
        job.work = [hangs, says](const std::atomic<bool>& cancel) {
            while (hangs && !cancel.load()) std::this_thread::sleep_for(std::chrono::milliseconds(2));
            return says;
        };
        job.on_reply = [&got](std::string p) { got.push_back(std::move(p)); };
        CHECK(coord.submit(std::move(job)).ok());
    };
    submit("emma", true, true, "hangs");
    submit("emma", true, false, "waits");
    submit("wren", true, false, "another's");
    submit("emma", false, false, "another tool");
    for (int tries = 0; tries < 3000 && got.size() < 2; ++tries) {
        coord.wait_for_wakeup(10);
        (void)coord.drain_completions();
    }
    std::sort(got.begin(), got.end());
    CHECK(got == (std::vector<std::string>{"another tool", "another's"}));
    CHECK(coord.queued_job_count() == 1);
    coord.shutdown();
    CHECK(coord.active_worker_count() == 0);
}

}  // namespace

int main() {
    test_an_ai_fills_only_its_own_room();
    test_ordered_stop_before_first_job();
    test_nonblocking_wakeup_drain_5000_without_wait_for_wakeup();
    test_real_worker_throw_and_shutdown_join_active_worker();
    test_real_threads_queue_past_busy_workers();
    test_each_room_counts_its_own_workers();
    return check::finish("app_async_jobs_functional_test");
}
