// Rows 1.12, 1.19: the one job ledger (app/engine/job_ledger.h), with no process, thread, socket or real clock: what
// each end of a nexus_ssh run does to the caller's ledger, a restart, and the sweeps' judgement of "no record of it".
// v1.0.80: drivers/rpc/nexus_rpc/broker_tools.py _record_ssh_ledger, src/sync/ledger.cpp renderLedger.
#include "app/broker/ssh_github.h"
#include "app/broker/ssh_job.h"
#include "app/engine/job_ledger.h"
#include "tests/check.h"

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
    bool refuse = false, keep = false;
    jobs::Status remove(const std::string& owner, const std::string& id) override {
        return keep ? jobs::Status{jobs::Code::os, 0, "the disk is full"} : MemoryOwnedStore::remove(owner, id);
    }
    jobs::Status upsert(const jobs::OwnedEntry& e) override {
        return refuse ? jobs::Status{jobs::Code::os, 0, "the disk is full"} : MemoryOwnedStore::upsert(e);
    }
};

struct Rig {
    jobs::ManualClock& clock;
    jobs::AuditLog audit;
    jobs::OwnedLedger ledger;
    engine::EngineOwnedLedger mine;
    std::vector<engine::JobSweeps::Answer> asked;
    engine::JobSweeps sweeps;
    Rig(jobs::ManualClock& c, Store& store)
        : clock(c),
          audit(c),
          ledger(c, audit, &store),
          mine(ledger, [&c] { return c.now_seconds(); }),
          sweeps(ledger,
                 [this](const std::string&, const std::string&, const std::string&, engine::JobSweeps::Answer a) {
                     asked.push_back(std::move(a));
                     return true;
                 },
                 [this](const std::string& a, const std::string& h, const std::string& j) { return mine.call_ended(a, h, j); },
                 [&c] { return c.now_seconds(); }) {
        CHECK_OK(ledger.load());
    }
    std::string finish(const broker::CommandOutput& out, const std::string& action = "run") {
        broker::CallerContext caller;
        caller.ai_name = "bo";
        broker::BrokerRunPlan plan;
        plan.action = action;
        plan.target = "bench1";
        plan.ssh_job = kJob;
        plan.ssh_command = "ninja -C build";
        plan.timeout_seconds = 60;
        return broker::finish_ssh(caller, plan, out, mine).text;
    }
    bool declare() {
        std::string why;
        return mine.ssh_job_started("bo", "bench1", kJob, "ninja -C build", why);
    }
    std::size_t held() const { return ledger.list("bo").size(); }
    void sweep() {
        sweeps.turn_edge("bo");
        sweeps.tick();
    }
    void say(MachineSays says) {
        CHECK(asked.size() == 1);
        if (asked.empty()) return;
        const auto give = std::move(asked.back());
        asked.clear();
        give(MachineAnswer{says, "0"});
    }
};

broker::CommandOutput ssh_said(int code, const std::string& text) {
    broker::CommandOutput out;
    out.exit_code = code;
    out.stdout_text = text;
    return out;
}

void test_what_each_end_of_a_run_does() {
    struct Case {
        const char* name;
        broker::CommandOutput out;
        bool held;
        const char* words;
    };
    broker::CommandOutput late;
    late.timed_out = true;
    broker::CommandOutput stopped;
    stopped.spawn_error = "the AI was stopped";
    stopped.interrupted = true;
    broker::CommandOutput unspawned;
    unspawned.spawn_error = "the program did not start";
    const std::string started = "nexus-job-started " + kJob + "\n";
    const std::string noise = "1\n2\n3\n4\n5\n6\n7\n8\n9\n";
    const std::vector<Case> cases = {
        {"running", ssh_said(0, started + "nexus-job-running " + kJob + " 0\n"), true, "Still running on bench1"},
        {"ended", ssh_said(0, started + "nexus-job-exit " + kJob + " 0 0\n"), false, "Exit 0"},
        {"refused", ssh_said(1, "nexus-job-refused " + kJob + " no room\n"), false, "could not start"},
        {"no route", ssh_said(255, "ssh: connect to host 192.0.2.9 port 22: No route to host\n"), false, "No route"},
        {"host key", ssh_said(255, "Host key verification failed.\n"), false, "Host key"},
        {"no login", ssh_said(255, "bo@192.0.2.9: Permission denied (publickey).\n"), false, "Permission denied"},
        {"no shell", ssh_said(1, "This account is currently not available.\n"), false, "not available"},
        {"closed, before the login or after it", ssh_said(255, "Connection closed by 192.0.2.9 port 22\n"), true, "ended before"},
        {"ssh killed here", ssh_said(137, ""), true, "ended before"},
        {"noisy shell, running", ssh_said(0, noise + started + "nexus-job-running " + kJob + " 0\n"), true, "Still running on bench1"},
        {"noisy shell, ended", ssh_said(0, noise + started + "nexus-job-exit " + kJob + " 4 2\nhi"), false, "Exit 4"},
        {"noisy shell, cut", ssh_said(255, noise + started), true, "cut after"},
        {"cut after it began", ssh_said(255, started + "client_loop: send disconnect: Broken pipe\n"), true, "cut after"},
        {"cut with no word", ssh_said(255, "Connection to 192.0.2.9 closed by remote host.\n"), true, "ended before"},
        {"time ran out", late, true, kJob.c_str()},
        {"stopped", stopped, true, kJob.c_str()},
        {"not spawned", unspawned, false, "did not start"},
    };
    for (const Case& c : cases) {
        jobs::ManualClock clock;
        Store store;
        Rig r(clock, store);
        CHECK(r.declare() && r.held() == 1);
        const std::string text = r.finish(c.out);
        if ((r.held() == 1) != c.held || text.find(c.words) == std::string::npos) {
            std::fprintf(stderr, "%s: held %zu: %s\n", c.name, r.held(), text.c_str());
        }
        CHECK((r.held() == 1) == c.held);
        CHECK(text.find(c.words) != std::string::npos);
        // Whatever may still run is named, so that the AI can wait for it.
        CHECK(!c.held || text.find(kJob) != std::string::npos);
    }
}

void test_a_refused_declaration_does_not_fail_the_run_and_is_said() {
    jobs::ManualClock clock;
    Store store;
    Rig r(clock, store);
    store.refuse = true;
    CHECK(!r.declare());
    const std::string running = "nexus-job-started " + kJob + "\nnexus-job-running " + kJob + " 0\n";
    CHECK(r.finish(ssh_said(0, running)).find("not on your ledger: the disk is full") != std::string::npos);
    broker::CommandOutput late;
    late.timed_out = true;
    CHECK(r.finish(late).find("not on your ledger") != std::string::npos);
    store.refuse = false;
    CHECK(r.finish(late).find("not on your ledger") == std::string::npos && r.held() == 1);  // tried again
    CHECK(r.finish(ssh_said(0, running)).find("not on your ledger") == std::string::npos && r.held() == 1);
}

void test_a_restart_keeps_the_job_and_a_wait_settles_it() {
    jobs::ManualClock clock;
    Store store;
    {
        Rig dies(clock, store);
        const auto call = dies.mine.ssh_job_call("bo", "bench1", kJob);
        CHECK(dies.declare());
    }  // in the middle of the call: no reply was made
    Rig r(clock, store);
    CHECK(r.held() == 1);
    const std::vector<std::string> lines = engine::left_running_lines(r.ledger, "bo");
    CHECK(lines.size() == 1);
    if (!lines.empty()) {
        CHECK(lines[0].rfind("own-1: nexus_ssh job " + kJob + " on bench1: ninja -C build (declared ", 0) == 0);
        CHECK(lines[0].find("To stop: nexus_ssh action wait, host bench1, job " + kJob) != std::string::npos);
    }
    CHECK(engine::left_running_lines(r.ledger, "ada").empty());
    // One row, however often it is said to have started.
    CHECK(r.declare() && r.held() == 1);
    (void)r.finish(ssh_said(0, "nexus-job-exit " + kJob + " 0 0\n"), "wait");
    CHECK(r.held() == 0);
}

void test_a_sweep_settles_what_ended_and_doubts_an_early_no_record() {
    jobs::ManualClock clock;
    Store store;
    {
        Rig dies(clock, store);
        CHECK(dies.declare());
    }
    clock.advance(86400);  // the server was down a day: what counts is when it came back
    Rig r(clock, store);
    r.sweep();
    r.say(MachineSays::unknown);
    CHECK(r.held() == 1);
    clock.advance(engine::kNoRecordBelievedAfterSeconds - 1);
    r.sweep();
    r.say(MachineSays::unknown);
    CHECK(r.held() == 1);
    clock.advance(1);
    r.sweep();
    r.say(MachineSays::running);
    CHECK(r.held() == 1);
    r.sweep();
    r.say(MachineSays::unreached);
    CHECK(r.held() == 1);
    r.sweep();
    r.say(MachineSays::unknown);
    CHECK(r.held() == 0);
    CHECK(r.declare());
    r.sweep();
    r.say(MachineSays::exited);  // an end is believed at once
    CHECK(r.held() == 0);
}

void test_a_job_whose_call_is_open_is_not_asked() {
    jobs::ManualClock clock;
    Store store;
    Rig r(clock, store);
    auto call = r.mine.ssh_job_call("bo", "bench1", kJob);
    CHECK(r.declare());
    clock.advance(3600);
    r.sweep();
    CHECK(r.asked.empty() && r.held() == 1);
    call.reset();  // it ended now: doubted from here, not from the declaration
    r.sweep();
    r.say(MachineSays::unknown);
    CHECK(r.held() == 1);
    clock.advance(engine::kNoRecordBelievedAfterSeconds);
    r.sweep();
    r.say(MachineSays::unknown);
    CHECK(r.held() == 0);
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

void test_forty_jobs_one_after_another_all_come_off() {
    jobs::ManualClock clock;
    Store store;
    Rig r(clock, store);
    for (int i = 0; i < 40; ++i) {
        char job[24];
        std::snprintf(job, sizeof job, "%016x", i + 1);
        std::string why;
        CHECK(r.mine.ssh_job_started("bo", "bench1", job, "ninja -C build", why));
    }
    CHECK(r.held() == 40);
    std::string id, why;
    CHECK(r.mine.declare("bo", "my own", "", "", id, why));  // jobs take none of the AI's own places
    r.sweeps.turn_edge("bo");
    for (int sweep = 0; sweep < 2; ++sweep) {
        r.sweeps.tick();
        int asked = 0;
        while (!r.asked.empty()) {
            r.say(MachineSays::exited);
            ++asked;
        }
        CHECK(asked == (sweep == 0 ? 32 : 8));  // v1 SWEEP_MOST a sweep, ten minutes apart
        clock.advance(600);
    }
    CHECK(r.held() == 1);
    for (std::size_t i = 1; i < engine::kMaxOwnDeclarations; ++i) CHECK(r.mine.declare("bo", "more", "", "", id, why));
    CHECK(!r.mine.declare("bo", "one more", "", "", id, why) && why.find("You hold 32 declarations") == 0);
    CHECK(r.declare());  // and a job that runs is never refused
    CHECK(r.mine.release("bo", id.empty() ? "own-41" : id, why) && r.mine.declare("bo", "one more", "", "", id, why));
}

void test_the_summary_says_what_the_machine_said() {
    jobs::ManualClock clock;
    Store store;
    Rig r(clock, store);
    const auto line = [&r] {
        const std::vector<std::string> all = r.sweeps.lines("bo");
        CHECK(all.size() == 1);
        return all.empty() ? std::string() : all[0];
    };
    r.sweeps.turn_seen("bo", "7", 0, 1);
    CHECK(r.declare());
    CHECK(line().find("Its state now: unknown to nexus") != std::string::npos);
    r.sweep();
    r.say(MachineSays::running);
    CHECK(line().find("still running there. Wait for it with nexus_ssh action wait, host bench1, job " + kJob) != std::string::npos);
    r.sweep();
    r.say(MachineSays::unreached);
    CHECK(line().find("bench1 did not answer") != std::string::npos);
    r.sweep();
    r.say(MachineSays::exited);
    CHECK(r.held() == 0);
    CHECK(line().find("exited with status 0; nexus released own-1. ") != std::string::npos);
    CHECK(line().find("do not start it again") != std::string::npos);
    CHECK(r.sweeps.lines("ada").empty());
    r.sweeps.turn_seen("bo", "7", 1, 1);  // a turn that was told nothing (the person's own) takes nothing away
    const std::string ended = line();
    r.sweeps.told("ada", {ended});
    r.sweeps.told("bo", {"another line"});
    CHECK(line() == ended);
    r.sweeps.told("bo", {ended});
    CHECK(r.sweeps.lines("bo").empty());
    // One the AI took off itself while the machine was asked is not told as nexus's release.
    CHECK(r.declare());
    r.sweep();
    r.mine.ssh_job_finished("bo", "bench1", kJob);
    r.say(MachineSays::exited);
    CHECK(r.sweeps.lines("bo").empty());
    // One the store does not let go is still there, and told as it is.
    CHECK(r.declare());
    r.sweep();
    store.keep = true;
    r.say(MachineSays::exited);
    store.keep = false;
    CHECK(r.held() == 1 && line().find("exited with status 0. ") != std::string::npos);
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

}  // namespace

int main() {
    test_what_each_end_of_a_run_does();
    test_a_refused_declaration_does_not_fail_the_run_and_is_said();
    test_a_restart_keeps_the_job_and_a_wait_settles_it();
    test_a_sweep_settles_what_ended_and_doubts_an_early_no_record();
    test_a_job_whose_call_is_open_is_not_asked();
    test_every_turn_edge_is_seen();
    test_forty_jobs_one_after_another_all_come_off();
    test_the_summary_says_what_the_machine_said();
    test_a_pause_drops_answers_and_ends_by_itself();
    test_an_edge_waits_for_the_ask_under_way();
    test_a_noisy_shell_does_not_hide_a_jobs_state();
    test_the_audit_log_holds_no_command();
    return check::finish("app_job_ledger_test");
}
