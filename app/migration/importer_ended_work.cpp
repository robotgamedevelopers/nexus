// The ended-work kind (row 5.3): the notice v1 still owes an AI of what became of its last driver's background work.
//
// Where v1 keeps it (v1.0.80 src/store/store.h Driver, tag 0xAE): in the session's driver state, its lines, its id, the turn
// that carried it (0: not written yet), why it is sent again, newer evidence seen meanwhile, and whether a driver was
// started that nexus has not seen end. v1 puts it in front of the AI's next send, and keeps it until the driver confirms
// that turn; at its next start a notice not confirmed goes again, saying so, and a driver nobody saw end adds a line
// (src/server/supervisor.cpp, the constructor, noteEndedWork, endedWorkBlock).
//
// What maps to what: v2 gives a driver's session what it is owed ahead of its next prompt, whoever's, and opens no turn for
// it (app/drivers/ended_work.h, SessionSnapshot::ended), as v1 does; it is kept until a turn that
// carried it is answered. v1 may still give it itself, so the import keeps it under kV1GatedEndedWorkKind, keyed by the
// session, and the gate puts it there once v1 is stopped; nexus_own lists it and releases it, as in v1.
#include "importer.h"
#include "importer_v1_state.h"
#include "importer_v2_bus.h"

#include "../store/schema.h"

#include "v1_parsers.h"

#include <algorithm>
#include <utility>

namespace nexus::app::migration {

namespace {

constexpr std::string_view kKind = "ended_work";
class EndedWorkKind final : public ImportKind {
public:
    std::string_view name() const noexcept override { return kKind; }

    Status read(V1Source& v1) override {
        owed_.clear();
        V1StoreState store;
        if (const Status st = read_v1_session_store(v1, kKind, store); !st.ok()) return st;
        for (const auto& [id, s] : store.sessions) {
            const drivers::EndedWorkNotice notice = v1_ended_work(s.driver);
            if (notice.empty()) continue;
            const store::Bytes b = encode_ended_work(notice);
            owed_.push_back(V2Put{kV1GatedEndedWorkKind, std::to_string(id), std::string(b.begin(), b.end()), {}});
        }
        return Status::Ok();
    }

    Status write(V1Source&, ImportSink& v2) override {
        // Checksum: as put_v2_records. Count: the notices.
        std::string summed;
        if (const Status st = put_v2_records(v2, kKind, owed_, summed); !st.ok()) return st;
        tally_ = KindTally{owed_.size(), sha256_hex_str(summed)};
        return Status::Ok();
    }

    KindTally tally() const override { return tally_; }

private:
    std::vector<V2Put> owed_;
    KindTally tally_;
};

}  // namespace

drivers::EndedWorkNotice v1_ended_work(const V1DriverState& d) {
    drivers::EndedWorkNotice n;
    n.lines = d.ended_work;
    n.id = d.ended_work_id;
    n.turn = d.ended_work_turn;
    n.repeat = d.ended_work_repeat;
    n.later = d.ended_work_later;
    if (n.turn != 0) n.resend(1);
    if (d.driver_live) n.note({drivers::unseen_end_line()}, d.next_turn);
    if (!n.empty() && n.id == 0) n.id = d.next_turn;
    return n;
}

store::Bytes encode_ended_work(const drivers::EndedWorkNotice& n) {
    store::AdditiveRecordBuilder rec;
    rec.add_u64(n.id).add_u64(n.repeat).add_u64(n.lines.size());
    for (const std::string& line : n.lines) rec.add_str(line);
    return rec.finish();
}

bool decode_ended_work(store::ByteSpan raw, drivers::EndedWorkNotice& out) {
    out = {};
    store::SchemaVersion v;
    store::AdditiveRecordView f;
    if (!store::AdditiveRecordView::parse(raw, v, f).is_ok() || !f.u64(0) || !f.u64(1) || !f.u64(2)) return false;
    out.id = *f.u64(0);
    out.repeat = static_cast<std::uint8_t>(*f.u64(1));
    for (std::uint64_t i = 0; i < *f.u64(2); ++i) {
        const auto line = f.str(3 + i);
        if (!line) return false;
        out.lines.push_back(*line);
    }
    return !out.empty();
}

std::unique_ptr<ImportKind> make_ended_work_kind() { return std::make_unique<EndedWorkKind>(); }

}  // namespace nexus::app::migration
