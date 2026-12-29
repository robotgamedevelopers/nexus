#include "transcript_follower.h"

#include "prompt_outbox.h"

#include <algorithm>
#include <cstddef>
#include <iterator>
#include <string>
#include <utility>

namespace nexus::app::sync {
namespace {

// Whether the sealed entries are the ones there were: a reply that grows moves its head and adds a piece of text, and no
// entry record.
bool same_sealed(const TranscriptHead& was, const TranscriptHead& now) {
    return was.sealed_count == now.sealed_count && was.entries_rev == now.entries_rev && was.view == now.view;
}

bool read_tail(const WindowSync& sync, const TranscriptHead& head, TranscriptFollower::Change& out) {
    out.tail = head.tail;
    out.open_turn_id = head.open_turn_id;
    if (head.growth_pieces == 0) return true;
    return !out.tail.empty() && read_transcript_growth(sync, head, out.tail.back().text);
}

}  // namespace

bool TranscriptFollower::changed(const WindowSync& sync, const TranscriptHead& head, std::uint64_t first, Change& out) {
    const auto& was = *head_;
    if (was.view != head.view || first > first_ || head.sealed_count < was.sealed_count) return false;
    const auto session = head.session_id;
    const auto lowest = sync.lowest_entry_changed(session, changes_);
    if (!same_sealed(was, head) && lowest != 0 && lowest <= was.sealed_count) {
        // One of those read may be another now: from the lowest that changed on, each is looked at.
        const auto from = std::max(first_, lowest);
        auto i = static_cast<std::size_t>(std::lower_bound(sealed_.begin(), sealed_.end(), std::make_pair(from, std::uint64_t{0})) - sealed_.begin());
        for (std::uint64_t seq = from; seq <= was.sealed_count; ++seq) {
            ++compared_;
            const auto version = sync.record_version(kKindSessionTranscriptEntry, transcript_entry_key(session, seq));
            const bool read = i < sealed_.size() && sealed_[i].first == seq;
            if (version != (read ? sealed_[i].second : 0)) return false;
            if (read) ++i;
        }
        if (i != sealed_.size()) return false;
    }
    std::vector<std::pair<std::uint64_t, std::uint64_t>> before, after;
    const auto read = [&](std::uint64_t from, std::uint64_t to, auto& entries, auto& kept) {
        for (std::uint64_t seq = from; seq < to; ++seq) {
            const auto record = sync.get(kKindSessionTranscriptEntry, transcript_entry_key(session, seq));
            if (!record) continue;      // left out by the view
            SyncedTranscriptEntry entry;
            std::uint64_t of = 0;
            if (!decode_transcript_entry(store::ByteSpan(record->value.data(), record->value.size()), of, entry) ||
                of != session || entry.entry_seq != seq) {
                return false;
            }
            entries.push_back(std::move(entry));
            kept.emplace_back(seq, record->version);
            ++decoded_;
        }
        return true;
    };
    if (!read(first, first_, out.older, before) || !read(was.sealed_count + 1, head.sealed_count + 1, out.newer, after) ||
        !read_tail(sync, head, out)) {
        return false;
    }
    if (!before.empty()) sealed_.insert(sealed_.begin(), before.begin(), before.end());
    sealed_.insert(sealed_.end(), after.begin(), after.end());
    head_ = head;
    return true;
}

bool TranscriptFollower::whole(const WindowSync& sync, std::uint64_t session_id, const std::optional<TranscriptHead>& head, Change& out) {
    out = Change{};
    out.whole = true;
    if (!read_replicated_session_transcript(sync, session_id, out.open_turn_id, out.newer)) return false;
    head_.reset();
    sealed_.clear();
    (void)sync.lowest_entry_changed(session_id, changes_);
    if (!head || out.newer.size() < head->tail.size()) return true;
    const auto count = static_cast<std::ptrdiff_t>(out.newer.size() - head->tail.size());
    out.tail.assign(std::make_move_iterator(out.newer.begin() + count), std::make_move_iterator(out.newer.end()));
    out.newer.resize(static_cast<std::size_t>(count));
    for (const auto& entry : out.newer)
        sealed_.emplace_back(entry.entry_seq,
                             sync.record_version(kKindSessionTranscriptEntry, transcript_entry_key(session_id, entry.entry_seq)));
    decoded_ += out.newer.size();
    head_ = head;
    return true;
}

TranscriptFollower::Seen TranscriptFollower::look(const WindowSync& sync, std::uint64_t session_id, Change& out) {
    out = Change{};
    const std::string key = std::to_string(session_id);
    const std::uint64_t version = sync.record_version(kKindSessionTranscript, key);
    if (version == 0) {
        forget();
        return Seen::None;
    }
    // Older entries that come on request change no head: where the window starts is part of what was read.
    const std::uint64_t first = sync.history_first(session_id), snapshots = sync.snapshots_applied();
    if (version == version_ && first == first_ && snapshots == snapshots_) return Seen::Same;
    const auto record = sync.get(kKindSessionTranscript, key);
    if (!record) return Seen::Unread;
    std::optional<TranscriptHead> head(std::in_place);
    if (!decode_transcript_head(store::ByteSpan(record->value.data(), record->value.size()), *head)) head.reset();
    const bool goes_on = head && head_ && version_ != 0 && snapshots == snapshots_ && head->session_id == session_id;
    if (!(goes_on && changed(sync, *head, first, out)) && !whole(sync, session_id, head, out)) {
        changes_ = 0;       // what this look was told of has not been read
        return Seen::Unread;
    }
    version_ = version;
    first_ = first;
    snapshots_ = snapshots;
    return Seen::Changed;
}

}  // namespace nexus::app::sync
