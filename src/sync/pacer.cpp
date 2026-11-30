#include "sync/pacer.h"

#include <algorithm>
#include <memory>
#include <utility>
#include <vector>

namespace nexus::sync {

namespace {

// What one queued prompt adds to a diff, at most: its bytes (three for each byte a table's text cannot carry, which goes
// as U+FFFD, codec::tableText) and its framing in the table.
std::size_t promptCost(const std::string& q) {
    return (codec::tableText(q) ? q.size() : 3 * q.size()) + 16;
}

std::size_t queuedBytes(const Sessions& s) {
    std::size_t bytes = 0;
    for (const SessionRef& v : s.sessions()) {
        for (const std::string& q : v->queue) {
            bytes += q.size();
        }
    }
    return bytes;
}

// `target` with session i's queue cut to its first keep[i] prompts; a session kept whole is shared, not copied.
Sessions withQueues(const Sessions& target, const std::vector<std::size_t>& keep) {
    const std::vector<SessionRef>& sessions = target.sessions();
    std::vector<SessionRef> cut;
    cut.reserve(sessions.size());
    for (std::size_t i = 0; i < sessions.size(); ++i) {
        if (keep[i] >= sessions[i]->queue.size()) {
            cut.push_back(sessions[i]);
            continue;
        }
        auto v = std::make_shared<SessionView>(*sessions[i]);
        v->queue.resize(keep[i]);
        cut.push_back(std::move(v));
    }
    Sessions out = target;
    out.replaceSessions(std::move(cut));
    return out;
}

std::string kib(std::size_t bytes) {
    return std::to_string((bytes + 1023) / 1024) + " KiB";
}

} // namespace

Pacer::Pacer(const Sessions& initial, std::size_t frame, std::size_t unpaced)
    : frame_(frame), unpaced_(unpaced), target_(initial), step_(initial) {
    sent_.push_back(Sent{0, initial});
}

void Pacer::target(const Sessions& state) {
    target_ = state;
    dirty_ = true;
}

void Pacer::sent(std::uint64_t num, const Sessions& state) {
    sent_.push_back(Sent{num, state});
    dirty_ = true;
}

void Pacer::acknowledged(std::uint64_t num) {
    const bool known = std::any_of(sent_.begin(), sent_.end(), [&](const Sent& s) { return s.num == num; });
    if (!known) {
        return;
    }
    while (sent_.front().num < num) {
        sent_.pop_front();
        dirty_ = true;
    }
}

const Sessions& Pacer::step() {
    if (dirty_) {
        compute();
        dirty_ = false;
    }
    return step_;
}

std::string Pacer::problem() {
    step();
    if (problem_.empty()) {
        reported_.clear();
        return {};
    }
    if (problem_ == reported_) {
        return {};
    }
    reported_ = problem_;
    return problem_;
}

void Pacer::compute() {
    problem_.clear();
    if (queuedBytes(target_) <= unpaced_) {
        step_ = target_;
        return;
    }
    const bool runs = target_.format() >= kQueueRunFormat;
    const std::vector<SessionRef>& sessions = target_.sessions();
    const std::size_t n = sessions.size();

    // What every state mosh may diff from holds already of each queue: the prompts a diff to a prefix of that length
    // sends none of. Before format 7 a changed queue goes whole, so only a queue every one holds as it is costs nothing.
    std::vector<std::size_t> base(n);
    for (std::size_t i = 0; i < n; ++i) {
        const std::vector<std::string>& want = sessions[i]->queue;
        std::size_t held = want.size();
        for (const Sent& s : sent_) {
            const SessionView* had = s.state.find(sessions[i]->id);
            std::size_t covered = 0;
            if (had != nullptr && had->queue == want) {
                covered = want.size();
            } else if (had != nullptr && runs) {
                covered = queueRun(had->queue, want).keep;
            }
            held = std::min(held, covered);
        }
        base[i] = held;
    }

    // The longest diff of a step from any state mosh may diff from.
    auto worst = [&](const Sessions& x) {
        std::size_t w = 0;
        for (const Sent& s : sent_) {
            w = std::max(w, x.diff_from(s.state).size());
        }
        return w;
    };

    const Sessions least = withQueues(target_, base);
    const std::size_t rest = worst(least);
    if (rest > frame_) {
        problem_ = "the state for this window is " + kib(rest) + " with no queued prompt it lacks, past the " +
            kib(frame_) + " one frame carries: it is sent as it is, and the window cannot take it";
        step_ = least;
        return;
    }

    // The prompts after `base`, in session order and queue order, while `allowance` bytes hold them; then measured, and
    // taken again with less if the measure is past the frame (the cost per prompt is an upper bound, so it never is).
    std::size_t allowance = frame_ - rest;
    std::vector<std::size_t> keep = base;
    Sessions next = least;
    for (int attempt = 0; attempt < 4; ++attempt) {
        keep = base;
        std::size_t left = allowance;
        bool full = false;
        for (std::size_t i = 0; i < n && !full; ++i) {
            const std::vector<std::string>& want = sessions[i]->queue;
            if (keep[i] >= want.size()) {
                continue;
            }
            if (runs) {
                while (keep[i] < want.size() && promptCost(want[keep[i]]) <= left) {
                    left -= promptCost(want[keep[i]]);
                    ++keep[i];
                }
            } else {
                // A changed queue goes whole: its prefix costs every prompt in it.
                std::size_t k = 0;
                std::size_t bytes = 0;
                while (k < want.size() && bytes + promptCost(want[k]) <= left) {
                    bytes += promptCost(want[k]);
                    ++k;
                }
                keep[i] = std::max(keep[i], k);
                left -= std::min(left, bytes);
            }
            full = keep[i] < want.size();
        }
        next = withQueues(target_, keep);
        const std::size_t w = worst(next);
        if (w <= frame_) {
            break;
        }
        const std::size_t over = w - frame_ + 64 * 1024;
        allowance = allowance > over ? allowance - over : 0;
        next = least;
        keep = base;
    }
    step_ = next;

    for (std::size_t i = 0; i < n; ++i) {
        const std::vector<std::string>& want = sessions[i]->queue;
        if (keep[i] >= want.size()) {
            continue;
        }
        if (!runs) {
            std::size_t bytes = 0;
            for (const std::string& q : want) {
                bytes += q.size();
            }
            problem_ = "this window's link is format " + std::to_string(target_.format()) + ", which sends a queue "
                "whole in every diff: session " + std::to_string(sessions[i]->id) + "'s queue of " +
                std::to_string(want.size()) + " prompts (" + kib(bytes) + ") is past one frame, so the window shows "
                "its first " + std::to_string(keep[i]) + " (a window of format " + std::to_string(kQueueRunFormat) +
                " or later shows them all)";
            return;
        }
        if (step_ == least) {
            problem_ = "session " + std::to_string(sessions[i]->id) + "'s next queued prompt (" +
                kib(want[keep[i]].size()) + ") does not fit one frame beside the rest of this window's state (" +
                kib(rest) + "): the window's queue waits at " + std::to_string(keep[i]) + " of " +
                std::to_string(want.size()) + " prompts";
        }
        return;
    }
}

} // namespace nexus::sync
