// What changed in a session's transcript since it was last looked at, for a reader that keeps its own copy. A window looks
// again at every state it hears: a chunk of a growing reply, a new entry, a page of older ones (v1 asks for those until it
// has them all). Each costs itself here, however long the conversation is: 30 MB of one, decoded again at each of its 480
// pages, was gigabytes of work on the window's own thread.
#pragma once

#include "sync.h"
#include "transcript_log.h"

#include <cstdint>
#include <optional>
#include <utility>
#include <vector>

namespace nexus::app::sync {

class TranscriptFollower {
public:
    enum class Seen : std::uint8_t {
        None,       // the window holds no transcript of it
        Unread,     // it cannot be read: what the reader has stands, and it is tried again at the next look
        Same,
        Changed,
    };
    struct Change {
        bool whole = false;                             // `newer` is every sealed entry: the reader starts again
        std::vector<SyncedTranscriptEntry> older;       // go in front of those the reader has
        std::vector<SyncedTranscriptEntry> newer;       // go after the sealed ones it has
        std::vector<SyncedTranscriptEntry> tail;        // the unsealed ones, in place of those it has
        std::uint64_t open_turn_id = 0;
    };
    Seen look(const WindowSync& sync, std::uint64_t session_id, Change& out);
    // The next look is a whole one.
    void forget() { *this = TranscriptFollower{decoded_}; }
    // How many sealed entries were decoded, for a check.
    std::uint64_t decoded() const noexcept { return decoded_; }
    // And how many held ones were compared with what the window has now.
    std::uint64_t compared() const noexcept { return compared_; }

    TranscriptFollower() = default;

private:
    explicit TranscriptFollower(std::uint64_t decoded) : decoded_(decoded) {}
    bool changed(const WindowSync& sync, const TranscriptHead& head, std::uint64_t first, Change& out);
    bool whole(const WindowSync& sync, std::uint64_t session_id, const std::optional<TranscriptHead>& head, Change& out);

    // The record's version, the oldest entry the window held and the snapshots it had taken: one made for another view
    // (hide mode) has other entries at the same version.
    std::uint64_t version_ = 0, first_ = 0, snapshots_ = 0;
    std::optional<TranscriptHead> head_;                                // none for a transcript kept whole in one record
    std::vector<std::pair<std::uint64_t, std::uint64_t>> sealed_;       // each sealed entry's number and its record's version
    std::uint64_t changes_ = 0;     // WindowSync::lowest_entry_changed's count at the last look
    std::uint64_t decoded_ = 0, compared_ = 0;
};

}  // namespace nexus::app::sync
