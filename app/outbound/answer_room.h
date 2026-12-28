// nexus application: the memory the answers of outbound calls may take, all calls together. v1 read each answer in a
// process of its own; v2 reads them in the server, where hundreds of `read` calls on one large mail would take all of
// it. A call asks for room before it reads or parses a large answer, waits its turn when there is none, and is never
// refused: an answer larger than the whole room is read alone, and the time a call waits is not counted against it.
// The AIs take turns: the one that holds the least first, and of those that hold the same the one let in longest ago, so one
// AI's many large answers do not hold up another's, though each fills the room; within an AI, in order. Small answers do not ask. Not in
// the room: a JSON answer's text before it is parsed, which its client bounds (256 KiB for Bluesky, 1 MiB for Discord).
#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <utility>

#include "app/engine/async_jobs.h"
#include "app/outbound/outbound.h"

namespace nexus::app::outbound {

inline constexpr std::size_t kAnswerRoomBytes = 256u << 20;
inline constexpr std::size_t kSmallAnswerCost = 512u << 10;  // no more is taken without asking

// What a mail's n bytes cost while it is read: the bytes, the decoded text (at most 3 for 1, U+FFFD for each byte that
// is no character), and its copies. answer_room_test measures it over mails made to cost the most.
inline constexpr std::size_t kMailCostPerByte = 20;
// The same for a reply, whose own message is built from the headers of the one it answers.
inline constexpr std::size_t kReplyCostPerByte = 40;
// What a JSON answer's bytes cost once parsed: a value of some 110 bytes for every two ("0,"), and the array it grows
// out of.
inline constexpr std::size_t kJsonCostPerByte = 170;

// Who holds how much and who waits. Pure: no thread, no clock. The model is models/AnswerRoom.tla; answer_room_walk
// binds it to this class.
class RoomQueue {
public:
    explicit RoomQueue(std::size_t room) : room_(room) {}

    // `id` is larger than every one before. Afterwards holds(id) says whether it is in or waits.
    void ask(std::uint64_t id, const std::string& ai, std::size_t bytes) {
        entries_.emplace(id, Entry{ai, bytes, false});
        settle();
    }
    // Done, or waits no longer.
    void leave(std::uint64_t id) {
        const auto it = entries_.find(id);
        if (it == entries_.end()) return;
        if (it->second.in) {
            held_ -= it->second.bytes;
            const auto by = held_by_.find(it->second.ai);
            by->second -= it->second.bytes;
            if (by->second == 0) held_by_.erase(by);
        }
        entries_.erase(it);
        settle();
    }
    bool holds(std::uint64_t id) const {
        const auto it = entries_.find(id);
        return it != entries_.end() && it->second.in;
    }
    bool waits(std::uint64_t id) const {
        const auto it = entries_.find(id);
        return it != entries_.end() && !it->second.in;
    }
    std::size_t held() const { return held_; }
    bool any_waits() const {
        for (const auto& [id, e] : entries_) {
            (void)id;
            if (!e.in) return true;
        }
        return false;
    }

private:
    struct Entry {
        std::string ai;
        std::size_t bytes;
        bool in;
    };

    void settle() {
        for (;;) {
            auto best = entries_.end();
            std::size_t least = 0;
            std::uint64_t longest_ago = 0;
            for (auto it = entries_.begin(); it != entries_.end(); ++it) {
                if (it->second.in) continue;
                const auto by = held_by_.find(it->second.ai);
                const std::size_t holds = by == held_by_.end() ? 0 : by->second;
                const auto turn = last_turn_.find(it->second.ai);
                const std::uint64_t last = turn == last_turn_.end() ? 0 : turn->second;
                if (best == entries_.end() || holds < least || (holds == least && last < longest_ago)) {
                    best = it;
                    least = holds;
                    longest_ago = last;
                }
            }
            // The one whose turn it is, or nobody: a smaller one behind it does not pass, or a large one might wait for ever.
            if (best == entries_.end()) return;
            Entry& e = best->second;
            if (held_ != 0 && (held_ >= room_ || e.bytes > room_ - held_)) return;
            e.in = true;
            last_turn_[e.ai] = ++turns_;
            held_ += e.bytes;
            if (e.bytes != 0) held_by_[e.ai] += e.bytes;
        }
    }

    std::size_t room_;
    std::size_t held_ = 0;
    std::map<std::string, std::size_t> held_by_;
    std::uint64_t turns_ = 0;
    std::map<std::string, std::uint64_t> last_turn_;  // when each AI was last let in
    std::map<std::uint64_t, Entry> entries_;  // by id, so in the order they asked
};

class AnswerRoom {
public:
    explicit AnswerRoom(std::size_t room = kAnswerRoomBytes) : queue_(room) {}

    // Room taken, until it goes.
    class Hold {
    public:
        Hold() = default;
        Hold(Hold&& other) noexcept : room_(std::exchange(other.room_, nullptr)), id_(other.id_) {}
        Hold& operator=(Hold&& other) noexcept {
            if (this != &other) {
                give_back();
                room_ = std::exchange(other.room_, nullptr);
                id_ = other.id_;
            }
            return *this;
        }
        ~Hold() { give_back(); }
        void give_back() {
            if (AnswerRoom* room = std::exchange(room_, nullptr)) room->leave(id_);
        }

    private:
        friend class AnswerRoom;
        AnswerRoom* room_ = nullptr;
        std::uint64_t id_ = 0;
    };

    // Gives back what `hold` has, then blocks until `units` times `each` bytes are `ai`'s. False when `over` said first
    // that the call has ended. On a job's worker only, never on the engine's loop.
    bool take(Hold& hold, const std::string& ai, std::size_t units, std::size_t each, const std::function<bool()>& over) {
        hold.give_back();
        const std::size_t bytes = units > SIZE_MAX / each ? SIZE_MAX : units * each;
        if (bytes <= kSmallAnswerCost) return true;
        std::unique_lock<std::mutex> lock(mu_);
        const std::uint64_t id = ++last_id_;
        queue_.ask(id, ai, bytes);
        while (!queue_.holds(id)) {
            if (over()) {
                queue_.leave(id);
                turn_.notify_all();
                return false;
            }
            // Woken at its turn; the bound is for `over`, which has no way to wake it.
            turn_.wait_for(lock, std::chrono::milliseconds(50));
        }
        if (queue_.held() > most_) most_ = queue_.held();
        turn_.notify_all();
        hold.room_ = this;
        hold.id_ = id;
        return true;
    }

    std::size_t held() const {
        std::lock_guard<std::mutex> lock(mu_);
        return queue_.held();
    }
    // Whether any call waits.
    bool waiting() const {
        std::lock_guard<std::mutex> lock(mu_);
        return queue_.any_waits();
    }
    // The most ever held at once.
    std::size_t most_held() const {
        std::lock_guard<std::mutex> lock(mu_);
        return most_;
    }

private:
    void leave(std::uint64_t id) {
        std::lock_guard<std::mutex> lock(mu_);
        queue_.leave(id);
        turn_.notify_all();
    }

    mutable std::mutex mu_;
    std::condition_variable turn_;
    RoomQueue queue_;
    std::uint64_t last_id_ = 0;
    std::size_t most_ = 0;
};

// One call's waits in the room: ended only by the call's cancel, and their time told to the call's job, so that no
// deadline counts it.
class RoomWait {
public:
    // `room` may be null: nothing waits. `pause`: the call's job's, or null.
    RoomWait(AnswerRoom* room, std::string ai, const ClockMsFn& clock, const std::atomic<bool>& cancel,
             engine::JobPause* pause)
        : room_(room), ai_(std::move(ai)), clock_(clock), cancel_(cancel), pause_(pause) {}

    bool present() const { return room_ != nullptr; }
    // AnswerRoom::take. False when the call was cancelled.
    bool take(AnswerRoom::Hold& hold, std::size_t units, std::size_t each) {
        if (room_ == nullptr) return true;
        const std::uint64_t from = now();
        if (pause_ != nullptr) pause_->begin();
        const bool taken = room_->take(hold, ai_, units, each, [this] { return cancel_.load(std::memory_order_acquire); });
        const std::uint64_t took = now() - from;
        waited_ms_ += took;
        if (pause_ != nullptr) pause_->end(took);
        return taken;
    }
    // All the call has waited: its own deadline is that much later.
    std::uint64_t waited_ms() const { return waited_ms_; }

private:
    std::uint64_t now() const { return clock_ ? clock_() : 0; }

    AnswerRoom* room_;
    std::string ai_;
    const ClockMsFn& clock_;
    const std::atomic<bool>& cancel_;
    engine::JobPause* pause_;
    std::uint64_t waited_ms_ = 0;
};

}  // namespace nexus::app::outbound
