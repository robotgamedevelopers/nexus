// The ended-work kind (row 5.3): the notice v1 still owes an AI of what became of its last driver's background work.
//
// Where v1 keeps it (v1.0.80 src/store/store.h Driver, tag 0xAE): in the session's driver state, its lines, its id, the turn
// that carried it (0: not written yet), why it is sent again, newer evidence seen meanwhile, and whether a driver was
// started that nexus has not seen end. v1 puts it in front of the AI's next send, and keeps it until the driver confirms
// that turn; at its next start a notice not confirmed goes again, saying so, and a driver nobody saw end adds a line
// (src/server/supervisor.cpp, the constructor, noteEndedWork, endedWorkBlock).
//
// What maps to what: v2 gives such notices as messages of the bus (engine.cpp deliver_pending_ended_work_notices), so this
// one is a message from nexus to the session, in the words v1's next start would send. v1 may still give it itself, so it is
// held back with v1's mail (importer.h kV1GatedMailKind): the gate puts it in the bus once v1 is stopped.
#include "importer.h"
#include "importer_v1_state.h"
#include "importer_v2_bus.h"

#include "v1_parsers.h"

#include <algorithm>
#include <utility>

namespace nexus::app::migration {

namespace {

namespace bus = nexus::app::bus;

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

struct Notice {
    std::uint64_t session = 0;
    std::string ai;
    std::string body;
};

class EndedWorkKind final : public ImportKind {
public:
    std::string_view name() const noexcept override { return kKind; }

    Status read(V1Source& v1) override {
        owed_.clear();
        epoch_.clear();
        V1StoreState store;
        if (const Status st = read_v1_session_store(v1, kKind, store); !st.ok()) return st;
        for (const auto& [id, s] : store.sessions) {
            const V1DriverState& d = s.driver;
            std::vector<std::string> lines = d.ended_work;
            unsigned repeat = d.ended_work_repeat;
            if (d.ended_work_turn != 0) {
                repeat = 1;
                supersede(lines, d.ended_work_later);
            }
            if (d.driver_live) lines.emplace_back(kDriverUnseen);
            if (lines.empty()) continue;
            const std::uint64_t notice = d.ended_work_id != 0 ? d.ended_work_id : d.next_turn;
            Notice n{id, s.info.ai_name, "[nexus: notice ended-work-" + std::to_string(notice) +
                                             ", what became of your previous driver's background work"};
            if (repeat == 1) n.body += "; possibly repeated (nexus restarted before it was confirmed)";
            if (repeat == 2) n.body += "; possibly repeated (its driver ended before it was confirmed)";
            n.body += ". nexus started none of it again for you, and reading this starts nothing; start again only what you "
                      "still need, after checking that it is not still running:";
            for (const std::string& line : lines) n.body += "\n- " + line;
            n.body += "]";
            owed_.push_back(std::move(n));
        }
        if (owed_.empty()) return Status::Ok();
        V1NotesState notes;
        if (const Status st = read_v1_notes(v1, kKind, notes); !st.ok()) return st;
        epoch_ = notes.epoch;
        return Status::Ok();
    }

    Status write(V1Source&, ImportSink& v2) override {
        // Checksum: as the bus messages kind's. Count: the notices.
        std::string summed;
        notices_.clear();
        if (!owed_.empty()) {
            V2Bus b;
            if (const Status st = open_v2_bus(v2, kKind, epoch_, b, notices_); !st.ok()) return st;
            std::vector<V2Put> puts;
            for (const Notice& n : owed_) {
                bus::BusMessage m;
                m.seq = b.meta.next_seq++;
                m.id = "nx-0-" + std::to_string(m.seq);
                m.from_server = b.v1_id;
                m.from_ai = "nexus";
                m.from_address = "nexus";
                m.to_ai = n.ai;
                m.to_session = n.session;
                m.origin_session = n.session;
                m.to_address = b.v1_id + "." + std::to_string(n.session);
                m.subject = "ended-work:" + std::to_string(n.session);
                m.body = n.body;
                m.prompt = bus::format_bus_prompt("Notice from nexus (id " + m.id + ")", "nexus", {}, m.subject, m.body, {},
                                                  m.seq);
                puts.push_back(V2Put{kV1GatedMailKind, m.id, bus::encode_message(m), {}});
            }
            if (const Status st = commit_v2_bus(b, kKind, puts, summed); !st.ok()) return st;
        }
        tally_ = KindTally{owed_.size(), sha256_hex_str(summed)};
        return Status::Ok();
    }

    KindTally tally() const override { return tally_; }
    std::vector<std::string> notices() const override { return notices_; }

private:
    std::vector<Notice> owed_;
    std::string epoch_;
    std::vector<std::string> notices_;
    KindTally tally_;
};

}  // namespace

std::unique_ptr<ImportKind> make_ended_work_kind() { return std::make_unique<EndedWorkKind>(); }

}  // namespace nexus::app::migration
