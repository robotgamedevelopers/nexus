// Unit tests of an upgrade's drain (swap row 3.10, app/drivers/upgrade_drain.h) over the real DriverSessionManager,
// an in-memory store and a fake process host: v1.0.80's drain (src/server/drain.h) as each case states it. No real
// time, no OS processes, no files.
#include "upgrade_drain.h"
#include "upgrade_drain_seat_host.h"

#include <cstdint>
#include <cstdio>
#include <memory>
#include <stdexcept>
#include <string>

namespace {

using namespace nexus::app::drivers;
using nexus::app::drivers::test::SeatHost;
namespace st = nexus::app::store;

constexpr std::uint64_t kLimit = 10 * 60 * 1000;  // v1.0.80 src/server/drain.h:33 (kDrainMs)

void need(bool ok, const char* what) {
    if (!ok) throw std::runtime_error(what);
}

std::string done_line(std::uint64_t turn) {
    proto::Done d;
    d.turn = turn;
    d.outcome = proto::Outcome::Ok;
    return proto::encode_driver_message(d);
}

// Two Mock sessions, both admin so the shipped library starts them unwalled; the wall is not this test's.
struct Rig {
    st::MemFs fs;
    std::unique_ptr<st::Store> store;
    SeatHost host;
    std::unique_ptr<DriverSessionManager> mgr;

    Rig() {
        need(st::Store::open(fs, "upgrade-drain", st::OpenOptions{}, store).is_ok(), "open the store");
        need(DriverSessionManager::open(*store, host, "srv-guid-upgrade-test", "/srv", mgr).is_ok(), "open drivers");
        mgr->set_admin_authority([](const std::string&) { return true; });
        mgr->set_wall_wrapper([](const SessionConfig&, const HarnessLaunchOptions&, std::vector<std::string>&,
                                 std::vector<int>&) { return Status::ok(); });
        for (const char* id : {"s1", "s2"}) {
            SessionConfig cfg;
            cfg.session_id = id;
            cfg.ai_name = std::string("ai-") + id;
            cfg.harness = Harness::Mock;
            cfg.account = "acct-test";
            cfg.binary = "/bin/mock-cli";
            cfg.account_home = std::string("/srv/") + id + "/home";
            cfg.project_dir = std::string("/srv/") + id + "/proj";
            need(mgr->create_or_update_session(cfg).is_ok(), "create a session");
        }
    }
    // A prompt, answered: the session's driver is left running and idle.
    void answered(const std::string& id, std::uint64_t now) {
        need(mgr->submit_prompt(id, "a prompt", nullptr, false).is_ok(), "submit a prompt");
        host.say(id, done_line(mgr->session(id)->open_turn));
        need(mgr->poll_session(id, 0, now).is_ok(), "poll the turn's end");
        need(mgr->session(id)->open_turn == 0 && mgr->driver_pid(id) > 0, "the driver is idle and running");
    }
    void open_turn(const std::string& id) {
        need(mgr->submit_prompt(id, "a long prompt", nullptr, false).is_ok() && mgr->session(id)->open_turn != 0,
             "a turn is open");
    }
};

// At the quiet point the idle drivers are ended gently: input closed, the ask waits; each exits and is reaped
// quietly; the next ask hands over and ends the drain (its deadline cleared).
void test_quiet_point_ends_gently() {
    Rig r;
    r.answered("s1", 1000);
    r.answered("s2", 1000);
    UpgradeDrain drain(kLimit);
    auto a = drain.ask(*r.mgr, 2000);
    need(a.verdict == UpgradeDrain::Verdict::wait && !a.work && !a.stop_failed, "the first quiet ask waits");
    for (const char* id : {"s1", "s2"}) {
        need(r.host.find(id) != nullptr && r.host.find(id)->input_closed && !r.host.find(id)->exited,
             "each idle driver's input was closed, and it was not killed");
        need(r.mgr->upgrade_work(id) == DriverSessionManager::kUpgradeWorkEnding, "each is ending");
    }
    need(drain.ask(*r.mgr, 2500).verdict == UpgradeDrain::Verdict::wait, "an ask while they end waits");
    r.host.exit("s1");
    need(r.mgr->poll_session("s1", 0, 2600).is_ok(), "reap s1");
    // s2 never exits by itself: at v1's endGrace the exit path ends it anyway.
    need(r.mgr->poll_session("s2", 0, 2000 + DriverSessionManager::kUpgradeEndGraceMs - 1).is_ok(), "poll s2");
    need(r.mgr->driver_pid("s2") > 0, "s2 is given the whole endGrace");
    need(r.mgr->poll_session("s2", 0, 2000 + DriverSessionManager::kUpgradeEndGraceMs).is_ok(), "poll s2 again");
    for (const char* id : {"s1", "s2"}) {
        const SessionSnapshot* s = r.mgr->session(id);
        need(r.mgr->driver_pid(id) <= 0 && !s->driver_alive && !s->durable_live && !s->driver_down &&
                 s->return_owed == 0 && !s->last_turn_errored,
             "each ended quietly: not live, not down, nothing owed, no error");
    }
    a = drain.ask(*r.mgr, 5000);
    need(a.verdict == UpgradeDrain::Verdict::hand_over && drain.deadline_ms() == 0,
         "with none left running the ask hands over, and the drain is over");
}

// A quiet stop writes the record first: a failed write stops nothing, and the next ask tries again rather than
// taking the driver for gone.
void test_failed_write_stops_nothing() {
    Rig r;
    r.answered("s1", 1000);
    UpgradeDrain drain(kLimit);
    r.fs.fail_next_write();
    auto a = drain.ask(*r.mgr, 2000);
    need(a.verdict == UpgradeDrain::Verdict::wait && a.stop_failed, "a failed quiet stop answers wait");
    need(r.host.find("s1") != nullptr && !r.host.find("s1")->input_closed && r.mgr->driver_pid("s1") > 0 &&
             r.mgr->upgrade_work("s1").empty() && r.mgr->session("s1")->driver_alive,
         "the driver runs on untouched");
    // The store stays failed after a failed write (store_test.cpp), so the retry fails again: never a hand over
    // over a driver whose record still says live.
    a = drain.ask(*r.mgr, 3000);
    need(a.verdict == UpgradeDrain::Verdict::wait && a.stop_failed && r.mgr->driver_pid("s1") > 0,
         "the next ask tries the stop again, and still hands nothing over");
}

// Work holds the drain: nothing is stopped before the quiet point, and at the deadline the drain is withdrawn.
void test_work_waits_then_withdraws() {
    Rig r;
    r.answered("s2", 1000);
    r.open_turn("s1");
    UpgradeDrain drain(kLimit);
    auto a = drain.ask(*r.mgr, 2000);
    need(a.verdict == UpgradeDrain::Verdict::wait && a.work, "the drain waits for the open turn");
    need(!r.host.find("s2")->input_closed && r.mgr->upgrade_work("s2").empty(),
         "the idle driver beside the work runs on (v1 server.cpp:1591-1598)");
    a = drain.ask(*r.mgr, 2000 + kLimit - 1);
    need(a.verdict == UpgradeDrain::Verdict::wait, "a millisecond before the deadline it still waits");
    a = drain.ask(*r.mgr, 2000 + kLimit);
    need(a.verdict == UpgradeDrain::Verdict::withdrawn && drain.deadline_ms() == 0 &&
             r.mgr->session("s1")->open_turn != 0,
         "at the deadline the drain is withdrawn and the turn runs on");
    need(r.mgr->stop_idle_for_upgrade("s1", 0).code() == Status::Code::Conflict, "a session at work is never stopped");
}

// A drain past its deadline that nobody asked about for a whole drain is over: the next ask starts a new one.
void test_unasked_expired_drain_is_new() {
    Rig r;
    r.open_turn("s1");
    UpgradeDrain drain(kLimit);
    need(drain.ask(*r.mgr, 1000).verdict == UpgradeDrain::Verdict::wait, "a drain starts and waits");
    const std::uint64_t later = 1000 + 5 * kLimit;
    const auto a = drain.ask(*r.mgr, later);
    need(a.verdict == UpgradeDrain::Verdict::wait && drain.deadline_ms() == later + kLimit,
         "hours later the ask is a new drain with its own deadline, not withdrawn");
}

}  // namespace

int main() {
    try {
        test_quiet_point_ends_gently();
        test_failed_write_stops_nothing();
        test_work_waits_then_withdraws();
        test_unasked_expired_drain_is_new();
    } catch (const std::exception& ex) {
        std::fprintf(stderr, "app_drivers_upgrade_drain_test: FAIL: %s\n", ex.what());
        return 1;
    }
    std::printf("app_drivers_upgrade_drain_test: 4 cases passed\n");
    return 0;
}
