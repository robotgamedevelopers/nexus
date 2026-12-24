// The engine's loop never builds a store snapshot (roadmap row 3.6, t-sp-loop, part "compaction").
// A commit that passes the store's auto_compact_bytes hands its compaction to the async job coordinator: a worker
// builds the snapshot from the store's files (app/store/compaction.cpp), and the job's reply, drained on the loop,
// publishes it. Cancellation, an engine shutdown or a reply that is never delivered abandon the compaction, which
// leaves the store as it was; a later commit begins another.
#pragma once

#include "app/engine/async_jobs.h"
#include "app/store/store.h"

#include <cstdint>
#include <functional>
#include <memory>

namespace nexus::app::engine {

// The seat the coordinator files store compactions under; '/' is in no AI's name, so no AI's stop touches them.
inline constexpr const char* kStoreCompactionSeat = "nexus/store";
inline constexpr const char* kStoreCompactionTool = "store.compact";

// Fail-stop: when settling a compaction leaves the store failed (an I/O failure whose outcome on disk is unknown, sticky
// as in v1), the process ends at once, telling no one and running no cleanup, and core restarts it from what is
// durable. The default is std::_Exit(kStoreFailStopExit); tests pass their own.
inline constexpr int kStoreFailStopExit = 70;
void store_fail_stop();

// `owner` must outlive the coordinator's closures: the engine shuts the coordinator down before it closes the store.
// `on_published` (optional) is told, on the loop, how each finished compaction ended.
store::CompactionRunner make_store_compaction_runner(
    std::function<std::shared_ptr<AsyncJobCoordinator>()> jobs, AsyncConnectionTag conn,
    std::function<std::uint64_t()> now_ms, store::Store& owner,
    std::function<void(const store::Status&)> on_published = {}, std::function<void()> fail_stop = store_fail_stop);

}  // namespace nexus::app::engine
