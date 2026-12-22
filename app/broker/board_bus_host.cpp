// nexus application: BusBoardHost, the board's notes in the A9 bus and their files in the A2 store.
#include "app/broker/board_bus_host.h"

#include <algorithm>
#include <cctype>

#include "app/bus/addressing.h"
#include "app/bus/scheduler.h"
#include "app/store/schema.h"
#include "core/crypto/pq_sign.h"

namespace nexus::app::broker {
namespace {

// The record layout app/migration/handover.cpp writes for a v1 note's file: id, name, size, SHA-256 (hex), bytes.
const store::SchemaVersion kAttachmentSchema{1, 0, 1};

std::string sha256_hex_of(const std::string& bytes) {
    return ::nexus::core::crypto::sha256_hex(reinterpret_cast<const std::uint8_t*>(bytes.data()), bytes.size());
}

store::Bytes attachment_record(const std::string& id, const std::string& name, const std::string& bytes) {
    store::AdditiveRecordBuilder b(kAttachmentSchema);
    b.add_str(id).add_str(name).add_u64(bytes.size()).add_str(sha256_hex_of(bytes))
        .add_bytes(store::ByteSpan(reinterpret_cast<const std::uint8_t*>(bytes.data()), bytes.size()));
    return b.finish();
}

BoardNoteInfo info_of(const bus::BoardNote& n) {
    BoardNoteInfo i;
    i.id = n.id;
    i.author = n.author_ai;
    i.to = n.to_ai;
    i.posted_ms = n.posted_at_ms;
    i.text = n.text;
    for (const bus::NoteAttachment& f : n.files) i.files.push_back(BoardFileInfo{f.name, f.size_bytes});
    i.taken_by = n.taken_by;
    i.taken_ms = n.taken_at_ms;
    return i;
}

// The bus's refusals, in v1's words where v1 had one.
std::string refusal_text(const bus::Status& s) {
    if (s.code == "too_long") return "A note is at most 4000 characters.";
    if (s.code == "too_many_files") return "A note carries at most 20 files.";
    if (s.code == "attachments_too_large") return "The files come to over 50 MB, the most one note may carry.";
    if (s.code == "board_limit")
        return "You have 50 notes on the board, the most one AI may have; take one off (board take <id>) first.";
    if (s.code == "secret_detected") return "Nothing was posted: the note holds secret material; take it out first.";
    return s.message.empty() ? s.code : s.message;
}

}  // namespace

bool BusBoardHost::visible(const std::string& ai, std::vector<BoardNoteInfo>& out, std::string& why) {
    out.clear();
    bus::BusState st;
    if (const bus::Status s = bus_.snapshot_checked(st); !s.ok) {
        why = "The board could not be read (" + s.code + ").";
        return false;
    }
    for (const bus::BoardNote& n : st.board)
        if (bus::board_can_see(n, ai)) out.push_back(info_of(n));
    // Posting order. The bus orders by time, then by id as text, so of notes posted in one millisecond nb-...-10 came
    // before nb-...-2; here the id's epoch and then its number, as numbers, break the tie.
    std::stable_sort(out.begin(), out.end(), [](const BoardNoteInfo& a, const BoardNoteInfo& b) {
        if (a.posted_ms != b.posted_ms) return a.posted_ms < b.posted_ms;
        const auto split = [](const std::string& id, std::string& epoch, std::uint64_t& n) {
            const std::size_t dash = id.rfind('-');
            epoch = dash == std::string::npos ? std::string() : id.substr(0, dash);
            n = 0;
            if (dash != std::string::npos)
                for (std::size_t i = dash + 1; i < id.size() && std::isdigit(static_cast<unsigned char>(id[i])); ++i)
                    n = n * 10 + static_cast<std::uint64_t>(id[i] - '0');
        };
        std::string ea, eb;
        std::uint64_t na = 0, nb = 0;
        split(a.id, ea, na);
        split(b.id, eb, nb);
        return ea != eb ? ea < eb : na < nb;
    });
    return true;
}

bool BusBoardHost::is_ai(const std::string& name, std::string& canonical) {
    bus::BusState st;
    if (!bus_.snapshot_checked(st).ok) return false;
    const bus::AiEndpoint* a = bus::find_ai(st, name);
    if (a == nullptr || a->removed) return false;
    canonical = a->name;
    return true;
}

bool BusBoardHost::post(const std::string& ai, const std::string& to, const std::string& text,
                        const std::vector<BoardUpload>& files, std::string& id, std::string& why) {
    // The note and its files under the note's id commit in one store transaction (row 3.8 BUS-2): a refused commit
    // leaves neither, so "Nothing was posted" is what the board then says, and a note is never on the board without
    // its files. Only a bus kept in this same store can carry the files in its commit.
    bus::BusEngine::BoardCommit with_files;
    if (!files.empty()) {
        auto* same_store = dynamic_cast<BusStoreTransaction*>(&bus_.store_backend());
        if (same_store == nullptr || &same_store->bus_store() != &store_) {
            why = "Nothing was posted: this board cannot keep files.";
            return false;
        }
        with_files = [same_store, &files](std::uint64_t version, const bus::KeyedDelta& delta,
                                          const std::string& note_id) {
            return same_store->commit_keyed(version, delta, [&](store::Transaction& tx) {
                for (const BoardUpload& f : files)
                    if (auto st = tx.put(kAttachmentKind, note_id + "/" + f.name,
                                         attachment_record(note_id, f.name, f.bytes), kAttachmentSchema);
                        !st.is_ok())
                        return st;
                return store::Status::ok();
            });
        };
    }
    bus::BoardPostRequest req;
    req.author_ai = ai;
    req.to_ai = to;
    req.text = text;
    for (const BoardUpload& f : files)
        req.files.push_back(bus::NoteAttachment{f.name, {}, f.bytes.size(), sha256_hex_of(f.bytes)});
    const bus::BoardPostReceipt rc = bus_.board_post(req, with_files);
    if (!rc.status.ok) {
        // A failed or refused store write left nothing (the note and its files were one commit). An uncertain one may
        // be durable (bus::kStoreUncertain): the poster is told so, never that nothing was posted, so it does not post
        // the note a second time.
        if (rc.status.code == bus::kStoreUncertain)
            why = "It is not known whether the note was posted: the store could not confirm the write (" +
                  rc.status.message + "). Look at the board before posting it again.";
        else if (rc.status.code == bus::kStoreFailed || rc.status.code == "store_io")
            why = std::string("Nothing was posted: the store could not keep the note") +
                  (files.empty() ? "" : " and its files") + " (" + rc.status.message + ").";
        else
            why = refusal_text(rc.status);
        return false;
    }
    id = rc.id;
    return true;
}

bool BusBoardHost::file(const std::string& note_id, const std::string& name, std::string& bytes, std::string& why) {
    store::Record rec;
    if (!store_.get_into(kAttachmentKind, note_id + "/" + name, rec)) {
        why = "the board no longer holds it";
        return false;
    }
    store::SchemaVersion v;
    store::AdditiveRecordView view;
    if (!store::AdditiveRecordView::parse(store::ByteSpan(rec.value.data(), rec.value.size()), v, view).is_ok()) {
        why = "its record is unreadable";
        return false;
    }
    const auto size = view.u64(2);
    const auto sha = view.str(3);
    const auto data = view.bytes(4);
    if (!size || !sha || !data || *size != data->size()) {
        why = "its record is unreadable";
        return false;
    }
    bytes.assign(reinterpret_cast<const char*>(data->data()), data->size());
    if (sha256_hex_of(bytes) != *sha) {
        bytes.clear();
        why = "its bytes do not match their SHA-256";
        return false;
    }
    return true;
}

bool BusBoardHost::take(const std::string& ai, const std::string& note_id, std::string& why) {
    const bus::BoardTakeReceipt rc = bus_.board_take(ai, note_id);
    if (rc.status.ok) return true;
    if (!rc.already_taken_by.empty())
        why = note_id + " was already taken by " + rc.already_taken_by + " at " +
              board_utc_time(rc.already_taken_at_ms) + ".";
    else if (rc.status.code == "not_found" || rc.status.code == "forbidden")
        why = "No note " + note_id + " on your board (nexus_bus_status board lists it).";
    else
        why = refusal_text(rc.status);
    return false;
}

void BusBoardHost::drop_files(const std::string& note_id) {
    const std::vector<store::Record> recs = store_.list(kAttachmentKind, note_id + "/");
    if (recs.empty()) return;
    (void)store_.transact([&](store::Transaction& tx) {
        for (const store::Record& r : recs) (void)tx.erase(kAttachmentKind, r.key);
        return store::Status::ok();
    });
}

}  // namespace nexus::app::broker
