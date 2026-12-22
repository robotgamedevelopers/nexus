// nexus core, layer 8: the one scratch buffer a window host reads an application's external surface into (core.md
// H10 follow-up; roadmap 0.5, t-sp-core-highs). Its use is a small state machine, WindowScratch.tla in core/models:
// free, or held by one slot (the ring slot whose upload is reading into it); a release makes it free again. A second
// slot that asks while it is held is refused busy, never made to wait and never handed the same bytes.
#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <new>
#include <vector>

#include "platform/platform.h"
#include "window/window.h"

namespace nexus::core::window {

// The bound on the buffer: the largest frame the display takes. v2's window, and every surface it shows, is at most
// kMaxSurfaceDimension pixels a side (validate_geometry and validate_surface_upload), four bytes a pixel. v1.0.80 has
// no external-surface path (its window draws in its own process), so there is no v1 bound to take instead.
inline constexpr std::size_t kSharedScratchLimit =
    static_cast<std::size_t>(kMaxSurfaceDimension) * static_cast<std::size_t>(kMaxSurfaceDimension) * 4u;

class SharedScratch {
public:
    using SlotId = std::uintptr_t;
    static constexpr SlotId kFree = 0;

    // The holder's hold on the buffer: its bytes while it lives; the buffer is free again when it ends.
    class Lease {
    public:
        Lease() = default;
        Lease(const Lease&) = delete;
        Lease& operator=(const Lease&) = delete;
        Lease(Lease&&) = delete;
        Lease& operator=(Lease&&) = delete;
        ~Lease() { release(); }
        std::uint8_t* data() const noexcept { return data_; }
        bool held() const noexcept { return owner_ != nullptr; }
        void release() noexcept {
            if (owner_ != nullptr) owner_->release(slot_);
            owner_ = nullptr; data_ = nullptr; slot_ = kFree;
        }

    private:
        friend class SharedScratch;
        SharedScratch* owner_ = nullptr;
        std::uint8_t* data_ = nullptr;
        SlotId slot_ = kFree;
    };

    explicit SharedScratch(std::size_t limit = kSharedScratchLimit) noexcept : limit_(limit) {}
    SharedScratch(const SharedScratch&) = delete;
    SharedScratch& operator=(const SharedScratch&) = delete;

    // Takes the buffer for `slot` (any value but kFree), with room for `bytes`. Refused: too_long past the bound
    // (nothing changes), busy while another slot (or this one) holds it, invalid when the memory cannot be had (the
    // buffer is free again). The buffer keeps the largest size it has been given, never more than the bound.
    platform::Status acquire(SlotId slot, std::size_t bytes, Lease& out) noexcept {
        if (slot == kFree || out.held()) return platform::Status{platform::Code::invalid, 0, "shared scratch: bad slot or lease"};
        if (bytes > limit_) return platform::Status{platform::Code::too_long, 0, "shared scratch: frame larger than the display takes"};
        SlotId expected = kFree;
        if (!holder_.compare_exchange_strong(expected, slot, std::memory_order_acquire, std::memory_order_relaxed))
            return platform::Status{platform::Code::busy, 0, "shared scratch: in use by another slot"};
        if (bytes > buf_.size()) {
            try {
                buf_.resize(bytes);
            } catch (const std::bad_alloc&) {
                holder_.store(kFree, std::memory_order_release);
                return platform::Status{platform::Code::invalid, 0, "shared scratch: alloc failed"};
            }
        }
        out.owner_ = this; out.data_ = buf_.data(); out.slot_ = slot;
        return platform::Status{};
    }

    SlotId holder() const noexcept { return holder_.load(std::memory_order_acquire); }
    // The bytes it keeps. Read it only while free or from the holder's own thread.
    std::size_t capacity() const noexcept { return buf_.size(); }
    std::size_t limit() const noexcept { return limit_; }

private:
    void release(SlotId slot) noexcept {
        SlotId expected = slot;
        (void)holder_.compare_exchange_strong(expected, kFree, std::memory_order_release, std::memory_order_relaxed);
    }

    std::atomic<SlotId> holder_{kFree};
    std::vector<std::uint8_t> buf_;
    std::size_t limit_;
};

}  // namespace nexus::core::window
