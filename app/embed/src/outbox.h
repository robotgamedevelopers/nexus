#pragma once

// The decision outbox: the AI's decisions, in the order its tool calls made them, waiting for the launcher to poll
// them and queue them into the game DLL. Model: app/embed/models/EmbedOutbox.tla (bound by tests/outbox_walk.cpp).
//
// A ring of `capacity` (a power of two) fixed records with two free-running 64-bit counters: head (records ever
// posted) and tail (records ever polled). A record lives at slot counter & (capacity - 1); the ring holds head - tail
// records, never more than capacity. One consumer (the launcher's poll) reads head with acquire and stores tail with
// release, lock-free and allocation-free. Producers (the session's MCP thread) take a mutex among themselves only,
// read tail with acquire and store head with release, so a poll never waits on a post.
//
// Each record is stamped as it is posted: seq = the previous seq + 1 (from 1), observed_frame = the last frame the
// launcher noted. Frames noted never decrease, so polled records come out in seq order with frames non-decreasing.
// close() refuses later posts; what is already queued is still polled, then poll says Closed.

#include "nexus_host.h"

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>

namespace nexus::embed {

class Outbox {
public:
    enum class Result { Ok, Full, Empty, Closed, BadArg };

    // Faults the trace walk injects to prove the model rejects them (tests/outbox_walk.cpp --faulty-*). Never set in
    // the library: the default is None and only set_fault_for_walk changes it.
    enum class Fault { None, Overfill, Lifo, PostAfterClose, FrameBack };

    static bool valid_capacity(std::uint32_t c) { return c >= 1 && c <= 65536 && (c & (c - 1)) == 0; }

    explicit Outbox(std::uint32_t capacity);

    Result note_frame(std::int64_t frame);
    Result post(const nxe_decision& rec, std::uint64_t* seq_out = nullptr, std::int64_t* frame_out = nullptr);
    Result poll(nxe_decision* out, std::uint32_t cap, std::uint32_t* count);
    void close();

    std::uint32_t capacity() const { return capacity_; }
    std::uint64_t head() const { return head_.load(std::memory_order_acquire); }
    std::uint64_t tail() const { return tail_.load(std::memory_order_acquire); }
    std::uint64_t last_seq() const;
    std::int64_t frame() const { return frame_.load(std::memory_order_acquire); }
    bool closed() const { return closed_.load(std::memory_order_acquire); }

    void set_fault_for_walk(Fault f) { fault_ = f; }

private:
    const std::uint32_t capacity_;
    const std::uint64_t mask_;
    std::unique_ptr<nxe_decision[]> ring_;
    alignas(64) std::atomic<std::uint64_t> head_{0};
    alignas(64) std::atomic<std::uint64_t> tail_{0};
    std::atomic<std::int64_t> frame_{0};
    std::atomic<bool> closed_{false};
    mutable std::mutex producers_;
    std::uint64_t last_seq_ = 0; // under producers_
    Fault fault_ = Fault::None;
};

} // namespace nexus::embed
