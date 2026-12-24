#include "app/engine/store_compaction.h"

#include <atomic>
#include <string>
#include <string_view>
#include <utility>

namespace nexus::app::engine {

namespace {

// Shared by the job's closures. Whichever way the job ends, the store hears of it exactly once: the reply publishes
// a built snapshot; anything else, including the closures being dropped unheard, abandons the compaction.
struct CompactionSettle {
    CompactionSettle(store::Store& s, std::shared_ptr<store::Compaction> j,
                     std::function<void(const store::Status&)> ended)
        : owner(s), job(std::move(j)), on_ended(std::move(ended)) {}
    CompactionSettle(const CompactionSettle&) = delete;
    CompactionSettle& operator=(const CompactionSettle&) = delete;
    ~CompactionSettle() { abandon(); }

    void abandon() {
        if (settled.exchange(true, std::memory_order_acq_rel)) return;
        owner.abandon_compaction(job);
    }
    // The build failed: abandoned, and said (v1.0.80 keeps a note of a compaction it could not make).
    void not_built(const std::string& why) {
        if (settled.exchange(true, std::memory_order_acq_rel)) return;
        owner.abandon_compaction(job);
        if (on_ended) on_ended(store::Status::failed(why));
    }
    void publish() {
        if (settled.exchange(true, std::memory_order_acq_rel)) return;
        const store::Status st = owner.finish_compaction(job);
        if (on_ended) on_ended(st);
    }

    store::Store& owner;
    std::shared_ptr<store::Compaction> job;
    std::function<void(const store::Status&)> on_ended;
    std::atomic<bool> settled{false};
};

constexpr const char* kBuilt = "built";
constexpr std::string_view kNotBuilt = "not built: ";

}  // namespace

store::CompactionRunner make_store_compaction_runner(
    std::function<std::shared_ptr<AsyncJobCoordinator>()> jobs, AsyncConnectionTag conn,
    std::function<std::uint64_t()> now_ms, store::Store& owner,
    std::function<void(const store::Status&)> on_ended) {
    return [jobs = std::move(jobs), conn, now_ms = std::move(now_ms), &owner,
            on_ended = std::move(on_ended)](std::shared_ptr<store::Compaction> job) -> bool {
        const std::shared_ptr<AsyncJobCoordinator> coordinator = jobs ? jobs() : nullptr;
        if (!coordinator || !job) return false;
        auto settle = std::make_shared<CompactionSettle>(owner, job, on_ended);

        AsyncJobSpec spec;
        spec.ai_name = kStoreCompactionSeat;
        spec.conn = conn;
        spec.tool_name = kStoreCompactionTool;
        spec.started_at_ms = now_ms ? now_ms() : 0;
        // No deadline: a build takes as long as the store is large, and the loop never waits on it.
        spec.work = [settle](const std::atomic<bool>& cancel) -> std::string {
            const store::Status st = settle->job->run(&cancel);
            return st.is_ok() ? std::string(kBuilt) : std::string(kNotBuilt) + st.message();
        };
        spec.on_cancel = [settle]() { settle->abandon(); };
        spec.on_reply = [settle](std::string kind) {
            if (kind == kBuilt) {
                settle->publish();
            } else if (std::string_view(kind).substr(0, kNotBuilt.size()) == kNotBuilt) {
                settle->not_built(kind);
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
