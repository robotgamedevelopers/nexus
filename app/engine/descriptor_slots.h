// Which of the jobs whose workers each hold a descriptor of their own (an outbound call's socket) run now, and which
// wait (row 1.11 with row 3.8). The server may have only so many descriptors open, and the store needs one for every
// commit: when a call finds every slot taken it is not refused, it waits here until another ends. The AIs take turns,
// the one with the fewest running first, so one AI's many calls do not hold up another's; within an AI, in order. The
// last free slot is kept for an AI that has none running: one AI's long calls alone never take every slot, so another
// AI's first call starts at once; a third AI's, when that one slot is taken too, is the next to start. A call that was
// cut off counts as running until its worker is done.
// Pure: no thread, no clock, no descriptor. AsyncJobCoordinator calls it under its own lock. The model is
// models/DescriptorSlots.tla; descriptor_slots_walk binds it to the coordinator.
#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
#include <map>
#include <optional>
#include <string>
#include <utility>

namespace nexus::app::engine {

class DescriptorSlots {
public:
    explicit DescriptorSlots(std::size_t slots) : slots_(slots == 0 ? 1 : slots) {}

    std::size_t slots() const noexcept { return slots_; }
    std::size_t running() const noexcept { return running_total_; }
    std::size_t waiting() const noexcept { return waiting_.size(); }
    // Whether a job of `ai` would run now.
    bool may_start(const std::string& ai) const {
        if (running_total_ >= slots_) return false;
        return slots_ == 1 || running_total_ + 1 < slots_ || running_.find(ai) == running_.end();
    }

    // True: `job` runs now, and finish() gives its slot back. False: it waits, until finish() names it or drop().
    bool admit(std::uint64_t job, const std::string& ai) {
        if (may_start(ai)) {
            start(ai);
            return true;
        }
        waiting_.emplace_back(job, ai);
        return false;
    }

    // A running job of `ai` ended: its slot goes to the job named, which runs now, or stays free when none waits that may
    // have it.
    std::optional<std::uint64_t> finish(const std::string& ai) {
        const auto it = running_.find(ai);
        if (it == running_.end()) return std::nullopt;
        if (--it->second == 0) running_.erase(it);
        --running_total_;
        auto best = waiting_.end();
        std::size_t best_running = 0;
        for (auto w = waiting_.begin(); w != waiting_.end(); ++w) {
            const auto r = running_.find(w->second);
            const std::size_t n = r == running_.end() ? 0 : r->second;
            if (best == waiting_.end() || n < best_running) {
                best = w;
                best_running = n;
            }
            if (best_running == 0) break;
        }
        if (best == waiting_.end() || !may_start(best->second)) return std::nullopt;
        const std::uint64_t next = best->first;
        start(best->second);
        waiting_.erase(best);
        return next;
    }

    // A waiting job that will not run (cancelled, timed out, its connection closed). False when it was not waiting.
    bool drop(std::uint64_t job) {
        for (auto w = waiting_.begin(); w != waiting_.end(); ++w) {
            if (w->first != job) continue;
            waiting_.erase(w);
            return true;
        }
        return false;
    }

private:
    void start(const std::string& ai) {
        ++running_[ai];
        ++running_total_;
    }

    std::size_t slots_;
    std::size_t running_total_ = 0;
    std::map<std::string, std::size_t> running_;
    std::deque<std::pair<std::uint64_t, std::string>> waiting_;
};

}  // namespace nexus::app::engine
