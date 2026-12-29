// Row 1.19: the sweeps of an AI's nexus_ssh jobs on other machines and what it is told of them (app/engine/job_sweeps.h),
// with no process, thread, socket or real clock: the ledger's store is in memory, and what a machine says is the test's.
// v1.0.80: drivers/rpc/nexus_rpc/broker_tools.py sweep_ssh_jobs and reconcile_summary, src/sync/ledger.cpp renderLedger.
#include "app/broker/ssh_github.h"
#include "app/broker/ssh_job.h"
#include "app/engine/job_sweeps.h"
#include "app/engine/jobs_store.h"
#include "tests/check.h"

#include <map>
#include <memory>
#include <string>
#include <vector>

using namespace nexus::app;
using broker::ssh_job::MachineAnswer;
using broker::ssh_job::MachineSays;

namespace {

const std::string kJob = "00000000000000a1";

class Store : public jobs::MemoryOwnedStore {
public:
    bool keep = false;
    int writes_left = -1;  // of rows, before every one is lost; -1: all are kept
    jobs::Status remove(const std::string& owner, const std::string& id) override {
        return keep ? jobs::Status{jobs::Code::os, 0, "the disk is full"} : MemoryOwnedStore::remove(owner, id);
    }
    jobs::Status upsert(const jobs::OwnedEntry& e) override {
        if (writes_left == 0) return jobs::Status{jobs::Code::os, 0, "the server is gone"};
        if (writes_left > 0) --writes_left;
        return MemoryOwnedStore::upsert(e);
    }
};

using Untold = engine::JobSweeps::Untold;

// The broker's nexus_ssh on the server's ledger, and the sweeps over it, as the engine puts them together.
struct Rig {
    jobs::ManualClock& clock;
    jobs::AuditLog audit;
    jobs::OwnedLedger ledger;
    engine::StoredOwnedWork stored;
    broker::OwnedWorkLedger mine;
    std::vector<engine::JobSweeps::Answer> asked;
    engine::JobSweeps sweeps;
    Rig(jobs::ManualClock& c, Store& store, Untold* untold = nullptr)
        : clock(c),
          audit(c),
          ledger(c, audit, &store),
          stored(ledger, c),
          sweeps(ledger,
                 [this](const std::string& ai, const std::string& host, const std::string& job, engine::JobSweeps::Answer a) {
                     CHECK(ai == "bo" && host == "bench1" && job == kJob);
                     asked.push_back(std::move(a));
                     return true;
                 },
                 [&c] { return c.now_seconds(); }, untold ? *untold : Untold{},
                 [untold](const std::string& ai, const std::vector<std::string>& lines) {
                     if (untold == nullptr) return;
                     if (lines.empty()) untold->erase(ai);
                     else (*untold)[ai] = lines;
                 }) {
        mine.set_host(&stored);
        CHECK_OK(ledger.load());
    }
    std::string finish(const broker::CommandOutput& out, const std::string& action = "run",
                       const std::string& session_id = "2") {
        broker::CallerContext caller;
        caller.ai_name = "bo";
        caller.session_id = session_id;
        broker::BrokerRunPlan plan;
        plan.action = action;
        plan.target = "bench1";
        plan.ssh_job = kJob;
        plan.ssh_command = "ninja -C build";
        plan.timeout_seconds = 60;
        return broker::finish_ssh(caller, plan, out, mine).text;
    }
    // A run whose job outlived its call.
    bool declare();
    std::size_t held() const { return ledger.list("bo").size(); }
    void sweep() {
        sweeps.turn_edge("bo");
        sweeps.tick();
    }
    void say(MachineSays says, const char* exit = "0") {
        CHECK(asked.size() == 1);
        if (asked.empty()) return;
        const auto give = std::move(asked.back());
        asked.clear();
        give(MachineAnswer{says, exit});
    }
    std::string line() {
        const std::vector<std::string> all = sweeps.lines("bo");
        CHECK(all.size() == 1);
        return all.empty() ? std::string() : all[0];
    }
};

broker::CommandOutput ssh_said(int code, const std::string& text) {
    broker::CommandOutput out;
    out.exit_code = code;
    out.stdout_text = text;
    return out;
}

bool Rig::declare() {
    (void)finish(ssh_said(0, "nexus-job-started " + kJob + "\nnexus-job-running " + kJob + " 0\n"));
    return held() == 1;
}

bool has(const std::string& text, const std::string& part) { return text.find(part) != std::string::npos; }

void test_a_job_is_on_the_ledger_in_one_write_with_its_machine() {
    jobs::ManualClock clock;
    Store store;
    store.writes_left = 1;  // the server dies after the first
    {
        Rig dies(clock, store);
        (void)dies.declare();
    }
    store.writes_left = -1;
    Rig r(clock, store);
    CHECK(r.held() == 1);
    CHECK(r.ledger.list("bo")[0].session == 2);
    CHECK(r.line().rfind("own-1: nexus_ssh job " + kJob + " on bench1: ninja -C build (declared ", 0) == 0);
    CHECK(has(r.line(), "). To stop: nexus_ssh action wait, host bench1, job " + kJob + ". Its state now: unknown to nexus"));
    CHECK(r.sweeps.lines("ada").empty());
    r.sweep();
    r.say(MachineSays::exited);
    CHECK(r.held() == 0);
}

void test_the_summary_says_what_the_machine_said() {
    jobs::ManualClock clock;
    Store store;
    Rig r(clock, store);
    CHECK(r.declare());
    r.sweep();
    r.say(MachineSays::running);
    CHECK(has(r.line(), "still running there. Wait for it with nexus_ssh action wait, host bench1, job " + kJob));
    r.sweep();
    r.say(MachineSays::unreached);
    CHECK(r.held() == 1 && has(r.line(), "bench1 did not answer"));
    r.sweep();
    r.say(MachineSays::exited, "3");
    CHECK(r.held() == 0);
    CHECK(has(r.line(), "exited with status 3; nexus released own-1. nexus_ssh action wait, host bench1, job " + kJob +
                            " gives its output; do not start it again"));
    const std::string ended = r.line();
    r.sweeps.told("ada", {ended});
    r.sweeps.told("bo", {"another line"});
    CHECK(r.line() == ended);  // until it was told
    r.sweeps.told("bo", {ended});
    CHECK(r.sweeps.lines("bo").empty());
    CHECK(r.declare());
    r.sweep();
    r.say(MachineSays::exited, "killed");
    CHECK(has(r.line(), "ended with no exit code (its process was killed)"));
    r.sweeps.told("bo", r.sweeps.lines("bo"));
    CHECK(r.declare());
    r.sweep();
    r.say(MachineSays::unknown);
    CHECK(r.held() == 0 && has(r.line(), "bench1 has no record of it"));
}

void test_an_end_is_told_after_a_restart() {
    jobs::ManualClock clock;
    Store store;
    Untold untold;
    std::string ended;
    {
        Rig dies(clock, store, &untold);
        CHECK(dies.declare());
        dies.sweep();
        dies.say(MachineSays::exited, "7");
        ended = dies.line();
    }  // before any summary
    {
        Rig r(clock, store, &untold);
        CHECK(r.held() == 0 && r.line() == ended && has(ended, "exited with status 7"));
        r.sweeps.told("bo", {ended});
    }
    Rig r(clock, store, &untold);
    CHECK(r.sweeps.lines("bo").empty() && untold.empty());
}

void test_an_end_the_ledger_does_not_take_is_told_once() {
    jobs::ManualClock clock;
    Store store;
    Untold untold;
    {
        Rig r(clock, store, &untold);
        CHECK(r.declare());
        r.sweep();
        store.keep = true;
        r.say(MachineSays::exited);
        store.keep = false;
        CHECK(r.held() == 1 && has(r.line(), "exited with status 0. "));  // still there, and told as it is
    }
    Rig r(clock, store, &untold);  // as after a server that died between the two
    CHECK(r.held() == 1 && has(r.line(), "unknown to nexus"));
    r.sweep();
    r.say(MachineSays::exited);
    CHECK(r.held() == 0 && has(r.line(), "nexus released own-1"));
}

void test_what_the_ai_took_off_itself_is_not_told() {
    jobs::ManualClock clock;
    Store store;
    Rig r(clock, store);
    CHECK(r.declare());
    r.sweep();
    (void)r.finish(ssh_said(0, "nexus-job-exit " + kJob + " 0 0\n"), "wait");
    CHECK(r.held() == 0);
    r.say(MachineSays::exited);
    CHECK(r.sweeps.lines("bo").empty());
}

void test_every_turn_edge_is_seen() {
    jobs::ManualClock clock;
    Store store;
    Rig r(clock, store);
    CHECK(r.declare());
    const auto asks = [&r](std::uint64_t open, std::uint64_t next) {
        r.sweeps.turn_seen("bo", "7", open, next);
        r.sweeps.tick();
        const bool asked = !r.asked.empty();
        if (asked) r.say(MachineSays::running);
        return asked;
    };
    CHECK(!asks(0, 1));  // first seen, no turn
    CHECK(asks(1, 1));   // opened between two polls
    CHECK(!asks(1, 1));
    CHECK(asks(0, 2));   // ended
    CHECK(asks(0, 3));   // began and ended between two polls
    CHECK(!asks(0, 3));
    r.sweeps.turn_seen("bo", "8", 4, 4);  // another session, first seen in a turn
    r.sweeps.tick();
    CHECK(r.asked.size() == 1);
}

void test_a_pause_drops_answers_and_ends_by_itself() {
    jobs::ManualClock clock;
    Store store;
    Rig r(clock, store);
    CHECK(r.declare());
    r.sweep();
    CHECK(r.asked.size() == 1);
    r.sweeps.pause(60);
    r.say(MachineSays::exited);
    CHECK(r.held() == 1);
    clock.advance(59);
    r.sweeps.pause(60);  // an upgrade tried again
    clock.advance(59);
    r.sweep();
    CHECK(r.asked.empty());
    clock.advance(1);
    r.sweeps.tick();  // with no new turn
    r.say(MachineSays::exited);
    CHECK(r.held() == 0);
}

void test_an_edge_waits_for_the_ask_under_way() {
    jobs::ManualClock clock;
    Store store;
    Rig r(clock, store);
    CHECK(r.declare());
    r.sweep();
    r.sweep();
    CHECK(r.asked.size() == 1);
    r.say(MachineSays::running);
    CHECK(r.asked.empty());
    r.sweeps.tick();
    CHECK(r.asked.size() == 1);  // the edge's own
    clock.advance(119);
    r.sweeps.turn_edge("bo");
    r.sweeps.tick();
    CHECK(r.asked.size() == 1);
    clock.advance(1);
    r.sweeps.tick();
    CHECK(r.asked.size() == 2);  // one never answered holds up no other for ever
}

void test_a_machine_that_does_not_answer_holds_up_nobody_else() {
    jobs::ManualClock clock;
    jobs::AuditLog audit(clock);
    jobs::OwnedLedger ledger(clock, audit);
    std::map<std::string, engine::JobSweeps::Answer> asked;  // by machine
    engine::JobSweeps sweeps(ledger,
                             [&asked](const std::string&, const std::string& host, const std::string&, engine::JobSweeps::Answer a) {
                                 asked[host] = std::move(a);
                                 return true;
                             },
                             [&clock] { return clock.now_seconds(); });
    jobs::OwnedEntry made;
    CHECK_OK(ledger.note_ssh_job_started("ada", "silent", "00000000000000a1", "x", made));
    CHECK_OK(ledger.note_ssh_job_started("bo", "bench1", "00000000000000b1", "x", made));
    sweeps.turn_edge("ada");
    sweeps.turn_edge("bo");
    sweeps.tick();
    CHECK(asked.size() == 2);  // ada's ask is never answered
    asked["bench1"](MachineAnswer{MachineSays::exited, "0"});
    CHECK(ledger.list("bo").empty() && sweeps.lines("bo").size() == 1);
    sweeps.turn_edge("bo");
    sweeps.tick();
    CHECK(ledger.list("ada").size() == 1);
}

void test_a_turn_with_a_summary_waits_for_what_the_machine_says() {
    jobs::ManualClock clock;
    Store store;
    Rig r(clock, store);
    CHECK(!r.sweeps.turn_waits("bo", "7"));  // no job
    CHECK(r.declare());
    CHECK(r.sweeps.turn_waits("bo", "7"));
    r.sweeps.tick();
    CHECK(r.sweeps.turn_waits("bo", "7") && !r.sweeps.turn_waits("ada", "9"));
    r.say(MachineSays::running);
    CHECK(!r.sweeps.turn_waits("bo", "7"));
    CHECK(has(r.line(), "Its state now, asked of bench1 as this turn began: still running there."));
    r.sweeps.turn_seen("bo", "7", 1, 1);  // it opened
    r.sweeps.turn_seen("bo", "7", 0, 2);
    // A machine that does not answer: thirty seconds, and what was said before is not said as if it were true now.
    CHECK(r.sweeps.turn_waits("bo", "7"));
    r.sweeps.tick();
    clock.advance(29);
    CHECK(r.sweeps.turn_waits("bo", "7"));
    clock.advance(1);
    CHECK(!r.sweeps.turn_waits("bo", "7") && has(r.line(), "unknown to nexus"));
    // The person's stop: the job runs on, and is not told of.
    r.sweeps.forget("bo");
    CHECK(r.sweeps.lines("bo").size() == 1);
}

void test_a_run_cut_by_a_stop_keeps_its_job() {
    jobs::ManualClock clock;
    Store store;
    Rig r(clock, store);
    broker::CommandOutput out;
    out.spawn_error = "the AI was stopped";
    CHECK(!has(r.finish(out), kJob) && r.held() == 0);  // ssh was never started
    out.interrupted = true;
    CHECK(has(r.finish(out), "(remote nexus_ssh job " + kJob + " on bench1 continues running in the background)"));
    CHECK(r.held() == 1);
    r.sweep();
    r.say(MachineSays::exited);
    CHECK(r.held() == 0);
}

void test_a_noisy_shell_does_not_hide_a_jobs_state() {
    const std::string noise = "1\n2\n3\n4\n5\n6\n7\n8\n9\n";
    using broker::ssh_job::read_machine_answer;
    CHECK(read_machine_answer(0, noise + "nexus-job-exit " + kJob + " 7 0\n", kJob).exit == "7");
    CHECK(read_machine_answer(0, noise + "nexus-job-unknown " + kJob + "\n", kJob).says == MachineSays::unknown);
    CHECK(read_machine_answer(0, noise + "nexus-job-exit 00000000000000ff 0 0\n", kJob).says == MachineSays::unreached);
    CHECK(read_machine_answer(0, noise + "nexus-job-exit " + kJob + " 7 0\n").says == MachineSays::unreached);
}

void test_the_audit_log_holds_no_command() {
    jobs::ManualClock clock;
    Store store;
    Rig r(clock, store);
    CHECK(r.declare());
    CHECK(!r.audit.entries().empty());
    for (const auto& e : r.audit.entries()) CHECK(e.detail.find("ninja") == std::string::npos);
}

void test_a_stopped_ai_declares_neither_work_nor_ssh_job() {
    jobs::ManualClock clock;
    Store store;
    bool stopped = false;
    jobs::AuditLog audit(clock);
    jobs::OwnedLedger ledger(clock, audit, &store);
    CHECK_OK(ledger.load());
    engine::StoredOwnedWork stored(ledger, clock, [&stopped](const std::string& ai) { return ai == "bo" && stopped; });
    broker::OwnedWorkLedger mine;
    mine.set_host(&stored);

    std::string id, why;
    CHECK(mine.declare("bo", "before stop", "", "", id, why, 2));
    CHECK(id == "own-1");

    stopped = true;
    std::string late_id, late_why;
    CHECK(!mine.declare("bo", "late work", "", "", late_id, late_why, 2));
    CHECK(has(late_why, "not while it is being stopped"));

    broker::CallerContext caller;
    caller.ai_name = "bo";
    caller.session_id = "2";
    broker::BrokerRunPlan plan;
    plan.action = "run";
    plan.target = "bench1";
    plan.ssh_job = kJob;
    plan.ssh_command = "ninja -C build";
    plan.timeout_seconds = 60;
    (void)broker::finish_ssh(caller, plan, ssh_said(0, "nexus-job-started " + kJob + "\nnexus-job-running " + kJob + " 0\n"), mine);
    CHECK(mine.list("bo").size() == 1);
    CHECK(mine.release("bo", "own-1", why));
    CHECK(mine.list("bo").empty());
}

}  // namespace

int main() {
    test_a_job_is_on_the_ledger_in_one_write_with_its_machine();
    test_the_summary_says_what_the_machine_said();
    test_an_end_is_told_after_a_restart();
    test_an_end_the_ledger_does_not_take_is_told_once();
    test_what_the_ai_took_off_itself_is_not_told();
    test_every_turn_edge_is_seen();
    test_a_pause_drops_answers_and_ends_by_itself();
    test_an_edge_waits_for_the_ask_under_way();
    test_a_noisy_shell_does_not_hide_a_jobs_state();
    test_the_audit_log_holds_no_command();
    test_a_run_cut_by_a_stop_keeps_its_job();
    test_a_turn_with_a_summary_waits_for_what_the_machine_says();
    test_a_machine_that_does_not_answer_holds_up_nobody_else();
    test_a_stopped_ai_declares_neither_work_nor_ssh_job();
    return check::finish("app_job_sweeps_test");
}
