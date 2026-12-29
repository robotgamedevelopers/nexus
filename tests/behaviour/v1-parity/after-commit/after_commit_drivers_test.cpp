// Roadmap row 3.8 (after-commit), area drivers: app/drivers DriverSessionManager must not write to a harness, change a
// session's turn state or wake another AI before the store has recorded it. Sites from
// the row 3.8 sweep (its pull request lists every site) (DRV-1..DRV-4), all at a172a85b1. Each check's name gives
// today's line of the commit that now comes first there (row 3.8 part 2, #2325): the open's, the steer's, the
// account release's, the Done's.
//
// Each site injects a failed store commit with st::MemFs::fail_next_write (app/store/fs.h:125), as
// app/drivers/tests/drivers_test.cpp:5362 does; the store then refuses every later write (store.cpp:212, 291), as a
// real disk error would. Harness writes are recorded by a MockProcessHost reply handler (drivers_test.cpp:1312-1347).
// Mock sessions run as the admin seat, so the shipped drivers library (nexus_app_drivers) starts them.
//
// Pure: in-memory store (MemFs), mock process host, no driver process, no clock, sockets or network. Made-up names.

#include "check.h"

#include "../../../../app/drivers/child_process.h"
#include "../../../../app/drivers/protocol.h"
#include "../../../../app/drivers/sessions.h"
#include "../../../../app/store/fs.h"
#include "../../../../app/store/store.h"

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace {

using namespace nexus::app::drivers;
namespace st = nexus::app::store;

// A fixture: a MemFs store, a mock host that records every line written to any driver, and an opened manager.
// Member order matters: the manager is destroyed first, then the host its handles point at, then the store.
struct Rig {
    st::MemFs mem;
    std::unique_ptr<st::Store> store;
    std::vector<std::string> writes;
    MockProcessHost host{[this](std::string_view line) {
        writes.emplace_back(line);
        return std::vector<std::string>{};
    }};
    std::unique_ptr<DriverSessionManager> mgr;

    Rig(const char* id, const char* dir) {
        after_commit::require(st::Store::open(mem, dir, st::OpenOptions{}, store).is_ok() && store != nullptr, id,
                              "MemFs store did not open");
        after_commit::require(DriverSessionManager::open(*store, host, "srv-after-commit", "/nx-after-commit/home",
                                                         mgr)
                                      .is_ok() &&
                                  mgr != nullptr,
                              id, "DriverSessionManager::open failed");
        // As drivers_test.cpp open_test_mgr: a stand-in wall that leaves the launch spec as built.
        mgr->set_wall_wrapper([](const SessionConfig&, const HarnessLaunchOptions&, std::vector<std::string>&,
                                 std::vector<int>&) { return Status::ok(); });
        // The shipped library (nexus_app_drivers) starts a Mock driver only for the admin seat, and only the drivers'
        // own tests may link the test build that allows more (app/drivers/cmake/app_drivers_inputs.cmake). Every
        // made-up AI here is admin; admin changes only the start decision (sessions.cpp:1071-1083), not the turn,
        // steer, credits or persist paths these checks drive.
        mgr->set_admin_authority([](const std::string&) { return true; });
    }

    void add_session(const char* id, const std::string& sid, const std::string& account) {
        SessionConfig cfg;
        cfg.session_id = sid;
        cfg.ai_name = sid;
        cfg.harness = Harness::Mock;
        cfg.account = account;
        cfg.binary = "/bin/mock";
        after_commit::require(mgr->create_or_update_session(cfg).is_ok(), id, "create_or_update_session failed");
    }

    void feed(const proto::DriverMessage& msg) { host.enqueue_stdout_all(proto::encode_driver_message(msg)); }

    std::size_t writes_containing(std::string_view needle) const {
        std::size_t n = 0;
        for (const auto& w : writes) n += w.find(needle) != std::string::npos ? 1u : 0u;
        return n;
    }
};

std::string yes_no(bool b) { return b ? "true" : "false"; }

// DRV-1, app/drivers/sessions.cpp:1445 (write_line) before 1473-1486 (persist_record, retry, quarantine), in
// open_turn_internal. Applied early: the turn line reaches the harness before the open turn is stored; on the failed
// commit the driver is killed and the caller told it failed, so the bus delivers the message again.
// Right outcome: when the open's commit fails, nothing was written to the harness. (Whether the driver then runs on
// or the engine fails stop, as v1 does, is the fix's choice: the check does not look.)
// Model: AppDrivers.tla OpenHumanTurn/TakeQueued send and store in one step; witness: an open with commitOk=FALSE that
// sets sent'[s]=TRUE must violate NoUnrecordedSend (sent => stored).
void drv1_open_turn_writes_before_commit() {
    const char* id = "DRV-1";
    Rig rig(id, "after-commit-drv1");
    rig.add_session(id, "drv1", "");
    after_commit::require(rig.mgr->start_driver("drv1").is_ok(), id, "start_driver failed");
    after_commit::require(rig.writes.empty(), id, "a Mock driver wrote a line at start");

    rig.mem.fail_next_write(4);
    std::uint64_t turn = 0;
    const Status st = rig.mgr->submit_prompt("drv1", "peer hello from a made-up friend", &turn, /*is_peer=*/true, 1);
    after_commit::require(rig.store->failed(), id, "injected write never reached a commit");

    const bool ok = !st.is_ok() && rig.writes.empty();
    after_commit::check("DRV-1 app/drivers/sessions.cpp:1499", ok,
                        "open's commit fails -> the prompt fails and no line was written to the harness",
                        "submit ok=" + yes_no(st.is_ok()) + ", lines written=" + std::to_string(rig.writes.size()) +
                            " (" + st.message() + ")");
}

// DRV-2, app/drivers/sessions.cpp:1745 (write_line) and 1754 (pop_front) in push_pending_steers, committed only at
// 1866 in steer_open_turn. Applied early: the steer reaches the harness before it is stored; the caller (the bus) is
// told it failed and sends it again.
// Right outcome: when the steer's commit fails, the steer was not written (only the turn's own line is).
// Model: AppDrivers.tla SteerWrite(s, TRUE) has no commit; witness: SteerWrite with commitOk=FALSE that sets
// steerLive' while told="failed" must violate NoPhantomFailure.
void drv2_steer_writes_before_commit() {
    const char* id = "DRV-2";
    Rig rig(id, "after-commit-drv2");
    rig.add_session(id, "drv2", "");
    std::uint64_t turn = 0;
    after_commit::require(rig.mgr->submit_prompt("drv2", "first made-up prompt", &turn, false, 1).is_ok() && turn != 0,
                          id, "the first turn did not open");
    after_commit::require(rig.writes.size() == 1, id, "the first turn did not write exactly one line");

    rig.mem.fail_next_write(4);
    const Status st = rig.mgr->steer_open_turn("drv2", "made-up peer steer", /*person=*/false, nullptr, 2);
    after_commit::require(rig.store->failed(), id, "injected write never reached a commit");

    const bool ok = !st.is_ok() && rig.writes.size() == 1;
    after_commit::check("DRV-2 app/drivers/sessions.cpp:1916", ok,
                        "steer's commit fails -> steer refused and never written (1 line: the turn)",
                        "steer ok=" + yes_no(st.is_ok()) + ", lines written=" + std::to_string(rig.writes.size()) +
                            " (" + st.message() + ")");
}

// DRV-3, app/drivers/sessions.cpp:2064 ((void)CreditsBook::record_back), 2072 ((void)persist_session of each sibling),
// 2079 (send_automated_wake) in clear_account_credits, reached from mark_turn_answered on sib1's first reply text.
// Applied early: the account's hold is lifted in memory and a sibling AI's harness is sent a wake turn whatever the
// commits said; that wake's own commit then fails and the sibling's driver is killed.
// Right outcome: with the hold's release not stored, no wake is written to the sibling. (What then happens to the
// sibling's driver, or to the engine, is the fix's choice: the check does not look.)
// Model: not modelled (AppDrivers.tla has no account book; CompleteTurnOk/MeterUpdate are per session); witness: a
// two-session variant where s1's answer with commitOk=FALSE fires LiftCreditHoldWake(s2) must violate
// NothingSentUnlessStored.
// Setup copied from app/drivers/tests/drivers_test.cpp:3769-3793.
void drv3_account_credits_wake_siblings_regardless() {
    const char* id = "DRV-3";
    Rig rig(id, "after-commit-drv3");
    rig.add_session(id, "sib1", "made-up-shared-account");
    rig.add_session(id, "sib2", "made-up-shared-account");

    std::uint64_t t_sib2 = 0;
    after_commit::require(rig.mgr->submit_prompt("sib2", "made-up work", &t_sib2, false, 1).is_ok() && t_sib2 != 0, id,
                          "sib2's turn did not open");
    {
        proto::Error limit;
        limit.turn = t_sib2;
        limit.code = proto::ErrorCode::UsageLimit;
        limit.resets_at = 9999;
        rig.feed(limit);
    }
    after_commit::require(rig.mgr->poll_session("sib2", 0, 1000).is_ok(), id, "sib2's usage-limit poll failed");
    const SessionSnapshot* sib2 = rig.mgr->session("sib2");
    after_commit::require(sib2 != nullptr && sib2->credits.out() && sib2->driver_down && sib2->queue.size() == 1 &&
                              sib2->driver_alive,
                          id, "sib2 is not held out of credits with its request waiting and its driver running");

    std::uint64_t t_sib1 = 0;
    after_commit::require(rig.mgr->submit_prompt("sib1", "made-up probe", &t_sib1, false, 1500).is_ok() && t_sib1 != 0,
                          id, "sib1's turn did not open");
    const std::size_t before = rig.writes.size();
    after_commit::require(before == 2, id, "expected two turn lines before the reply");

    rig.mem.fail_next_write(4);
    {
        proto::Text text;
        text.turn = t_sib1;
        text.delta = "made-up reply";
        rig.feed(text);
    }
    const Status poll = rig.mgr->poll_session("sib1", 0, 2000);
    after_commit::require(rig.store->failed(), id, "injected write never reached a commit");

    const std::size_t wakes = rig.writes_containing("made-up work") - 1;     // its first writing was the turn itself
    const bool ok = wakes == 0;
    after_commit::check("DRV-3 app/drivers/sessions.cpp:2205", ok,
                        "hold release not stored -> no wake written to sib2",
                        "wake lines written=" + std::to_string(wakes) + ", sib1 poll ok=" + yes_no(poll.is_ok()));
}

// DRV-4, app/drivers/sessions.cpp:2411-2443 (turn closed, answered, RETURNED confirmed, steers requeued in memory)
// before 2444-2445 (persist_session; return on failure), in apply_driver_message's Done handler; the engine then shows
// the closed turn and tells the bus turn_open=false (engine.cpp:3115-3136) although the store still has it open.
// Right outcome, as the harness sees it: when the Done's commit fails, nothing more is written to the harness. A prompt
// queued behind the turn, and one that arrives after, must not reach it while the store still has the turn open.
// (Memory ahead of the store shows here: today the turn is closed in memory, so the next prompt opens a turn.)
// Model: AppDrivers.tla CompleteTurnOk closes in one step; witness: CompleteTurnOk with commitOk=FALSE that sets
// openTurns'[s]=0 while stored.openTurns[s]=1 must violate MemoryIsStored.
void drv4_done_closes_turn_before_commit() {
    const char* id = "DRV-4";
    Rig rig(id, "after-commit-drv4");
    rig.add_session(id, "drv4", "");
    std::uint64_t turn = 0;
    after_commit::require(rig.mgr->submit_prompt("drv4", "made-up prompt", &turn, false, 1).is_ok() && turn != 0, id,
                          "the turn did not open");
    std::uint64_t queued_turn = 1;
    after_commit::require(rig.mgr->submit_prompt("drv4", "made-up queued prompt", &queued_turn, false, 2).is_ok() &&
                              queued_turn == 0,
                          id, "the second prompt was not queued behind the open turn");
    after_commit::require(rig.writes.size() == 1, id, "the open turn did not write exactly one line");

    rig.mem.fail_next_write(4);
    {
        proto::Done done;
        done.turn = turn;
        done.outcome = proto::Outcome::Ok;
        rig.feed(done);
    }
    const Status poll = rig.mgr->poll_session("drv4", 0, 1000);
    after_commit::require(rig.store->failed(), id, "injected write never reached a commit");
    // What the engine does next: poll again, and hand over the next peer message.
    const Status poll2 = rig.mgr->poll_session("drv4", 0, 1100);
    std::uint64_t third_turn = 0;
    const Status third = rig.mgr->submit_prompt("drv4", "made-up later prompt", &third_turn, true, 1200);

    const bool ok = rig.writes.size() == 1;
    after_commit::check("DRV-4 app/drivers/sessions.cpp:2632", ok,
                        "Done's commit fails -> neither the queued prompt nor a later one is written (1 line: the turn)",
                        "poll ok=" + yes_no(poll.is_ok()) + ", second poll ok=" + yes_no(poll2.is_ok()) +
                            ", later submit ok=" + yes_no(third.is_ok()) + ", lines written=" +
                            std::to_string(rig.writes.size()));
}

}  // namespace

int main() {
    drv1_open_turn_writes_before_commit();
    drv2_steer_writes_before_commit();
    drv3_account_credits_wake_siblings_regardless();
    drv4_done_closes_turn_before_commit();
    return after_commit::finish("v1_parity_after_commit_drivers");
}
