// A session's transcript in the store, kept as an append-only log (roadmap row 3.7).
//
// Layout (head format 2):
//   session_transcript       / "<sid>"                   the head: the open turn, how many sealed entries
//                                                         there are (N), a revision that moves whenever an
//                                                         entry record changes, the view it was projected
//                                                         for, the last finished person
//                                                         turn's reply range, and the unsealed tail (the
//                                                         reply still being written).
//   session_transcript_entry / "<sid>/<16 hex digits>"   one sealed entry each, positions 1..N.
//
// Adding a line writes one entry record and the head; a token of a growing reply writes the head
// alone. An earlier entry that changes (a redaction finishing an earlier reply, a notice put in
// before it) rewrites that position only; a shorter transcript erases the positions past its end.
// Sync carries records, so a window gets the same small change, and a window that reconnects
// catches up from its applied position (ServerSync::send_delta_range) with nothing resent whole.
//
// The rule every writer keeps: a transaction that puts or erases an entry record also puts the
// head, whose revision moves. A window compares heads to know its transcript changed, and the
// publisher's memory is checked against the head's record version, so an entry written without its
// head would be seen by neither.
//
// Head format 1 (a whole transcript in one record) is what a store written before this layout
// holds. Readers read both; the first publish of such a session rewrites it in format 2, from the
// driver's transcript, in one transaction. Models: app/sync/models/AppTranscript.tla.
#pragma once

#include "sync.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace nexus::app::sync {

inline constexpr const char* kKindSessionTranscriptEntry = "session_transcript_entry";
inline constexpr std::uint8_t kTranscriptHeadLegacyFormat = 1u;  // encode_synced_transcript
inline constexpr std::uint8_t kTranscriptHeadFormat = 2u;
inline constexpr std::uint8_t kTranscriptEntryFormat = 1u;

// Entry flag bit 3 (bits 0..2 are sealed, continues and peer, as in encode_synced_transcript):
// FoldPeers shows this peer reply (a question that ends a peer turn: fold_shows_peer_reply).
// It is derived when the entry is published, so each entry record is judged on its own at the sync
// boundary.
inline constexpr std::uint8_t kTranscriptEntryFoldShown = 1u << 3;

// Bits 4 and 5: the notice's answer and compaction marks. Bit 6: detail_start and account_email_end follow the text, four
// bytes each. A record with none of them reads as it did before they were added.
inline constexpr std::uint8_t kTranscriptEntryAnswer = 1u << 4;
inline constexpr std::uint8_t kTranscriptEntryCompaction = 1u << 5;
inline constexpr std::uint8_t kTranscriptEntryPlaces = 1u << 6;

[[nodiscard]] std::string transcript_entry_prefix(std::uint64_t session_id);
[[nodiscard]] std::string transcript_entry_key(std::uint64_t session_id, std::uint64_t entry_seq);

struct TranscriptHead {
    std::uint64_t session_id = 0;
    std::uint64_t open_turn_id = 0;
    std::uint64_t sealed_count = 0;   // entries 1..sealed_count are entry records
    std::uint64_t entries_rev = 0;    // moves in every transaction that changes an entry record
    // The view the head was projected for (TranscriptView; the store holds Full). A window that
    // changes view gets other entry records under the same head, so the head says which it is.
    std::uint8_t view = 0;
    std::uint64_t reply_turn = 0;     // the last finished person turn (0: none)
    std::uint64_t reply_from = 0;     // its first and last non-peer AI entry (0: none)
    std::uint64_t reply_to = 0;
    std::vector<SyncedTranscriptEntry> tail;  // unsealed, after the sealed entries

    bool operator==(const TranscriptHead& o) const noexcept;
};

[[nodiscard]] store::Bytes encode_transcript_head(const TranscriptHead& head);
[[nodiscard]] bool decode_transcript_head(store::ByteSpan data, TranscriptHead& out);
// The head's format byte (1 legacy whole, 2 this layout), or 0 for an empty or unknown value.
[[nodiscard]] std::uint8_t transcript_head_format(store::ByteSpan data) noexcept;

[[nodiscard]] store::Bytes encode_transcript_entry(std::uint64_t session_id, const SyncedTranscriptEntry& e,
                                                   bool fold_shown);
[[nodiscard]] bool decode_transcript_entry(store::ByteSpan data, std::uint64_t& out_session_id,
                                           SyncedTranscriptEntry& out, bool* out_fold_shown = nullptr);

// The record-level view rules, the same as the whole-record projection in server_sync.cpp:
// HideBus drops other AIs' messages; FoldPeers also drops the AI's replies to them, except a question that
// ends one, and its tool lines there. Full shows everything. Whether hide mode shows a tool line of the person's own
// turn is the window's choice.
[[nodiscard]] bool fold_shows_peer_reply(const SyncedTranscriptEntry& e, const SyncedTranscriptEntry* next,
                                         std::uint64_t open_turn);
[[nodiscard]] bool transcript_visible_in(TranscriptView view, const SyncedTranscriptEntry& e, bool fold_shown);
[[nodiscard]] bool transcript_entry_visible(TranscriptView view, store::ByteSpan entry_record);

// Project a format-2 head for a view: the tail is filtered by the same rules. text_only (a text
// listener scoped to one conversation) is answered in head format 1 with the sealed replies of the
// last finished person turn, read through entry_at (the entry record at a position, if any).
using TranscriptEntryAt = std::function<std::optional<store::Bytes>(std::uint64_t entry_seq)>;
[[nodiscard]] bool project_transcript_head(TranscriptView view, bool text_only, store::Bytes& value,
                                           const TranscriptEntryAt& entry_at);

// Assemble a session's transcript from a record source (store::Store or WindowSync): head format 1
// as it is, head format 2 as its entry records in position order, then its tail. A source whose
// entries were filtered for a view has gaps; the order is still checked. False when there is no
// head or a record does not decode or belongs elsewhere.
template <class Source>
bool read_session_transcript(const Source& src, std::uint64_t session_id, std::uint64_t& out_open_turn_id,
                             std::vector<SyncedTranscriptEntry>& out_entries) {
    const auto head_rec = src.get(kKindSessionTranscript, std::to_string(session_id));
    if (!head_rec.has_value()) return false;
    const store::ByteSpan head_bytes(head_rec->value.data(), head_rec->value.size());
    if (transcript_head_format(head_bytes) == kTranscriptHeadLegacyFormat) {
        std::uint64_t parsed = 0;
        return decode_synced_transcript(head_bytes, parsed, out_open_turn_id, out_entries) && parsed == session_id;
    }
    TranscriptHead head;
    if (!decode_transcript_head(head_bytes, head) || head.session_id != session_id) return false;
    std::vector<SyncedTranscriptEntry> entries;
    std::uint64_t prev = 0;
    for (const auto& rec : src.list(kKindSessionTranscriptEntry, transcript_entry_prefix(session_id))) {
        SyncedTranscriptEntry e;
        std::uint64_t parsed = 0;
        if (!decode_transcript_entry(store::ByteSpan(rec.value.data(), rec.value.size()), parsed, e)) return false;
        if (parsed != session_id || e.entry_seq <= prev || e.entry_seq > head.sealed_count ||
            rec.key != transcript_entry_key(session_id, e.entry_seq)) {
            return false;
        }
        prev = e.entry_seq;
        entries.push_back(std::move(e));
    }
    for (const auto& e : head.tail) {
        if (e.entry_seq <= prev) return false;
        prev = e.entry_seq;
        entries.push_back(e);
    }
    out_open_turn_id = head.open_turn_id;
    out_entries = std::move(entries);
    return true;
}

// Every stored byte of a session's transcript as one record: the head's value followed by each
// entry record's, for checks that a word never reaches the store or a window. nullopt with no head.
template <class Source>
std::optional<store::Record> whole_transcript_record(const Source& src, const std::string& session_key) {
    auto out = src.get(kKindSessionTranscript, session_key);
    if (!out.has_value()) return out;
    for (const auto& rec : src.list(kKindSessionTranscriptEntry, session_key + "/")) {
        out->value.insert(out->value.end(), rec.value.begin(), rec.value.end());
    }
    return out;
}

// What the publisher writes for one session: entry puts and erases, and the head when it changed.
// The plan was made against the head at expected_head_version (0: no head); stage() makes that a
// precondition of the transaction, so a head written between plan and commit fails the commit
// instead of being overwritten by a plan made against older records.
struct TranscriptWrites {
    std::uint64_t expected_head_version = 0;
    std::vector<std::pair<std::string, store::Bytes>> puts;
    std::vector<std::string> erases;
    std::optional<store::Bytes> head;
    bool empty() const noexcept { return puts.empty() && erases.empty() && !head.has_value(); }
};

// The publisher's memory of what each session's transcript records hold, so a publish compares the
// driver's transcript with it instead of reading every entry back. It is checked against the
// head's record version on every publish and read again from the store when they differ (another
// writer, a failed commit, a reopened store). Its mutex guards its own maps; plan, the transaction
// and settle for one session are the caller's sequence (the engine's one loop).
class TranscriptLog {
public:
    // The writes that make the stored transcript of `session_id` equal `sealed` (entries 1..N, in
    // order) followed by `tail` (unsealed), with `open_turn_id` open. Nothing is written here.
    [[nodiscard]] store::Status plan(const store::Store& store, std::uint64_t session_id,
                                     std::uint64_t open_turn_id,
                                     const std::vector<SyncedTranscriptEntry>& sealed,
                                     const std::vector<SyncedTranscriptEntry>& tail, TranscriptWrites& out);
    // Stage planned writes in a transaction.
    [[nodiscard]] static store::Status stage(store::Transaction& tx, std::uint64_t session_id,
                                             const TranscriptWrites& writes);
    // After the transaction: on success the planned state is what the store holds; on failure the
    // memory of this session is dropped and read again next time.
    void settle(const store::Store& store, std::uint64_t session_id, bool committed);
    void clear();

private:
    struct Entry {
        SyncedTranscriptEntry e;
        bool fold_shown = false;
    };
    struct Known {
        std::uint64_t head_version = 0;
        store::Bytes head;
        std::uint64_t entries_rev = 0;
        std::vector<Entry> entries;
    };
    struct Planned {
        std::size_t length = 0;
        std::uint64_t entries_rev = 0;
        store::Bytes head;
        std::vector<std::pair<std::size_t, Entry>> changed;  // index (position - 1), new entry
    };
    bool load(const store::Store& store, std::uint64_t session_id, Known& out, std::vector<std::string>& stray) const;

    mutable std::mutex mu_;
    std::map<std::uint64_t, Known> known_;
    std::map<std::uint64_t, Planned> planned_;
};

}  // namespace nexus::app::sync
