// The board kind (row 5.3): v1's board notes into the bus's own records (bus.board, one per note, written with the
// bus's codec), and the files attached to them into the records the board reads them from (bus.board_attachment,
// "<note id>/<name>", app/broker/board_bus_host.h), so that board list, read, save and take work on them in v2.
//
// Where v1 keeps them (v1.0.80 src/sync/notes.h, src/server/note_store.cpp): the notes file notes/notes holds each
// note (id nb-<epoch>-<n>, its author, to whom, when posted, its text, who took it and when, and its files' names and
// sizes) and the store's next id and epoch; a note's files are notes/files/<note id>/<name>.
//
// What maps to what (app/bus/types.h BoardNote): every field as it is, the id kept (v2 mints its own the same way,
// "nb-<epoch>-<n>", and takes v1's epoch and next id, which wakes and notes share, so no id is used twice); a taken
// note is kept with its taker, as v1 keeps it. A file: its name, its size, its SHA-256 and its bytes, in the layout
// BusBoardHost reads (id, name, size, SHA-256 hex, bytes; schema 1.0.1); the note names it by "<id>/<name>". A file
// a note names that is missing, whose size is not the note's, or over v1's bounds (10 MB a file, 50 MB a note)
// is no file v1 could save for anybody: the note comes without it, and a notice names both.
//
// Files are never all held at once: read() reads each to check it (its SHA-256 kept), and write() reads it again and
// writes it, from the file held open since (V1Source): one whose SHA-256 changed in between fails the run.
#include "importer.h"
#include "importer_v1_state.h"
#include "importer_v2_bus.h"

#include "../bus/types.h"
#include "../store/schema.h"

#include "v1_parsers.h"

#include <algorithm>
#include <map>
#include <utility>

namespace nexus::app::migration {

namespace {

namespace bus = nexus::app::bus;

constexpr std::string_view kKind = "board";
const store::SchemaVersion kAttachmentSchema{1, 0, 1};  // app/broker/board_bus_host.cpp attachment_record

std::string file_rel(const std::string& note, const std::string& name) { return "notes/files/" + note + "/" + name; }

// A note's file is read only when it is the size the note gives, and never over v1's bound for one file: checked on
// the open file, before a byte of it is read.
V1ReadBounds file_bounds(const V1NoteFile& f) {
    V1ReadBounds b;
    b.max_bytes = bus::kMaxFileBytes;
    b.exact = true;
    b.size = f.size;
    return b;
}

class BoardKind final : public ImportKind {
public:
    std::string_view name() const noexcept override { return kKind; }

    Status read(V1Source& v1) override {
        left_.clear();
        sha_.clear();  // a run may read v1 again (a v1 still running): each read starts over
        if (const Status st = read_v1_notes(v1, kKind, notes_); !st.ok()) return st;
        if (!notes_.present) return Status::Ok();
        for (const V1BoardNote& n : notes_.board) {
            std::uint64_t note_bytes = 0;
            for (const V1NoteFile& f : n.files) {
                // v1.0.80's own bounds (src/sync/notes.h kMaxFileBytes, kMaxNoteBytes): a file over them was never
                // posted by v1, and is never read whole here.
                note_bytes += f.size;
                if (f.size > bus::kMaxFileBytes || note_bytes > bus::kMaxNoteBytes) {
                    left_.push_back("note " + n.id + "'s file " + f.name + " is over v1's bound for a note's files");
                    continue;
                }
                std::string bytes;
                bool exists = false;
                const Status st = v1.read_file(file_rel(n.id, f.name), bytes, exists, V1Growth::Replaced, file_bounds(f));
                if (!st.ok() && st.code != StatusCode::Refused) return st;
                // A note taken off the board has no files: v1 removes them then (src/server/drivers.cpp), and its record names them still.
                if (st.ok() && !exists && !n.taken_by.empty()) continue;
                if (!st.ok() || !exists || bytes.size() != f.size) {
                    // v1 has not what its note names, and cannot save it for anybody either: no reason to leave v1's data behind.
                    left_.push_back("note " + n.id + "'s file " + f.name + (st.ok() && !exists ? " is missing in v1" : " is not the file v1 was given (" +
                                    (st.ok() ? "another size" : st.message) + ")"));
                    continue;
                }
                sha_[n.id + "/" + f.name] = sha256_hex_str(bytes);
            }
        }
        return Status::Ok();
    }

    Status write(V1Source& v1, ImportSink& v2) override {
        // Checksum: SHA-256 over "<kind>\n<key>\n<length>\n<bytes>" for each record written: every note
        // (bus.board) in v1's order, each followed by its files (bus.board_attachment), then the registry with v1's
        // epoch and next id (commit_v2_bus). Count: the notes, taken ones too.
        std::string summed;
        tally_ = KindTally{};
        notices_.clear();
        for (const std::string& f : left_) notices_.push_back(kCameWithout + f + ": the note comes without it");
        if (!notes_.present) {
            tally_.sha256 = sha256_hex_str(summed);
            return Status::Ok();
        }
        V2Bus b;
        if (const Status st = open_v2_bus(v2, kKind, notes_.epoch, b, notices_); !st.ok()) return st;
        if (!notes_.epoch.empty()) b.meta.epoch = notes_.epoch;
        b.meta.next_note_id = std::max(b.meta.next_note_id, notes_.next_id);
        // Some notes to a transaction, by the size of their files: no more is held at once than that and one note's.
        constexpr std::size_t kTogether = 16u << 20;
        std::vector<V2Put> puts;
        std::size_t bytes_held = 0;
        const auto commit = [&]() -> Status {
            if (const Status st = commit_v2_bus(b, kKind, puts, summed); !st.ok()) return st;
            b.had_meta = true;
            b.meta_version = b.store->get("bus.meta", "state")->version;
            puts.clear();
            bytes_held = 0;
            return Status::Ok();
        };
        for (const V1BoardNote& n : notes_.board) {
            bus::BoardNote bn;
            bn.id = n.id;
            bn.author_ai = n.author;
            bn.to_ai = n.to;
            bn.posted_at_ms = n.posted_ms;
            bn.text = n.text;
            bn.taken_by = n.taken_by;
            bn.taken_at_ms = n.taken_at_ms;
            const std::size_t own = puts.size();
            puts.push_back(V2Put{"bus.board", bn.id, {}, {}});
            for (const V1NoteFile& f : n.files) {
                const std::string key = n.id + "/" + f.name;
                if (sha_.count(key) == 0) continue;  // named in a notice
                std::string bytes;
                bool exists = false;
                if (const Status st = v1.read_file(file_rel(n.id, f.name), bytes, exists, V1Growth::Replaced,
                                                   file_bounds(f));
                    !st.ok()) {
                    return st;
                }
                const std::string sha = sha256_hex_str(bytes);
                if (!exists || sha != sha_[key]) {
                    return Status::IoError("import: board: " + file_rel(n.id, f.name) + " changed while it was read");
                }
                bn.files.push_back(bus::NoteAttachment{f.name, key, bytes.size(), sha});
                store::AdditiveRecordBuilder rec(kAttachmentSchema);
                rec.add_str(n.id).add_str(f.name).add_u64(bytes.size()).add_str(sha).add_bytes(
                    store::ByteSpan(reinterpret_cast<const std::uint8_t*>(bytes.data()), bytes.size()));
                const store::Bytes built = rec.finish();
                bytes_held += built.size();
                puts.push_back(V2Put{"bus.board_attachment", key, std::string(built.begin(), built.end()),
                                     kAttachmentSchema});
            }
            puts[own].bytes = bus::encode_board_note(bn);
            if (bytes_held >= kTogether) {
                if (const Status st = commit(); !st.ok()) return st;
            }
        }
        if (!puts.empty() || notes_.board.empty()) {
            if (const Status st = commit(); !st.ok()) return st;
        }
        tally_.count = notes_.board.size();
        tally_.sha256 = sha256_hex_str(summed);
        return Status::Ok();
    }

    KindTally tally() const override { return tally_; }
    std::vector<std::string> notices() const override { return notices_; }

private:
    V1NotesState notes_;
    std::vector<std::string> notices_;
    std::vector<std::string> left_;
    std::map<std::string, std::string> sha_;
    KindTally tally_;
};

}  // namespace

std::unique_ptr<ImportKind> make_board_kind() { return std::make_unique<BoardKind>(); }

}  // namespace nexus::app::migration
