// Roadmap row 3.8 (t-sp-after-commit), area store-uncertain: a commit whose outcome the store does not know is told
// as uncertain, and once the store has failed the engine fails stop. Written before the fix (every check failed at
// 225b6ce5b); all pass with it, so the suite is in the gate.
// Sweep of row 3.8 (its pull request lists every site): ENG-4, BUS-9, JOBS-24. The fault is a store filesystem whose
// directory sync fails, as the DirectorySync stage of app/store/tests/store_test.cpp:810-866 (and DirSyncFailFs in
// after_commit_sync_test.cpp): the journal has synced the batch into the log, then the floor's directory sync fails
// (app/store/journal.cpp:463-467), so the commit's outcome is uncertain and the store refuses every later write until
// it is reopened (app/store/store.cpp:212, :291). After the reopen the batch is there (store_test.cpp:853-863).
// The engine's store is opened on that filesystem through EngineConfig::store_fs_override, a test-only seam (ENG-8).
// No real time (ManualClock), no processes (MockProcessHost), no sockets or network; the store is in memory and the
// rest of the state under v1_parity_work_dir. Names (cedar, alpha) are made up.

#include "tests/behaviour/v1-parity/after-commit/check.h"
#include "tests/behaviour/v1-parity/common/work_dir.h"

#include "app/bus/traits.h"
#include "app/bus/types.h"
#include "app/drivers/process.h"
#include "app/engine/engine.h"
#include "app/jobs/jobs.h"
#include "app/store/fs.h"
#include "app/store/status.h"
#include "app/store/store.h"

#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <system_error>

namespace {

namespace fs = std::filesystem;
using namespace nexus::app;

// A MemFs whose directory sync fails while fail_dir_sync is set (store_test.cpp:829-834).
class DirSyncFailFs final : public store::MemFs {
public:
    bool fail_dir_sync = false;

    store::Status sync_dir(const std::string& dir) override {
        if (fail_dir_sync) return store::Status::failed("after-commit-store: injected directory sync failure");
        return store::MemFs::sync_dir(dir);
    }
};

class World {
public:
    explicit World(const std::string& tag) {
        dir_ = nexus::v1_parity::v1_parity_work_dir("after-commit-store-" + tag);
        std::error_code ec;
        fs::remove_all(dir_, ec);
        fs::create_directories(dir_, ec);
        open();
    }
    ~World() {
        if (eng_) {
            eng_->close();
            eng_.reset();
        }
        std::error_code ec;
        fs::remove_all(dir_, ec);
    }
    World(const World&) = delete;
    World& operator=(const World&) = delete;

    bool ok() const { return ok_; }
    const std::string& why() const { return why_; }
    engine::UnifiedServerEngine& eng() { return *eng_; }
    DirSyncFailFs& store_fs() { return fs_; }

    // The process restart: the engine closes, the store is reopened on the same filesystem and memory is reloaded.
    void restart() {
        eng_->close();
        eng_.reset();
        fs_.fail_dir_sync = false;
        open();
    }

    bool add_ai(const std::string& name) {
        if (!eng_->bus().add_ai(name).ok) return false;
        std::uint64_t sid = 0;
        return eng_->bus().open_session(name, sid, "main", "local", true).ok && sid != 0;
    }

    std::string rpc(const std::string& caller, const std::string& json) { return eng_->handle_rpc(caller, json); }

private:
    void open() {
        engine::EngineConfig cfg;
        cfg.state_dir = dir_.string();
        cfg.server_guid = "0193a6f2-4c1e-7d3b-9a52-0000a0c0e0e2";
        cfg.clock_override = &clock_;
        cfg.driver_process_host_override = &host_;
        cfg.store_fs_override = &fs_;
        eng_ = std::make_unique<engine::UnifiedServerEngine>(cfg);
        const auto st = eng_->open();
        ok_ = st.ok();
        why_ = st.what;
    }

    fs::path dir_;
    DirSyncFailFs fs_;
    bus::ManualClock clock_;
    drivers::MockProcessHost host_;
    std::unique_ptr<engine::UnifiedServerEngine> eng_;
    bool ok_ = false;
    std::string why_;
};

const char* stage_name(bus::MessageStage s) {
    switch (s) {
    case bus::MessageStage::Queued: return "Queued";
    case bus::MessageStage::Held: return "Held";
    case bus::MessageStage::TakenPending: return "TakenPending";
    case bus::MessageStage::Delivered: return "Delivered";
    case bus::MessageStage::WakeFailed: return "WakeFailed";
    case bus::MessageStage::Unknown: return "Unknown";
    case bus::MessageStage::Returned: return "Returned";
    case bus::MessageStage::Refused: return "Refused";
    }
    return "?";
}

bool has_message(engine::UnifiedServerEngine& eng, const std::string& subject) {
    for (const auto& m : eng.bus().snapshot().messages) {
        if (m.subject == subject) return true;
    }
    return false;
}

bus::SendRequest send_req(const std::string& subject) {
    bus::SendRequest r;
    r.from_ai = "cedar";
    r.to = "alpha";
    r.subject = subject;
    r.body = "made-up body";
    return r;
}

// BUS-9 and ENG-4, app/engine/engine.cpp:1266-1271 (A2StoreBusBackend::commit_keyed; :1195-1200 commit is the same):
//   every store failure but Conflict becomes Refused("store_io"), the journal's "commit outcome uncertain" included,
//   and the bus send answers stage Refused (bus.cpp:925). After the restart the message is there and is delivered,
//   so the sender's resend (told REFUSED, a local send has no idempotency key) is a duplicate. And nothing in the
//   engine reads store_->failed(): every later write is refused with the same store_io, and the engine's status says
//   nothing.
// Right outcome (v1's rule: the engine fails stop): the send whose commit is uncertain answers code "store_uncertain"
//   with stage Unknown and the message id it would have (so the sender can ask bus.status for it after the restart,
//   rather than resend), never Refused; a later write answers "store_failed"; the engine then runs no RPC and answers
//   only the stop (ok false, store_health store_uncertain), as its hosts send nothing and exit so core restarts it;
//   after the restart the id is found.
// Model: app/bus/models/AppBus.tla SendUncertain; reversed witness WAppBusUncertainAsRefused (told refused while the
//   message is durable) violates RefusedMeansAbsent. app/store/models/AppStore.tla SyncUncertain; reversed witness
//   WAppStoreUncertainAsFailed violates FailedMeansAbsent.
void check_uncertain_send() {
    World w("send");
    after_commit::require(w.ok(), "BUS-9", "engine open: " + w.why());
    after_commit::require(w.add_ai("cedar") && w.add_ai("alpha"), "BUS-9", "bus AIs cedar and alpha with sessions");
    const bus::SendReceipt healthy = w.eng().bus().send(send_req("before the fault"));
    after_commit::require(healthy.status.ok, "BUS-9", "healthy send: " + healthy.status.message);

    w.store_fs().fail_dir_sync = true;
    const bus::SendReceipt uncertain = w.eng().bus().send(send_req("uncertain one"));
    after_commit::require(!uncertain.status.ok, "BUS-9", "the injected directory-sync failure fails the send's commit");
    after_commit::require(w.eng().store().failed(), "BUS-9", "the store is failed after the uncertain commit");
    w.store_fs().fail_dir_sync = false;

    const bus::SendReceipt later = w.eng().bus().send(send_req("after the fault"));
    after_commit::require(!later.status.ok, "ENG-4", "a failed store refuses the next send");
    const std::string status = w.rpc("cedar", R"({"op":"engine.status"})");

    const std::string told_id = uncertain.message_id;
    w.restart();
    after_commit::require(w.ok(), "BUS-9", "engine reopen: " + w.why());
    after_commit::require(has_message(w.eng(), "uncertain one"), "BUS-9",
                          "the uncertain send's message is durable after the reopen (the injection hit the floor sync)");
    after_commit::require(!has_message(w.eng(), "after the fault"), "ENG-4", "the refused later send left nothing");

    bool found_told_id = false;
    for (const auto& m : w.eng().bus().snapshot().messages) {
        if (m.subject == "uncertain one" && !told_id.empty() && m.id == told_id) found_told_id = true;
    }
    after_commit::check("BUS-9 app/engine/engine.cpp:1266-1271",
                        uncertain.status.code == "store_uncertain" &&
                            uncertain.stage == bus::MessageStage::Unknown && found_told_id,
                        "the send whose commit outcome is uncertain answers code store_uncertain, stage Unknown, and "
                        "the id the message has after the reopen",
                        "code " + uncertain.status.code + ", stage " + stage_name(uncertain.stage) + ", id \"" +
                            told_id + "\"" + (found_told_id ? " (found after the reopen)" : " (not the reopened message's id)"));
    after_commit::check("ENG-4 app/engine/engine.cpp:1266-1271 (later write)", later.status.code == "store_failed",
                        "a write after the store failed answers code store_failed (reopen needed), not a plain store_io",
                        "code " + later.status.code);
    after_commit::check("ENG-4 app/engine (store_->failed() never read)",
                        status.find("\"ok\":false") != std::string::npos &&
                            status.find("\"store_health\":\"store_uncertain\"") != std::string::npos,
                        "after the uncertain commit the engine fails stop: engine.status is not served, the answer "
                        "is the stop (ok false, store_health store_uncertain)",
                        status);
}

// JOBS-24, app/engine/jobs_store.cpp:32-44 (the A2 jobs adapters, one transact per call): an uncertain commit under a
//   jobs adapter is answered as a plain failure (core Code::os), the store refuses every later write, and nothing
//   tells any caller that the engine's store has failed; the declaration can appear after the restart.
// Right outcome: whichever component's commit hit the uncertain outcome, the engine reads its store's state and fails
//   stop: no answer is served from then on but the stop (ok false, store_health store_uncertain), and a healthy
//   store's answers carry no such field.
void check_uncertain_jobs_commit() {
    World w("jobs");
    after_commit::require(w.ok(), "JOBS-24", "engine open: " + w.why());
    const std::string before = w.rpc("cedar", R"({"op":"engine.status"})");
    after_commit::require(before.find("\"ok\":true") != std::string::npos, "JOBS-24", "engine.status answers: " + before);

    w.store_fs().fail_dir_sync = true;
    jobs::OwnedEntry entry;
    const auto declared = w.eng().owned_ledger().declare("cedar", "made-up job", "+90m", "made-up stop", entry);
    w.store_fs().fail_dir_sync = false;
    after_commit::require(!declared.ok(), "JOBS-24", "the injected directory-sync failure fails the ledger's commit");
    after_commit::require(w.eng().store().failed(), "JOBS-24", "the store is failed after the uncertain commit");

    const std::string after = w.rpc("cedar", R"({"op":"bus.status"})");
    after_commit::check("JOBS-24 app/engine/jobs_store.cpp:32-44",
                        before.find("store_health") == std::string::npos &&
                            after.find("\"ok\":false") != std::string::npos &&
                            after.find("\"store_health\":\"store_uncertain\"") != std::string::npos,
                        "after a jobs commit's outcome is uncertain, the engine fails stop: the next RPC is not "
                        "served (ok false, store_health store_uncertain); a healthy store's answers carry no such field",
                        "before: " + before + " / after: " + after);
}

}  // namespace

int main() {
    check_uncertain_send();
    check_uncertain_jobs_commit();
    return after_commit::finish("v1_parity_after_commit_store");
}
