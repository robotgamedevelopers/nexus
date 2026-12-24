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

// Settling a compaction can leave the store failed (an I/O failure whose outcome on disk is unknown, sticky as in v1).
// Nothing here ends the process: the loop's own check after the drain does (UnifiedServerEngine::fail_stop), so the
// cause is said and the drivers are ended with the engine.
// `owner` must outlive the coordinator's closures: the engine shuts the coordinator down before it closes the store.
// `on_ended` (optional) is told, on the loop, how each compaction ended: published, or why it was not built or not
// published. One that was stopped, or whose reply was never delivered, is told to no one.
store::CompactionRunner make_store_compaction_runner(
    std::function<std::shared_ptr<AsyncJobCoordinator>()> jobs, AsyncConnectionTag conn,
    std::function<std::uint64_t()> now_ms, store::Store& owner,
    std::function<void(const store::Status&)> on_ended = {});

}  // namespace nexus::app::engine
