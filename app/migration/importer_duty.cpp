// The duty kind (row 5.3): each AI's presence, into the bus's registry (app/bus/types.h Presence, bus.meta).
//
// Where v1 keeps it (v1.0.80 src/sync/ledger.h): one applied key of its store for each time the AI set it,
// "nexus:duty:<ai>:<n>:<hex>", the highest n in force. What maps to what: the duty, since, until (never acted on, in v2 as
// in v1) and the note as they are; n is the bus's generation. v1 gives an AI off duty no mail (Hub::holdReason), and v2's
// bus decides the same by this record, so mail the gate releases to it is held there until it is back.
#include "importer.h"
#include "importer_v1_state.h"
#include "importer_v2_bus.h"

#include "v1_parsers.h"

#include <algorithm>

namespace nexus::app::migration {

namespace {

namespace bus = nexus::app::bus;

constexpr std::string_view kKind = "duty";

class DutyKind final : public ImportKind {
public:
    std::string_view name() const noexcept override { return kKind; }

    Status read(V1Source& v1) override {
        presences_.clear();
        epoch_.clear();
        V1StoreState store;
        if (const Status st = read_v1_session_store(v1, kKind, store); !st.ok()) return st;
        if (store.latest_presence.empty()) return Status::Ok();
        V1NotesState notes;
        if (const Status st = read_v1_notes(v1, kKind, notes); !st.ok()) return st;
        epoch_ = notes.epoch;
        V1Registry roster;
        bool has_roster = false;
        if (const Status st = read_v1_roster(v1, kKind, roster, has_roster); !st.ok()) return st;
        for (const auto& [ai, was] : store.latest_presence) {
            // The bus folds a name's case: of two that differ in it alone, the roster's counts.
            const std::string& name = ai;
            const bool now = std::any_of(roster.ais.begin(), roster.ais.end(), [&](const V1Ai& a) { return a.name == name; });
            if (!now && presences_.count(bus::ascii_lower(ai)) != 0) continue;
            bus::Presence p;
            p.duty = static_cast<bus::Duty>(was.duty);  // 0 on, 1 available, 2 off, in both; the reader takes no other
            p.since_ms = was.since_ms;
            p.until_ms = was.until_ms;
            p.note = was.note;
            p.generation = was.seq;
            presences_[bus::ascii_lower(ai)] = std::move(p);
        }
        return Status::Ok();
    }

    Status write(V1Source&, ImportSink& v2) override {
        // Checksum: SHA-256 over the registry as it then is (commit_v2_bus). Count: the AIs.
        std::string summed;
        notices_.clear();
        if (!presences_.empty()) {
            V2Bus b;
            if (const Status st = open_v2_bus(v2, kKind, epoch_, b, notices_); !st.ok()) return st;
            b.meta.presences = presences_;
            if (const Status st = commit_v2_bus(b, kKind, {}, summed); !st.ok()) return st;
        }
        tally_ = KindTally{presences_.size(), sha256_hex_str(summed)};
        return Status::Ok();
    }

    KindTally tally() const override { return tally_; }
    std::vector<std::string> notices() const override { return notices_; }

private:
    std::map<std::string, bus::Presence> presences_;
    std::string epoch_;
    std::vector<std::string> notices_;
    KindTally tally_;
};

}  // namespace

std::unique_ptr<ImportKind> make_duty_kind() { return std::make_unique<DutyKind>(); }

}  // namespace nexus::app::migration
