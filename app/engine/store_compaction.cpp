#include "app/engine/store_compaction.h"

#include <atomic>
#include <cstdlib>
#include <string>
#include <utility>

namespace nexus::app::engine {

namespace {

// Shared by the job's closures. Whichever way the job ends, the store hears of it exactly once: the reply publishes
// a built snapshot; anything else, including the closures being dropped unheard, abandons the compaction.
struct CompactionSettle {
    CompactionSettle(store::Store& s, std::shared_ptr<store::Compaction> j,
                     std::function<void(const store::Status&)> published, std::function<void()> stop)
        : owner(s), job(std::move(j)), on_published(std::move(published)), fail_stop(std::move(stop)) {}
    CompactionSettle(const CompactionSettle&) = delete;
    CompactionSettle& operator=(const CompactionSettle&) = delete;
    ~CompactionSettle() { abandon(); }

    void abandon() {
        if (settled.exchange(true, std::memory_order_acq_rel)) return;
        const bool was_failed = owner.failed();
        owner.abandon_compaction(job);
        stop_if_this_failed_the_store(was_failed);
    }
    void publish() {
        if (settled.exchange(true, std::memory_order_acq_rel)) return;
        const bool was_failed = owner.failed();
        const store::Status st = owner.finish_compaction(job);
        stop_if_this_failed_the_store(was_failed);
        if (on_published) on_published(st);
    }
    void stop_if_this_failed_the_store(bool was_failed) {
        if (!was_failed && owner.failed() && fail_stop) fail_stop();
    }

    store::Store& owner;
    std::shared_ptr<store::Compaction> job;
    std::function<void(const store::Status&)> on_published;
    std::function<void()> fail_stop;
    std::atomic<bool> settled{false};
};

constexpr const char* kBuilt = "built";

}  // namespace

void store_fail_stop() { std::_Exit(kStoreFailStopExit); }

store::CompactionRunner make_store_compaction_runner(
    std::function<std::shared_ptr<AsyncJobCoordinator>()> jobs, AsyncConnectionTag conn,
    std::function<std::uint64_t()> now_ms, store::Store& owner,
    std::function<void(const store::Status&)> on_published, std::function<void()> fail_stop) {
    return [jobs = std::move(jobs), conn, now_ms = std::move(now_ms), &owner, on_published = std::move(on_published),
            fail_stop = std::move(fail_stop)](std::shared_ptr<store::Compaction> job) -> bool {
        const std::shared_ptr<AsyncJobCoordinator> coordinator = jobs ? jobs() : nullptr;
        if (!coordinator || !job) return false;
        auto settle = std::make_shared<CompactionSettle>(owner, job, on_published, fail_stop);

        AsyncJobSpec spec;
        spec.ai_name = kStoreCompactionSeat;
        spec.conn = conn;
        spec.tool_name = kStoreCompactionTool;
        spec.started_at_ms = now_ms ? now_ms() : 0;
        // No deadline: a build takes as long as the store is large, and the loop never waits on it.
        spec.work = [settle](const std::atomic<bool>& cancel) -> std::string {
            const store::Status st = settle->job->run(&cancel);
            return st.is_ok() ? std::string(kBuilt) : std::string("not built: ") + st.message();
        };
        spec.on_cancel = [settle]() { settle->abandon(); };
        spec.on_reply = [settle](std::string kind) {
            if (kind == kBuilt) {
                settle->publish();
            } else {
                settle->abandon();
            }
        };
        // The commit that began the job abandons it when the submission is refused; the settle must not as well.
        const bool taken = coordinator->submit(std::move(spec)).ok();
        if (!taken) settle->settled.store(true, std::memory_order_release);
        return taken;
    };
}

}  // namespace nexus::app::engine
