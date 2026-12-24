// The timers kind (row 5.3): v1's pending wakes and timers into bus wake records (one each, written with the bus's
// codec), held back from the live bus (importer.h kV1GatedWakeKind) while v1 may still be running: v1 sends them
// itself until it stops, and a timer must never come from both servers. Once v1 is confirmed stopped, the gate moves
// them into the bus's own records (bus.wake), and each comes when v1 would have sent it.
//
// Where v1 keeps them (v1.0.80 src/sync/notes.h Wake, src/server/note_store.cpp): the notes file notes/notes, each
// pending wake with its id (nw-<epoch>-<n>), author, to whom, when posted, when due, subject, body and key; the session
// it was set in, for a wake an AI set for itself ("wake-session"); a timer's period and the first time of its cadence
// ("wake-every"). A wake is removed from the file when it is sent; a timer's due moves on to its next time.
//
// What maps to what (app/bus/types.h ScheduledWake): every field as it is, the id kept, and v1's epoch and next id taken
// by the bus (wakes and notes share them, as in v1). A wake set in a session goes back to that session, named by its
// identity under v1's server id (<v1 server id>.<session>, which resolves through the predecessor the sessions kind
// wrote); one with no session goes to the AI, as in v1 (Hub::wakeSession). A wake that came due while v1 was still the
// server, and that v1 has not yet sent, is carried as it is: released, v2 sends it at its next tick.
#include "importer.h"
#include "importer_v1_state.h"
#include "importer_v2_bus.h"

#include "../bus/types.h"

#include "v1_parsers.h"

#include <algorithm>

namespace nexus::app::migration {

namespace {

namespace bus = nexus::app::bus;

constexpr std::string_view kKind = "timers";

class TimersKind final : public ImportKind {
public:
    std::string_view name() const noexcept override { return kKind; }

    Status read(V1Source& v1) override { return read_v1_notes(v1, kKind, notes_); }

    Status write(V1Source&, ImportSink& v2) override {
        // Checksum: SHA-256 over "import.v1_wake\n<id>\n<length>\n<bytes>" for each wake written, in v1's order, then
        // the registry with v1's epoch and next id (commit_v2_bus). Count: the wakes and timers.
        std::string summed;
        tally_ = KindTally{};
        notices_.clear();
        if (!notes_.present) {
            tally_.sha256 = sha256_hex_str(summed);
            return Status::Ok();
        }
        V2Bus b;
        if (const Status st = open_v2_bus(v2, kKind, notes_.epoch, b, notices_); !st.ok()) return st;
        if (!notes_.epoch.empty()) b.meta.epoch = notes_.epoch;
        b.meta.next_note_id = std::max(b.meta.next_note_id, notes_.next_id);
        std::vector<V2Put> puts;
        for (const V1Wake& w : notes_.wakes) {
            bus::ScheduledWake wk;
            wk.id = w.id;
            wk.author_ai = w.author;
            wk.to_raw = w.to;
            wk.target_ai = w.to;
            wk.target_is_bare_ai = w.session == 0;
            if (w.session != 0) wk.target_identity = b.v1_id + "." + std::to_string(w.session);
            wk.author_session = w.session;
            wk.posted_at_ms = w.posted_ms;
            wk.due_at_ms = w.due_ms;
            wk.start_at_ms = w.start_ms;
            wk.every_ms = w.every_ms;
            wk.subject = w.subject;
            wk.body = w.body;
            wk.key = w.key;
            puts.push_back(V2Put{kV1GatedWakeKind, wk.id, bus::encode_wake(wk), {}});
        }
        if (const Status st = commit_v2_bus(b, kKind, puts, summed); !st.ok()) return st;
        tally_.count = puts.size();
        tally_.sha256 = sha256_hex_str(summed);
        return Status::Ok();
    }

    KindTally tally() const override { return tally_; }
    std::vector<std::string> notices() const override { return notices_; }

private:
    V1NotesState notes_;
    std::vector<std::string> notices_;
    KindTally tally_;
};

}  // namespace

std::unique_ptr<ImportKind> make_timers_kind() { return std::make_unique<TimersKind>(); }

}  // namespace nexus::app::migration
