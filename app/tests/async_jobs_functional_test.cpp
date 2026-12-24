// Portable C++17 functional tests for AsyncJobCoordinator with real threads & local_pair wakeup.
// Compiled and run on Linux, macOS, and Windows (MSVC & ClangCL).
#include "app/engine/async_jobs.h"
#include "tests/check.h"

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

}  // namespace

int main() {
    test_nonblocking_wakeup_drain_5000_without_wait_for_wakeup();
    test_real_worker_throw_and_shutdown_join_active_worker();
    test_real_threads_queue_past_busy_workers();
    return check::finish("app_async_jobs_functional_test");
}
