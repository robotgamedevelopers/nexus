// Roadmap row 3.8 (t-sp-after-commit), area engine: the engine's Starlark capabilities answer what their commit did.
// Sweep of row 3.8 (its pull request lists every site): ENG-2, ENG-6. Each check injects a refused store commit with the knob
// the tree already has, Store::set_max_payload_for_test (app/store/store.cpp:920; journal.cpp:484 refuses any batch
// over the cap, without marking the store failed, so the cap is put back afterwards), reached through
// UnifiedServerEngine::store(), and calls the capability the way a script does, through
// UnifiedServerEngine::starlark_caps().dispatch with a bound caller (as app/tests/engine_starlark_live_test.cpp:62-76
// opens its engine). No real time (ManualClock), no processes (MockProcessHost), no sockets or network; state only
// under v1_parity_work_dir. Names (cedar, alpha, card c-after-commit) are made up.

#include "tests/behaviour/v1-parity/after-commit/check.h"
#include "tests/behaviour/v1-parity/common/work_dir.h"

#include "app/bus/traits.h"
#include "app/bus/types.h"
#include "app/drivers/child_process.h"
#include "app/engine/engine.h"
#include "app/starlark/starlark.h"
#include "app/store/journal.h"
#include "app/store/store.h"

#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <system_error>

namespace {

namespace fs = std::filesystem;
using namespace nexus::app;

class World {
public:
    explicit World(const std::string& tag) {
        dir_ = nexus::v1_parity::v1_parity_work_dir("after-commit-engine-" + tag);
        std::error_code ec;
        fs::remove_all(dir_, ec);
        fs::create_directories(dir_, ec);
        engine::EngineConfig cfg;
        cfg.state_dir = dir_.string();
        cfg.server_guid = "0193a6f2-4c1e-7d3b-9a52-0000a0c0e0e1";
        cfg.clock_override = &clock_;
        cfg.driver_process_host_override = &host_;
        eng_ = std::make_unique<engine::UnifiedServerEngine>(cfg);
        const auto st = eng_->open();
        ok_ = st.ok();
        why_ = st.what;
    }
    ~World() {
        if (eng_) {
            eng_->store().set_max_payload_for_test(store::Journal::kMaxPayloadBytes);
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

    // An AI on the bus with a main session (bus only: no driver is needed for a send to be queued).
    bool add_ai(const std::string& name) {
        if (!eng_->bus().add_ai(name).ok) return false;
        std::uint64_t sid = 0;
        return eng_->bus().open_session(name, sid, "main", "local", true).ok && sid != 0;
    }

    // Every commit from here is refused until heal().
    void refuse_commits() { eng_->store().set_max_payload_for_test(1); }
    void heal() { eng_->store().set_max_payload_for_test(store::Journal::kMaxPayloadBytes); }

    bool dispatch(const std::string& cap, const std::string& args, const std::string& caller, std::string& out) {
        nexus::starlark::StarlarkCallContext ctx;  // starlark is nexus::starlark, not under nexus::app
        ctx.caller_ai = caller;
        ctx.in_sprint_verb = true;
        return eng_->starlark_caps().dispatch(cap, args, out, ctx);
    }

private:
    fs::path dir_;
    bus::ManualClock clock_;
    drivers::MockProcessHost host_;
    std::unique_ptr<engine::UnifiedServerEngine> eng_;
    bool ok_ = false;
    std::string why_;
};

// ENG-2, app/engine/engine.cpp:3894-3896 (dispatch_starlark_capability, cap "bus_send"):
//   `const auto rcpt = bus_->send(req); (void)rcpt; out_json = "true";` answers sent whatever the bus did; the sprint
//   run (scripts/sprint/run.star:140,155,182) sends DEAL / STREAM DONE after its own commit, so a refused send is lost.
// Right outcome: when the bus send's commit is refused, the capability answers the failure (returns false, or an
//   answer other than "true").
// Model: scripts/sprint/models/GameSprint.tla DealWork has no told step; reversed witness: DealWork completing with
//   sendOk = FALSE while the tick reports ok must violate DealtIsTold.
void check_bus_send_answers_failed_send() {
    World w("bus-send");
    after_commit::require(w.ok(), "ENG-2", "engine open: " + w.why());
    after_commit::require(w.add_ai("cedar") && w.add_ai("alpha"), "ENG-2", "bus AIs cedar and alpha with sessions");

    // Setup proof: with a healthy store the same send is accepted, so the refusal below is the store's.
    bus::SendRequest probe;
    probe.from_ai = "cedar";
    probe.to = "alpha";
    probe.subject = "DEAL";
    probe.body = "{}";
    const bus::SendReceipt healthy = w.eng().bus().send(probe);
    after_commit::require(healthy.status.ok, "ENG-2", "healthy bus send cedar -> alpha: " + healthy.status.message);

    w.refuse_commits();
    const bus::SendReceipt refused = w.eng().bus().send(probe);
    after_commit::require(!refused.status.ok, "ENG-2", "the payload cap refuses a bus send commit");

    std::string out;
    const bool ok = w.dispatch("bus_send", R"({"to_seat":"alpha","kind":"DEAL","body":{"consumer":"c-after-commit"}})",
                               "cedar", out);
    w.heal();

    after_commit::check("ENG-2 app/engine/engine.cpp:3894", !ok || out != "true",
                        "bus_send answers the refused send (returns false, or an answer other than true)",
                        std::string("returned ") + (ok ? "true" : "false") + " with \"" + out + "\"");
}

// ENG-6, app/engine/engine.cpp:3924-3928 (dispatch_starlark_capability, cap "jobs_reserve_claim"):
//   `active_reserves_[payload_seat] = card;` is set first, then `(void)owned_ledger_->declare(...)` discards the ledger
//   save, and `out_json = "true"`.
// Right outcome: when the ledger save is refused, the claim answers the failure and the in-memory claim is not kept
//   (jobs_active_reserves does not list the seat). No model covers active_reserves_.
void check_reserve_claim_answers_failed_ledger_save() {
    World w("reserve-claim");
    after_commit::require(w.ok(), "ENG-6", "engine open: " + w.why());
    after_commit::require(w.eng().owned_ledger().list("cedar").empty(), "ENG-6", "cedar starts with no owned entries");

    w.refuse_commits();
    std::string out;
    const bool ok = w.dispatch("jobs_reserve_claim", R"({"seat":"cedar","card_id":"c-after-commit"})", "cedar", out);
    w.heal();

    after_commit::require(w.eng().owned_ledger().list("cedar").empty(), "ENG-6",
                          "the refused commit kept no ledger entry (the injected failure took effect)");
    std::string reserves;
    const bool listed = w.dispatch("jobs_active_reserves", "{}", "cedar", reserves);
    after_commit::require(listed, "ENG-6", "jobs_active_reserves answers: " + reserves);

    const bool answered_failure = !ok || out != "true";
    const bool memory_clean = reserves.find("\"cedar\"") == std::string::npos;
    after_commit::check("ENG-6 app/engine/engine.cpp:3927", answered_failure && memory_clean,
                        "jobs_reserve_claim answers the refused ledger save and keeps no in-memory claim",
                        std::string("returned ") + (ok ? "true" : "false") + " with \"" + out +
                            "\"; jobs_active_reserves " + reserves);
}

}  // namespace

int main() {
    check_bus_send_answers_failed_send();
    check_reserve_claim_answers_failed_ledger_save();
    return after_commit::finish("v1_parity_after_commit_engine");
}
