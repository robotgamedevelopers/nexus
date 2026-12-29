// The own-work kind (row 5.3): what each AI declared it has in flight that nexus cannot see (nexus_own), into v2's ledger.
//
// Where v1 keeps it (v1.0.80 src/sync/ledger.h): one applied key of its store for each declaration,
// "nexus:own:<ai>:own-<n>:<hex>", its counter 1 while held and 2 once released.
//
// What maps to what (app/jobs/jobs.h OwnedEntry, written with the engine's own A2OwnedStore): the id, what, how to stop,
// and since and until, in whole seconds. v1 numbers each AI's declarations from 1 and v2 numbers them all together, so v2's
// next id is past the highest v1 gave, a released one's too: the ledger gives no id twice. Not kept, as v2's ledger has no
// place for it: the conversation that declared it (the AI's every conversation sees it, in v1 too).
#include "importer.h"
#include "importer_v1_state.h"
#include "importer_v2_bus.h"

#include "../engine/jobs_store.h"

#include "v1_parsers.h"

#include <algorithm>

namespace nexus::app::migration {

namespace {

constexpr std::string_view kKind = "own_work";

// n of "own-<n>"; 0 for anything else.
std::uint64_t number_of(const std::string& id) {
    if (id.compare(0, 4, "own-") != 0 || id.size() < 5 || id.size() > 22) return 0;
    std::uint64_t n = 0;
    for (std::size_t i = 4; i < id.size(); ++i) {
        if (id[i] < '0' || id[i] > '9') return 0;
        n = n * 10 + static_cast<std::uint64_t>(id[i] - '0');
    }
    return n;
}

// What nexus_ssh declares by itself is "nexus_ssh job <16 hex digits> on <host>", with ": <command>" after it or not
// (v1.0.80 drivers/claude/src/broker.ts finds it by these words, when the job ends, to release it); v2's ledger has fields.
void ssh_job_of(const std::string& what, jobs::OwnedEntry& e) {
    constexpr std::string_view kHead = "nexus_ssh job ";
    if (what.compare(0, kHead.size(), kHead) != 0 || what.size() < kHead.size() + 21) return;
    const std::string job = what.substr(kHead.size(), 16);
    if (job.find_first_not_of("0123456789abcdef") != std::string::npos || what.compare(kHead.size() + 16, 4, " on ") != 0) return;
    const std::string host = what.substr(kHead.size() + 20, what.find_first_of(": \t\n", kHead.size() + 20) - kHead.size() - 20);
    if (host.empty()) return;
    e.ssh_job = job;
    e.ssh_host = host;
}

class OwnWorkKind final : public ImportKind {
public:
    std::string_view name() const noexcept override { return kKind; }

    Status read(V1Source& v1) override {
        held_.clear();
        next_id_ = 1;
        notices_.clear();
        V1StoreState store;
        if (const Status st = read_v1_session_store(v1, kKind, store); !st.ok()) return st;
        for (const V1Ownership& own : store.ownerships) {
            next_id_ = std::max(next_id_, number_of(own.id) + 1);
            if (!own.active) continue;
            jobs::OwnedEntry e;
            e.id = own.id;
            e.owner = own.ai_name;
            e.what = own.what;
            e.declared_unix = static_cast<std::int64_t>(own.since_ms / 1000);
            e.until_unix = static_cast<std::int64_t>(own.until_ms / 1000);
            e.how_to_stop = own.how_to_stop;
            e.session = own.session;
            ssh_job_of(own.what, e);
            held_.push_back(std::move(e));
        }
        if (!held_.empty()) {
            notices_.push_back(std::to_string(held_.size()) + (held_.size() == 1 ? " declaration is" : " declarations are") +
                               " in v2's ledger (jobs_owned), but v2's nexus_own does not read it yet: it lists and releases "
                               "only what was declared since v2 started, and numbers that from 1");
        }
        return Status::Ok();
    }

    Status write(V1Source&, ImportSink& v2) override {
        // Checksum: SHA-256 over "<kind>\n<key>\n<length>\n<bytes>" for each record of the ledger. Count: those held.
        std::string summed;
        if (next_id_ != 1) {
            std::shared_ptr<store::Store> st;
            if (const Status os = open_v2_store(v2, kKind, st); !os.ok()) return os;
            engine::A2OwnedStore ledger(*st);
            auto put = ledger.save_meta(next_id_);
            for (std::size_t i = 0; i < held_.size() && put.ok(); ++i) put = ledger.upsert(held_[i]);
            if (!put.ok()) return Status::IoError("import: own_work: " + put.what);
            for (const auto& rec : st->list("jobs_owned")) {
                summed += rec.kind + "\n" + rec.key + "\n" + std::to_string(rec.value.size()) + "\n" +
                          std::string(rec.value.begin(), rec.value.end());
            }
        }
        tally_ = KindTally{held_.size(), sha256_hex_str(summed)};
        return Status::Ok();
    }

    KindTally tally() const override { return tally_; }
    std::vector<std::string> notices() const override { return notices_; }

private:
    std::vector<jobs::OwnedEntry> held_;
    std::uint64_t next_id_ = 1;
    std::vector<std::string> notices_;
    KindTally tally_;
};

}  // namespace

std::unique_ptr<ImportKind> make_own_work_kind() { return std::make_unique<OwnWorkKind>(); }

}  // namespace nexus::app::migration
