#include "transcript_log.h"

#include "../common/peer_question.h"

#include <algorithm>

namespace nexus::app::sync {
namespace {

constexpr std::uint8_t kFlagSealed = 1u << 0;
constexpr std::uint8_t kFlagContinues = 1u << 1;
constexpr std::uint8_t kFlagPeer = 1u << 2;
constexpr std::uint8_t kEntryFlagsKnown = kFlagSealed | kFlagContinues | kFlagPeer | kTranscriptEntryFoldShown |
                                          kTranscriptEntryAnswer | kTranscriptEntryCompaction | kTranscriptEntryPlaces;
// An entry body: seq(8) turn(8) kind(1) flags(1) text length(4).
constexpr std::size_t kEntryBodyMinBytes = 22u;

std::uint8_t entry_flags(const SyncedTranscriptEntry& e, bool fold_shown) {
    std::uint8_t flags = 0;
    if (e.sealed) flags |= kFlagSealed;
    if (e.continues) flags |= kFlagContinues;
    if (e.peer) flags |= kFlagPeer;
    if (fold_shown) flags |= kTranscriptEntryFoldShown;
    if (e.answer) flags |= kTranscriptEntryAnswer;
    if (e.compaction) flags |= kTranscriptEntryCompaction;
    if (e.detail_start != 0 || e.account_email_end != 0) flags |= kTranscriptEntryPlaces;
    return flags;
}

void write_body(store::Writer& w, const SyncedTranscriptEntry& e, bool fold_shown) {
    w.u64(e.entry_seq);
    w.u64(e.turn_id);
    w.u8(static_cast<std::uint8_t>(e.kind));
    w.u8(entry_flags(e, fold_shown));
    w.str(e.text);
    if (e.detail_start != 0 || e.account_email_end != 0) {
        w.u32(e.detail_start);
        w.u32(e.account_email_end);
    }
}

bool read_body(store::Reader& r, SyncedTranscriptEntry& e, bool& fold_shown) {
    e.entry_seq = r.u64();
    e.turn_id = r.u64();
    const std::uint8_t kind = r.u8();
    const std::uint8_t flags = r.u8();
    e.text = r.str();
    if (!r.ok() || kind > static_cast<std::uint8_t>(SyncedTranscriptKind::Bus) || (flags & ~kEntryFlagsKnown) != 0) {
        return false;
    }
    e.detail_start = (flags & kTranscriptEntryPlaces) != 0 ? r.u32() : 0u;
    e.account_email_end = (flags & kTranscriptEntryPlaces) != 0 ? r.u32() : 0u;
    if (!r.ok() || e.detail_start > e.text.size() || e.account_email_end > e.text.size()) return false;
    e.answer = (flags & kTranscriptEntryAnswer) != 0;
    e.compaction = (flags & kTranscriptEntryCompaction) != 0;
    e.kind = static_cast<SyncedTranscriptKind>(kind);
    e.sealed = (flags & kFlagSealed) != 0;
    e.continues = (flags & kFlagContinues) != 0;
    e.peer = (flags & kFlagPeer) != 0;
    fold_shown = (flags & kTranscriptEntryFoldShown) != 0;
    return true;
}

// b_sealed stands for b.sealed: the publisher's entries are sealed by their place, whatever they say.
bool same_entry(const SyncedTranscriptEntry& a, bool a_fold, const SyncedTranscriptEntry& b, bool b_fold,
                bool b_sealed) {
    return a_fold == b_fold && a.turn_id == b.turn_id && a.kind == b.kind && a.continues == b.continues &&
           a.peer == b.peer && a.sealed == b_sealed && a.answer == b.answer && a.compaction == b.compaction &&
           a.detail_start == b.detail_start && a.account_email_end == b.account_email_end && a.text == b.text;
}

}  // namespace

// v1 src/peer_talk.cpp peerShown: a question of the AI's in a peer turn is shown when a message, or anything that is no
// peer talk, comes after it, or when nothing does and its turn is over.
bool fold_shows_peer_reply(const SyncedTranscriptEntry& e, const SyncedTranscriptEntry* next,
                           std::uint64_t open_turn) {
    if (!e.peer || e.kind != SyncedTranscriptKind::Ai || !peer_question(e.text)) return false;
    if (next == nullptr) return e.turn_id != open_turn;
    return next->kind == SyncedTranscriptKind::Bus || !next->peer || next->turn_id != e.turn_id;
}

bool transcript_visible_in(TranscriptView view, const SyncedTranscriptEntry& e, bool fold_shown) {
    if (view == TranscriptView::Full) return true;
    if (e.kind == SyncedTranscriptKind::Bus) return false;
    if (!e.peer) return true;
    if (e.kind == SyncedTranscriptKind::Person) return false;  // another AI's prompt
    if (view == TranscriptView::HideBus) return true;
    return e.kind == SyncedTranscriptKind::Ai ? fold_shown : e.kind != SyncedTranscriptKind::Tool;
}

std::string transcript_entry_prefix(std::uint64_t session_id) {
    return std::to_string(session_id) + "/";
}

std::string transcript_entry_key(std::uint64_t session_id, std::uint64_t entry_seq) {
    // Sixteen lower-case hex digits: the keys sort as the positions do.
    static constexpr char kHex[] = "0123456789abcdef";
    std::string key = transcript_entry_prefix(session_id);
    for (int shift = 60; shift >= 0; shift -= 4) {
        key.push_back(kHex[(entry_seq >> static_cast<unsigned>(shift)) & 0xFu]);
    }
    return key;
}

bool TranscriptHead::operator==(const TranscriptHead& o) const noexcept {
    if (session_id != o.session_id || open_turn_id != o.open_turn_id || sealed_count != o.sealed_count ||
        entries_rev != o.entries_rev || view != o.view || reply_turn != o.reply_turn || reply_from != o.reply_from ||
        reply_to != o.reply_to || tail.size() != o.tail.size()) {
        return false;
    }
    for (std::size_t i = 0; i < tail.size(); ++i) {
        if (tail[i].entry_seq != o.tail[i].entry_seq ||
            !same_entry(tail[i], false, o.tail[i], false, o.tail[i].sealed)) {
            return false;
        }
    }
    return true;
}

store::Bytes encode_transcript_head(const TranscriptHead& head) {
    store::Writer w;
    w.u8(kTranscriptHeadFormat);
    w.u64(head.session_id);
    w.u64(head.open_turn_id);
    w.u64(head.sealed_count);
    w.u64(head.entries_rev);
    w.u8(head.view);
    w.u64(head.reply_turn);
    w.u64(head.reply_from);
    w.u64(head.reply_to);
    w.u32(static_cast<std::uint32_t>(head.tail.size()));
    for (const auto& e : head.tail) write_body(w, e, false);
    return w.take();
}

bool decode_transcript_head(store::ByteSpan data, TranscriptHead& out) {
    store::Reader r(data);
    if (r.u8() != kTranscriptHeadFormat) return false;
    TranscriptHead head;
    head.session_id = r.u64();
    head.open_turn_id = r.u64();
    head.sealed_count = r.u64();
    head.entries_rev = r.u64();
    head.view = r.u8();
    head.reply_turn = r.u64();
    head.reply_from = r.u64();
    head.reply_to = r.u64();
    const std::uint32_t count = r.u32();
    if (!r.ok() || count > r.remaining() / kEntryBodyMinBytes) return false;
    head.tail.reserve(count);
    for (std::uint32_t i = 0; i < count; ++i) {
        SyncedTranscriptEntry e;
        bool fold = false;
        if (!read_body(r, e, fold) || fold) return false;
        head.tail.push_back(std::move(e));
    }
    if (!r.done() || head.reply_from > head.reply_to || head.reply_to > head.sealed_count ||
        head.view > static_cast<std::uint8_t>(TranscriptView::FoldPeers)) {
        return false;
    }
    out = std::move(head);
    return true;
}

std::uint8_t transcript_head_format(store::ByteSpan data) noexcept {
    if (data.empty()) return 0;
    const std::uint8_t f = data[0];
    return (f == kTranscriptHeadLegacyFormat || f == kTranscriptHeadFormat) ? f : 0;
}

store::Bytes encode_transcript_entry(std::uint64_t session_id, const SyncedTranscriptEntry& e, bool fold_shown) {
    store::Writer w;
    w.u8(kTranscriptEntryFormat);
    w.u64(session_id);
    write_body(w, e, fold_shown);
    return w.take();
}

bool decode_transcript_entry(store::ByteSpan data, std::uint64_t& out_session_id, SyncedTranscriptEntry& out,
                             bool* out_fold_shown) {
    store::Reader r(data);
    if (r.u8() != kTranscriptEntryFormat) return false;
    const std::uint64_t sid = r.u64();
    SyncedTranscriptEntry e;
    bool fold = false;
    if (!read_body(r, e, fold) || !r.done() || !e.sealed || e.entry_seq == 0) return false;
    out_session_id = sid;
    out = std::move(e);
    if (out_fold_shown) *out_fold_shown = fold;
    return true;
}

bool transcript_entry_visible(TranscriptView view, store::ByteSpan entry_record) {
    if (view == TranscriptView::Full) return true;
    std::uint64_t sid = 0;
    SyncedTranscriptEntry e;
    bool fold = false;
    // A record that does not decode is not shown to a filtered view.
    return decode_transcript_entry(entry_record, sid, e, &fold) && transcript_visible_in(view, e, fold);
}

bool project_transcript_head(TranscriptView view, bool text_only, store::Bytes& value,
                             const TranscriptEntryAt& entry_at) {
    if (!text_only && view == TranscriptView::Full) return true;
    TranscriptHead head;
    if (!decode_transcript_head(store::ByteSpan(value.data(), value.size()), head)) return false;
    if (text_only) {
        // The sealed replies of the last finished person turn, in head format 1, as before this
        // layout: the listener never gets prompts, growing text, notices or another AI's turn.
        std::vector<SyncedTranscriptEntry> kept;
        if (head.reply_turn != 0 && head.reply_from != 0 && entry_at) {
            for (std::uint64_t seq = head.reply_from; seq <= head.reply_to; ++seq) {
                const auto rec = entry_at(seq);
                if (!rec) continue;
                std::uint64_t sid = 0;
                SyncedTranscriptEntry e;
                if (!decode_transcript_entry(store::ByteSpan(rec->data(), rec->size()), sid, e)) return false;
                if (sid != head.session_id || e.entry_seq != seq) return false;
                if (e.turn_id == head.reply_turn && !e.peer && e.kind == SyncedTranscriptKind::Ai) {
                    kept.push_back(std::move(e));
                }
            }
        }
        value = encode_synced_transcript(head.session_id, head.open_turn_id, kept);
        return true;
    }
    std::vector<SyncedTranscriptEntry> tail;
    for (std::size_t i = 0; i < head.tail.size(); ++i) {
        const auto& e = head.tail[i];
        const auto* next = i + 1 < head.tail.size() ? &head.tail[i + 1] : nullptr;
        const bool fold = e.sealed && fold_shows_peer_reply(e, next, head.open_turn_id);
        if (transcript_visible_in(view, e, fold)) tail.push_back(e);
    }
    head.tail = std::move(tail);
    head.view = static_cast<std::uint8_t>(view);
    value = encode_transcript_head(head);
    return true;
}

bool TranscriptLog::load(const store::Store& store, std::uint64_t session_id, Known& out,
                         std::vector<std::string>& stray) const {
    out = Known{};
    stray.clear();
    const auto head_rec = store.get(kKindSessionTranscript, std::to_string(session_id));
    auto listed = store.list(kKindSessionTranscriptEntry, transcript_entry_prefix(session_id));
    if (!head_rec.has_value()) {
        for (auto& rec : listed) stray.push_back(std::move(rec.key));
        return true;
    }
    out.head_version = head_rec->version;
    out.head = head_rec->value;
    TranscriptHead head;
    const store::ByteSpan head_bytes(head_rec->value.data(), head_rec->value.size());
    bool whole = decode_transcript_head(head_bytes, head) && head.session_id == session_id &&
                 listed.size() == head.sealed_count;
    if (whole) {
        out.entries_rev = head.entries_rev;
        out.entries.reserve(listed.size());
        for (std::size_t i = 0; i < listed.size() && whole; ++i) {
            Entry entry;
            std::uint64_t sid = 0;
            whole = decode_transcript_entry(store::ByteSpan(listed[i].value.data(), listed[i].value.size()), sid,
                                            entry.e, &entry.fold_shown) &&
                    sid == session_id && entry.e.entry_seq == i + 1 &&
                    listed[i].key == transcript_entry_key(session_id, i + 1);
            out.entries.push_back(std::move(entry));
        }
    }
    if (!whole) {
        // A legacy whole record (format 1), or entry records that do not line up with their head:
        // nothing stored is trusted, every position is written again and every other key erased.
        out.entries.clear();
        if (transcript_head_format(head_bytes) == kTranscriptHeadFormat) out.entries_rev = head.entries_rev;
        for (auto& rec : listed) stray.push_back(std::move(rec.key));
    }
    return whole;
}

store::Status TranscriptLog::plan(const store::Store& store, std::uint64_t session_id, std::uint64_t open_turn_id,
                                  const std::vector<SyncedTranscriptEntry>& sealed,
                                  const std::vector<SyncedTranscriptEntry>& tail, TranscriptWrites& out) {
    out = TranscriptWrites{};
    if (session_id == 0) return store::Status::refused("transcript log: session id 0");
    std::lock_guard<std::mutex> g(mu_);
    planned_.erase(session_id);

    // What the store holds: the memory of it if the head is the one this log last wrote.
    std::vector<std::string> stray;
    const auto head_rec = store.get(kKindSessionTranscript, std::to_string(session_id));
    out.expected_head_version = head_rec.has_value() ? head_rec->version : 0;
    auto known_it = known_.find(session_id);
    const bool fresh = known_it != known_.end() && head_rec.has_value() &&
                       head_rec->version == known_it->second.head_version && head_rec->value == known_it->second.head;
    if (!fresh) {
        Known loaded;
        (void)load(store, session_id, loaded, stray);
        known_it = known_.insert_or_assign(session_id, std::move(loaded)).first;
    }
    const Known& cur = known_it->second;

    const std::size_t n = sealed.size();
    Planned next;
    next.length = n;
    next.entries_rev = cur.entries_rev;
    std::vector<std::string> put_keys;
    TranscriptHead head;
    head.session_id = session_id;
    head.open_turn_id = open_turn_id;
    head.sealed_count = n;

    // The last finished person turn, and its sealed replies' range, for a text listener.
    auto person_turn = [open_turn_id](const SyncedTranscriptEntry& e) {
        return e.turn_id != open_turn_id && !e.peer && e.kind == SyncedTranscriptKind::Person;
    };
    for (const auto& e : sealed) {
        if (person_turn(e)) head.reply_turn = e.turn_id;
    }
    for (const auto& e : tail) {
        if (person_turn(e)) head.reply_turn = e.turn_id;
    }

    for (std::size_t i = 0; i < n; ++i) {
        const SyncedTranscriptEntry& src = sealed[i];
        const SyncedTranscriptEntry* after = nullptr;
        if (i + 1 < n) after = &sealed[i + 1];
        else if (!tail.empty()) after = &tail.front();
        const bool fold = fold_shows_peer_reply(src, after, open_turn_id);
        if (head.reply_turn != 0 && src.turn_id == head.reply_turn && !src.peer &&
            src.kind == SyncedTranscriptKind::Ai) {
            if (head.reply_from == 0) head.reply_from = i + 1;
            head.reply_to = i + 1;
        }
        // Compared in place: an unchanged entry is neither copied nor encoded.
        if (i < cur.entries.size() && same_entry(cur.entries[i].e, cur.entries[i].fold_shown, src, fold, true)) {
            continue;
        }
        Entry want;
        want.e = src;
        want.e.entry_seq = i + 1;
        want.e.sealed = true;
        want.fold_shown = fold;
        std::string key = transcript_entry_key(session_id, i + 1);
        out.puts.emplace_back(key, encode_transcript_entry(session_id, want.e, want.fold_shown));
        if (!stray.empty()) put_keys.push_back(std::move(key));
        next.changed.emplace_back(i, std::move(want));
    }
    for (std::size_t i = n; i < cur.entries.size(); ++i) out.erases.push_back(transcript_entry_key(session_id, i + 1));
    std::sort(put_keys.begin(), put_keys.end());
    for (auto& key : stray) {
        if (!std::binary_search(put_keys.begin(), put_keys.end(), key)) out.erases.push_back(std::move(key));
    }
    if (!out.puts.empty() || !out.erases.empty()) ++next.entries_rev;

    head.entries_rev = next.entries_rev;
    head.tail.reserve(tail.size());
    for (std::size_t i = 0; i < tail.size(); ++i) {
        SyncedTranscriptEntry e = tail[i];
        e.entry_seq = n + 1 + i;
        head.tail.push_back(std::move(e));
    }
    next.head = encode_transcript_head(head);
    if (!head_rec.has_value() || head_rec->value != next.head) out.head = next.head;
    planned_.insert_or_assign(session_id, std::move(next));
    return store::Status::ok();
}

store::Status TranscriptLog::stage(store::Transaction& tx, std::uint64_t session_id, const TranscriptWrites& writes) {
    // The head this plan was made against is still the store's at commit, or nothing is written.
    store::Status held = tx.expect_version(kKindSessionTranscript, std::to_string(session_id),
                                           writes.expected_head_version);
    if (!held.is_ok()) return held;
    for (const auto& [key, value] : writes.puts) {
        store::Status st = tx.put(kKindSessionTranscriptEntry, key, value);
        if (!st.is_ok()) return st;
    }
    for (const auto& key : writes.erases) {
        store::Status st = tx.erase(kKindSessionTranscriptEntry, key);
        if (!st.is_ok()) return st;
    }
    if (writes.head) return tx.put(kKindSessionTranscript, std::to_string(session_id), *writes.head);
    return store::Status::ok();
}

void TranscriptLog::settle(const store::Store& store, std::uint64_t session_id, bool committed) {
    std::lock_guard<std::mutex> g(mu_);
    auto planned = planned_.find(session_id);
    auto known = known_.find(session_id);
    if (!committed || planned == planned_.end() || known == known_.end()) {
        known_.erase(session_id);
        if (planned != planned_.end()) planned_.erase(planned);
        return;
    }
    Known& k = known->second;
    Planned& p = planned->second;
    k.entries.resize(p.length);
    for (auto& [i, entry] : p.changed) k.entries[i] = std::move(entry);
    k.entries_rev = p.entries_rev;
    k.head = std::move(p.head);
    planned_.erase(planned);
    const auto head_rec = store.get(kKindSessionTranscript, std::to_string(session_id));
    if (head_rec.has_value() && head_rec->value == k.head) {
        k.head_version = head_rec->version;
    } else {
        known_.erase(known);  // not what was planned: read it again next time
    }
}

void TranscriptLog::clear() {
    std::lock_guard<std::mutex> g(mu_);
    known_.clear();
    planned_.clear();
}

}  // namespace nexus::app::sync
