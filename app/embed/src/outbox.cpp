#include "outbox.h"

namespace nexus::embed {

Outbox::Outbox(std::uint32_t capacity)
    : capacity_(capacity), mask_(static_cast<std::uint64_t>(capacity) - 1u), ring_(new nxe_decision[capacity]()) {}

Outbox::Result Outbox::note_frame(std::int64_t frame) {
    // One launcher thread notes frames; a frame going back is the caller's mistake, refused.
    const std::int64_t cur = frame_.load(std::memory_order_acquire);
    if (frame < cur && fault_ != Fault::FrameBack) return Result::BadArg;
    frame_.store(frame, std::memory_order_release);
    return Result::Ok;
}

Outbox::Result Outbox::post(const nxe_decision& rec, std::uint64_t* seq_out, std::int64_t* frame_out) {
    std::lock_guard<std::mutex> lock(producers_);
    if (closed_.load(std::memory_order_acquire) && fault_ != Fault::PostAfterClose) return Result::Closed;
    const std::uint64_t h = head_.load(std::memory_order_relaxed);
    const std::uint64_t t = tail_.load(std::memory_order_acquire);
    const std::uint64_t room = fault_ == Fault::Overfill ? capacity_ + 1u : capacity_;
    if (h - t >= room) return Result::Full;
    nxe_decision& slot = ring_[h & mask_];
    slot = rec;
    slot.seq = last_seq_ + 1u;
    slot.observed_frame = frame_.load(std::memory_order_acquire);
    last_seq_ = slot.seq;
    if (seq_out) *seq_out = slot.seq;
    if (frame_out) *frame_out = slot.observed_frame;
    head_.store(h + 1u, std::memory_order_release);
    return Result::Ok;
}

Outbox::Result Outbox::poll(nxe_decision* out, std::uint32_t cap, std::uint32_t* count) {
    if (count) *count = 0;
    if (!out || cap == 0 || !count) return Result::BadArg;
    // closed is read before head: a close that lands after this read still leaves its records for the next poll.
    const bool was_closed = closed_.load(std::memory_order_acquire);
    const std::uint64_t h = head_.load(std::memory_order_acquire);
    const std::uint64_t t = tail_.load(std::memory_order_relaxed);
    const std::uint64_t avail = h - t;
    if (avail == 0) return was_closed ? Result::Closed : Result::Empty;
    const std::uint32_t n = avail < cap ? static_cast<std::uint32_t>(avail) : cap;
    for (std::uint32_t i = 0; i < n; ++i) {
        const std::uint64_t at = fault_ == Fault::Lifo ? (h - 1u - i) : (t + i);
        out[i] = ring_[at & mask_];
    }
    tail_.store(t + n, std::memory_order_release);
    *count = n;
    return Result::Ok;
}

void Outbox::close() {
    std::lock_guard<std::mutex> lock(producers_);
    closed_.store(true, std::memory_order_release);
}

std::uint64_t Outbox::last_seq() const {
    std::lock_guard<std::mutex> lock(producers_);
    return last_seq_;
}

} // namespace nexus::embed
