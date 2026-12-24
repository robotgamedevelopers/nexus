// nexus application: BusBoardHost, the board's notes in the A9 bus and their files beside the store.
#include "app/broker/board_bus_host.h"

#include <algorithm>
#include <cctype>
#include <map>
#include <set>

#include "app/bus/addressing.h"
#include "app/bus/scheduler.h"
#include "app/store/schema.h"
#include "core/crypto/pq_sign.h"

namespace nexus::app::broker {
namespace {

// The file's place in BoardFiles: what the note's record says, or the store record's key for a note written before it
// said one.
std::string place_of(const bus::BoardNote& n, const bus::NoteAttachment& f) {
    return BoardFiles::place_ok(f.content_id) ? f.content_id : n.id + "/" + f.name;
}

// A "bus.board_attachment" record (importer_board.cpp): id, name, size, SHA-256 (hex), bytes.
bool read_attachment(const store::Record& rec, std::string& bytes, std::string& sha) {
    store::SchemaVersion v;
    store::AdditiveRecordView view;
    if (!store::AdditiveRecordView::parse(store::ByteSpan(rec.value.data(), rec.value.size()), v, view).is_ok())
        return false;
    const auto size = view.u64(2);
    const auto want = view.str(3);
    const auto data = view.bytes(4);
    if (!size || !want || !data || *size != data->size()) return false;
    bytes.assign(reinterpret_cast<const char*>(data->data()), data->size());
    sha = ::nexus::core::crypto::sha256_hex(data->data(), data->size());
    return sha == *want;
}

BoardNoteInfo info_of(const bus::BoardNote& n) {
    BoardNoteInfo i;
    i.id = n.id;
    i.author = n.author_ai;
    i.to = n.to_ai;
    i.posted_ms = n.posted_at_ms;
    i.text = n.text;
    for (const bus::NoteAttachment& f : n.files) 
        i.files.push_back(BoardFileInfo{f.name, f.size_bytes, f.sha256_hex, place_of(n, f)});
    i.taken_by = n.taken_by;
    i.taken_ms = n.taken_at_ms;
    return i;
}

// The bus's refusals, in v1's words where v1 had one.
std::string refusal_text(const bus::Status& s) {
    if (s.code == "too_long") return "A note is at most 4000 characters.";
    if (s.code == "too_many_files") return "A note carries at most 20 files.";
    if (s.code == "attachments_too_large") return "The files come to over 50 MB, the most one note may carry.";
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

bool BusBoardHost::open_files(const std::string& root, std::string& why) {
    files_ = BoardFiles::open(root, why);
    if (files_ == nullptr) return false;
    bus::BusState st;
    if (const bus::Status s = bus_.snapshot_checked(st); !s.ok) {
        why = "the board could not be read (" + s.code + "), so its files are left as they are";
        return true;
    }
    std::set<std::string> places;
    for (const bus::BoardNote& n : st.board)
        for (const bus::NoteAttachment& f : n.files) places.insert(place_of(n, f));
    // Out of the store: each written whole and synced first, so a cut between leaves it in both, and is done again.
    for (const store::Record& rec : store_.list(kAttachmentKind)) {
        std::string bytes, sha, reason = "its record is unreadable";
        if (places.count(rec.key) != 0 && (!read_attachment(rec, bytes, sha) || !files_->put(rec.key, bytes, sha, reason))) {
            why = "a file of the note " + rec.key.substr(0, rec.key.find('/')) + " stays in the store: " + reason;
            continue;
        }
        (void)store_.transact([&](store::Transaction& tx) { return tx.erase(kAttachmentKind, rec.key); });
    }
    // A note set aside (a newer build's, or damaged) may name files too, and cannot say which: nothing is swept then.
    const bool aside = std::any_of(st.quarantined.begin(), st.quarantined.end(),
                                   [](const bus::QuarantinedRecord& q) { return q.kind == "board"; });
    if (!aside) (void)files_->sweep(places);
    return true;
}

bool BusBoardHost::may_post(const std::string& ai, const std::string& to, const std::string& text, std::string& why) {
    bus::BusState st;
    bus::Status s = bus_.snapshot_checked(st);
    if (s.ok) s = bus::post_board_note(st, bus::BoardPostRequest{ai, to, text, {}}, 0).status;
    if (!s.ok) why = refusal_text(s);
    return s.ok;
}

bool BusBoardHost::post(const std::string& ai, const std::string& to, const std::string& text,
                        const std::vector<BoardFileInfo>& files, BoardFiles::Stage* stage, std::string& id,
                        std::string& why) {
    bus::BoardPostRequest req;
    req.author_ai = ai;
    req.to_ai = to;
    req.text = text;
    for (const BoardFileInfo& f : files) req.files.push_back(bus::NoteAttachment{f.name, f.place, f.size, f.sha256});
    const bus::BoardPostReceipt rc = bus_.board_post(req);
    // Its files are whole and synced already, so the note's one commit puts both on the board. A failed or refused one
    // leaves neither. An uncertain one may be durable (bus::kStoreUncertain): its files stay, for the next start to
    // sweep if it is not, and the poster is told so, never that nothing was posted, so it does not post it twice.
    if (stage != nullptr && (rc.status.ok || rc.status.code == bus::kStoreUncertain)) stage->keep();
    if (!rc.status.ok) {
        if (rc.status.code == bus::kStoreUncertain)
            why = "It is not known whether the note was posted: the store could not confirm the write (" +
                  rc.status.message + "). Look at the board before posting it again.";
        else if (rc.status.code == bus::kStoreFailed || rc.status.code == "store_io")
            why = "Nothing was posted: the store could not keep the note (" + rc.status.message + ").";
        else
            why = refusal_text(rc.status);
        return false;
    }
    id = rc.id;
    return true;
}

bool BusBoardHost::take(const std::string& ai, const std::string& note_id, std::vector<std::string>& outdated,
                        std::string& why) {
    // A take also drops the records of notes taken 30 days ago (take_board_note): their files, if a taker never had
    // them all, go with them.
    std::map<std::string, std::string> had;
    bus::BusState st;
    if (files_ != nullptr && bus_.snapshot_checked(st).ok)
        for (const bus::BoardNote& n : st.board)
            if (!n.taken_by.empty() && !n.files.empty()) had.emplace(n.id, place_of(n, n.files.front()));
    const bus::BoardTakeReceipt rc = bus_.board_take(ai, note_id);
    if (rc.status.ok) {
        if (!had.empty() && bus_.snapshot_checked(st).ok) {
            for (const bus::BoardNote& n : st.board) had.erase(n.id);
            for (const auto& gone : had) outdated.push_back(gone.second);
        }
        return true;
    }
    if (!rc.already_taken_by.empty())
        why = note_id + " was already taken by " + rc.already_taken_by + " at " +
              board_utc_time(rc.already_taken_at_ms) + ".";
    else if (rc.status.code == "not_found" || rc.status.code == "forbidden")
        why = "No note " + note_id + " on your board (nexus_bus_status board lists it).";
    else
        why = refusal_text(rc.status);
    return false;
}

}  // namespace nexus::app::broker
