// What one window's link hands mosh to send: the hub's state for that window (Hub::stateFor), held back to what one
// frame carries. mosh sends a state as one diff in one instruction, which its receiver decompresses into a buffer of
// codec::kMaxDiffBytes and refuses past it (sync/codec.h), so a diff longer than that never arrives and the link stops
// in step. A session's queue holds any number of prompts (sync/hub.h Limits), so a queue alone can be longer than that.
//
// The pacer keeps every diff mosh may send within one frame. It holds the target (the hub's state), and the states mosh
// sent and has not seen acknowledged, from the acknowledged one: mosh diffs from one of those. When the diff to the
// target from each of them fits, the step is the target. When one does not, the step is the target with each queue
// cut to a prefix that fits: the prompts every sent state holds already cost nothing (a diff of format 7 sends only the
// prompts after the run the window holds, sync/formats.h), and the rest are taken in session order and in queue order
// while one frame holds them. Each acknowledgement lets the next prompts through, so a queue of any length reaches the
// window whole and in order over as many frames as it needs, each prompt once, and no prompt is ever dropped:
// models/QueueFrames.tla is the model, and tests/sync/queue_frames_walk.cpp binds this code to it.
//
// On a link below format 7 a changed queue goes whole in every diff, so a queue longer than one frame cannot reach that
// window at all: it gets the longest prefix that fits, and problem() says so once, naming the session and how much it
// holds back. A state that does not fit one frame even with no prompt not yet sent is a problem too, named the same
// way; it is sent as it is, and mosh refuses it as before.

#pragma once

#include <cstddef>
#include <cstdint>
#include <list>
#include <string>

#include "sync/codec.h"
#include "sync/sessions.h"

namespace nexus::sync {

// The most one diff may be: mosh's instruction carries its numbers and up to 16 bytes of chaff beside the diff, and the
// whole decompresses within codec::kMaxDiffBytes; 4 KiB is left for them.
constexpr std::size_t kFrameDiffBytes = codec::kMaxDiffBytes - 4096;

// While a target's queued prompts total at most this many bytes, the target is the step with nothing measured: with
// the hub's limits (sync/hub.h Limits) the rest of a state is about 1 MiB, so such a diff is well within one frame.
constexpr std::size_t kQueueBytesUnpaced = 1024 * 1024;

class Pacer {
public:
    // `initial` is the state mosh's sender starts from, its state 0 (the empty state in the link's format); `frame` is
    // the most one diff may be, and `unpaced` the queued bytes up to which the target is sent with nothing measured (the
    // walk, tests/sync/queue_frames_walk.cpp, sets 0 so that every step is paced and bound to the model).
    explicit Pacer(const Sessions& initial, std::size_t frame = kFrameDiffBytes,
                   std::size_t unpaced = kQueueBytesUnpaced);

    // The hub's state for this window, now.
    void target(const Sessions& state);
    const Sessions& target() const { return target_; }
    // mosh sent `state` as its state `num`, one it had not sent before.
    void sent(std::uint64_t num, const Sessions& state);
    // mosh's sender holds `num` as the receiver's acknowledged state: no diff is made from any state before it.
    void acknowledged(std::uint64_t num);

    // The state for mosh to send next: the target, or the target with its queues cut to what one frame carries.
    const Sessions& step();
    // Whether the step is the target.
    bool caughtUp() { return step() == target_; }
    // A problem not yet reported (empty when none): a queue held back on an older link, or a state too long for one
    // frame however little of the queues it sends. Each problem is reported once, until it clears.
    std::string problem();

    // How many states mosh may still diff from (the acknowledged one and those sent after it), for tests.
    std::size_t held() const { return sent_.size(); }
    // Those states, oldest first, with mosh's numbers: what the walk records.
    template <class F>
    void eachHeld(F&& f) const {
        for (const Sent& s : sent_) {
            f(s.num, s.state);
        }
    }

private:
    struct Sent {
        std::uint64_t num;
        Sessions state;
    };
    void compute();

    std::size_t frame_;
    std::size_t unpaced_;
    Sessions target_;
    std::list<Sent> sent_;
    Sessions step_;
    bool dirty_ = true;
    std::string problem_;
    std::string reported_;
};

} // namespace nexus::sync
