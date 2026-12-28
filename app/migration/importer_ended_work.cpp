// The ended-work kind (row 5.3): the notice v1 still owes an AI of what became of its last driver's background work.
//
// Where v1 keeps it (v1.0.80 src/store/store.h Driver, tag 0xAE): in the session's driver state, its lines, its id, the turn
// that carried it (0: not written yet), why it is sent again, newer evidence seen meanwhile, and whether a driver was
// started that nexus has not seen end. v1 puts it in front of the AI's next send, and keeps it until the driver confirms
// that turn; at its next start a notice not confirmed goes again, saying so, and a driver nobody saw end adds a line
// (src/server/supervisor.cpp, the constructor, noteEndedWork, endedWorkBlock).
//
// What maps to what: v2 gives a driver's session what it is owed ahead of its next prompt, whoever's, and opens no turn for
// it (app/drivers/sessions.cpp turn_prompt, SessionSnapshot::last_return_notice), as v1 does; it is kept until a turn that
// carried it is answered. v1 may still give it itself, so the import keeps it under kV1GatedEndedWorkKind, keyed by the
// session, and the gate puts it there once v1 is stopped, ahead of the word of a turn the stop cut.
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
constexpr std::string_view kUpdate = " (an update: newer evidence than an earlier notice gave)";  // sync/ledger.h
constexpr std::string_view kDriverUnseen =
    "your previous driver, and the background programs and sub-agents it ran: unknown. nexus did not see that driver end "
    "(the server ended without ending it: a crash, a kill, a power loss or a failed swap), so it cannot say whether any of "
    "it still runs, or how it ended; check before starting anything again";

// v1.0.80 src/sync/ledger.cpp supersedeEndedWork: a newer line replaces the one about the same process ("zsh (pid 7): ").
void supersede(std::vector<std::string>& lines, const std::vector<std::string>& later) {
    for (const std::string& update : later) {
        const auto end = update.find("): ");
        const std::string key = end == std::string::npos ? std::string() : update.substr(0, end + 3);
        const auto it = key.empty() ? lines.end() : std::find_if(lines.begin(), lines.end(), [&](const std::string& l) {
            return l.compare(0, key.size(), key) == 0;
        });
        if (it != lines.end()) *it = update + std::string(kUpdate);
        else lines.push_back(update + std::string(kUpdate));
    }
}

class EndedWorkKind final : public ImportKind {
public:
    std::string_view name() const noexcept override { return kKind; }

    Status read(V1Source& v1) override {
        owed_.clear();
        V1StoreState store;
        if (const Status st = read_v1_session_store(v1, kKind, store); !st.ok()) return st;
        for (const auto& [id, s] : store.sessions) {
            const std::string notice = v1_ended_work_notice(s.driver);
            if (notice.empty()) continue;
            store::AdditiveRecordBuilder rec;
            rec.add_str(notice);
            // The same in v2's own form (drivers::EndedWorkNotice), which nexus_own lists and releases.
            std::vector<std::string> lines = s.driver.ended_work;
            if (s.driver.ended_work_turn != 0) supersede(lines, s.driver.ended_work_later);
            if (s.driver.driver_live) lines.emplace_back(kDriverUnseen);
            rec.add_u64(s.driver.ended_work_id != 0 ? s.driver.ended_work_id : s.driver.next_turn);
            rec.add_u64(s.driver.ended_work_turn != 0 ? 1 : s.driver.ended_work_repeat);
            rec.add_u64(lines.size());
            for (const std::string& line : lines) rec.add_str(line);
            const store::Bytes b = rec.finish();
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

std::string v1_ended_work_notice(const V1DriverState& d) {
    std::vector<std::string> lines = d.ended_work;
    unsigned repeat = d.ended_work_repeat;
    if (d.ended_work_turn != 0) {
        repeat = 1;
        supersede(lines, d.ended_work_later);
    }
    if (d.driver_live) lines.emplace_back(kDriverUnseen);
    if (lines.empty()) return {};
    std::string text = "nexus: notice ended-work-" + std::to_string(d.ended_work_id != 0 ? d.ended_work_id : d.next_turn) +
                       ", what became of your previous driver's background work";
    if (repeat == 1) text += "; possibly repeated (nexus restarted before it was confirmed)";
    if (repeat == 2) text += "; possibly repeated (its driver ended before it was confirmed)";
    text += ". nexus started none of it again for you, and reading this starts nothing; start again only what you still need, "
            "after checking that it is not still running:";
    for (const std::string& line : lines) text += "\n- " + line;
    return text;
}

std::unique_ptr<ImportKind> make_ended_work_kind() { return std::make_unique<EndedWorkKind>(); }

}  // namespace nexus::app::migration
