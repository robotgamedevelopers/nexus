// Row 1.19, jobs part 2: the sweep of an AI's automatic nexus_ssh declarations (app/broker/ssh_job_sweep.h), unit
// tests with no process, socket, thread or clock: the ledger is the real one in memory, the machines' answers are the
// test's, and time is an argument. Ported from v1.0.80's
// drivers/rpc/test_ssh_job_sweep.py (Sweep, JobState, Sweeper, Backoff) and drivers/claude/test/unit/job-sweep.test.ts.
#include "app/broker/ssh_job.h"
#include "app/broker/ssh_job_sweep.h"
#include "tests/check.h"

#include <cstdio>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

using namespace nexus::app;
using namespace nexus::app::broker::ssh_job;

namespace {

const std::string kJ1 = "1111111111111111", kJ2 = "2222222222222222", kJ3 = "3333333333333333",
                  kJ4 = "4444444444444444";

// A store whose next removes fail, as a ledger that does not take a release.
class FlakyStore : public jobs::MemoryOwnedStore {
public:
    int fail_removes = 0;
    jobs::Status remove(const std::string& owner, const std::string& id) override {
        if (fail_removes > 0) {
            --fail_removes;
            return jobs::Status{jobs::Code::os, 0, "the store refused"};
        }
        return MemoryOwnedStore::remove(owner, id);
    }
};

struct Rig {
    jobs::ManualClock clock;
    jobs::AuditLog audit{clock};
    FlakyStore store;
    jobs::OwnedLedger ledger{clock, audit, &store};
    std::vector<SweepAsk> asks;
    bool sendable = true;
    SweepSettings settings;
    std::unique_ptr<JobSweeper> sweeper;

    explicit Rig(SweepSettings s = {}) : settings(s) {
        sweeper = std::make_unique<JobSweeper>(ledger, "emma", [this](const SweepAsk& a) {
            if (!sendable) return false;
            asks.push_back(a);
            return true;
        }, settings);
    }
    std::string ssh(const std::string& host, const std::string& job) {
        jobs::OwnedEntry e;
        CHECK_OK(ledger.note_ssh_job_started("emma", host, job, "cat x", e));
        return e.id;
    }
    bool held(const std::string& id) const {
        for (const jobs::OwnedEntry& e : ledger.list("emma")) {
            if (e.id == id) return true;
        }
        return false;
    }
    // Answers the ask under way with what `says` maps its job to (unreached when the job is not named).
    void answer_all(const std::map<std::string, MachineAnswer>& says, std::int64_t now) {
        for (int guard = 0; guard < 1000 && sweeper->asking().has_value(); ++guard) {
            const SweepAsk a = *sweeper->asking();
            const auto it = says.find(a.job);
            CHECK(sweeper->answer(a.ticket, it == says.end() ? MachineAnswer{} : it->second, now));
        }
    }
};

const MachineAnswer kExit{MachineSays::exited, "0"};
const MachineAnswer kRunning{MachineSays::running, {}};
const MachineAnswer kUnknown{MachineSays::unknown, {}};
const MachineAnswer kUnreached{MachineSays::unreached, {}};

void test_a_machines_answer_is_read_as_v1_reads_it() {
    // v1 JobState: exited, killed (the wrapper gone: exited too), running, unknown; refused and no answer: unreached.
    MachineAnswer a = read_machine_answer(0, "nexus-job-exit " + kJ1 + " 0 12\nout\n");
    CHECK(a.says == MachineSays::exited && a.exit == "0");
    a = read_machine_answer(0, "nexus-job-exit " + kJ1 + " killed 0\n");
    CHECK(a.says == MachineSays::exited && a.exit == "killed");
    a = read_machine_answer(0, "nexus-job-exit " + kJ1 + " 12345678901234567890 3\n");
    CHECK(a.says == MachineSays::exited && a.exit == "1234567890123456");  // v1 said[2][:16]
    CHECK(read_machine_answer(0, "nexus-job-running " + kJ1 + " 40\n").says == MachineSays::running);
    CHECK(read_machine_answer(0, "nexus-job-unknown " + kJ1 + "\n").says == MachineSays::unknown);
    CHECK(read_machine_answer(0, "nexus-job-refused " + kJ1 + " no-dir\n").says == MachineSays::unreached);
    CHECK(read_machine_answer(255, "ssh: connect to host space port 22: Operation timed out\n").says ==
          MachineSays::unreached);
    CHECK(read_machine_answer(std::nullopt, "").says == MachineSays::unreached);  // the call's deadline cut it
    // A shell's line before the script's is passed over; a line past the eighth is not the script's.
    CHECK(read_machine_answer(0, "stty: not a tty\nnexus-job-running " + kJ1 + " 4\n").says == MachineSays::running);
    CHECK(read_machine_answer(0, "1\n2\n3\n4\n5\n6\n7\n8\nnexus-job-exit " + kJ1 + " 0 1\n").says ==
          MachineSays::unreached);
    // The ask's own line does not end the output: the last line counts too.
    CHECK(read_machine_answer(0, "nexus-job-unknown " + kJ1).says == MachineSays::unknown);
    CHECK(done_with(MachineSays::exited) && done_with(MachineSays::unknown));
    CHECK(!done_with(MachineSays::running) && !done_with(MachineSays::unreached));
}

void test_a_sweep_releases_exactly_the_jobs_done_with() {
    Rig r;
    const std::string o1 = r.ssh("space", kJ1), o2 = r.ssh("space", kJ2);
    jobs::OwnedEntry mine;
    CHECK_OK(r.ledger.declare("emma", "Inky benchmark on macbook", "", "", mine));
    const std::string o4 = r.ssh("hetzner1", kJ3), o5 = r.ssh("hetzner1", kJ4);
    jobs::OwnedEntry theirs;
    CHECK_OK(r.ledger.note_ssh_job_started("johnny", "space", kJ1, "make", theirs));

    r.sweeper->kick(1000);
    CHECK(r.sweeper->phase() == SweepPhase::asking);
    // Unknown to the machine is done with (Stella, 2026-12-18: 18 jobs asked as another login, refused for 16 hours).
    r.answer_all({{kJ1, kExit}, {kJ2, kRunning}, {kJ3, kUnknown}, {kJ4, kRunning}}, 1000);
    CHECK(r.asks.size() == 4);
    CHECK(!r.held(o1) && r.held(o2) && !r.held(o4) && r.held(o5));
    // The AI's own declaration is never asked or released; another AI's is not this sweeper's.
    CHECK(r.held(mine.id));
    for (const SweepAsk& a : r.asks) CHECK(a.own_id != mine.id && a.own_id != theirs.id);
    CHECK(r.ledger.list("johnny").size() == 1);
    CHECK(r.sweeper->phase() == SweepPhase::waiting);
    CHECK(r.sweeper->before() == 2 && r.sweeper->wait_seconds() == kSweepEverySeconds);
    CHECK(r.sweeper->due() == 1000 + kSweepEverySeconds);
}

void test_an_unreached_machine_is_asked_once_a_sweep_and_keeps_its_jobs() {
    Rig r;
    const std::string o1 = r.ssh("space", kJ1), o3 = r.ssh("hetzner1", kJ3), o4 = r.ssh("hetzner1", kJ4);
    (void)o3;
    r.sweeper->kick(0);
    r.answer_all({{kJ1, kExit}, {kJ4, kExit}}, 0);  // hetzner1's first ask comes back with no answer
    int hetzner = 0;
    for (const SweepAsk& a : r.asks) hetzner += a.host == "hetzner1" ? 1 : 0;
    CHECK(hetzner == 1);
    CHECK(!r.held(o1) && r.held(o3) && r.held(o4));
    CHECK(r.sweeper->unreached().count("hetzner1") == 1);
    // The next sweep asks it again, from scratch.
    r.asks.clear();
    CHECK(!r.sweeper->tick(kSweepEverySeconds - 1));
    CHECK(r.sweeper->tick(kSweepEverySeconds));
    CHECK(r.sweeper->unreached().empty());
    r.answer_all({{kJ3, kExit}, {kJ4, kExit}}, kSweepEverySeconds);
    CHECK(r.asks.size() == 2 && !r.held(o3) && !r.held(o4));
    CHECK(r.sweeper->phase() == SweepPhase::idle);
}

void test_an_unknown_job_is_released_once_and_never_asked_again() {
    Rig r;
    const std::string o1 = r.ssh("intel", kJ1);
    r.sweeper->kick(0);
    r.answer_all({{kJ1, kUnknown}}, 0);
    CHECK(!r.held(o1) && r.asks.size() == 1);
    CHECK(r.sweeper->phase() == SweepPhase::idle);
    r.sweeper->kick(10);
    CHECK(r.asks.size() == 1 && r.sweeper->phase() == SweepPhase::idle);
}

// Held counts at each sweep's end, as v1's Backoff tests give them, and the waits that follow.
std::vector<std::int64_t> waits_for(const std::vector<int>& held_at_end, SweepSettings settings) {
    Rig r(settings);
    const int most = held_at_end.empty() ? 0 : held_at_end.front();
    std::vector<std::string> jobs_of;
    for (int i = 0; i < most; ++i) {
        char job[17];
        std::snprintf(job, sizeof job, "%016x", i + 1);
        jobs_of.push_back(job);
        r.ssh("space", job);
    }
    std::vector<std::int64_t> waits;
    std::int64_t now = 0;
    r.sweeper->kick(now);
    for (const int want : held_at_end) {
        int held = static_cast<int>(r.ledger.list("emma").size());
        for (int guard = 0; guard < 1000 && r.sweeper->asking().has_value(); ++guard) {
            const SweepAsk a = *r.sweeper->asking();
            const bool release = held > want;
            if (release) --held;
            CHECK(r.sweeper->answer(a.ticket, release ? kExit : kRunning, now));
        }
        CHECK(static_cast<int>(r.ledger.list("emma").size()) == want);
        if (r.sweeper->phase() != SweepPhase::waiting) break;
        waits.push_back(r.sweeper->wait_seconds());
        CHECK(r.sweeper->due() == now + r.sweeper->wait_seconds());
        now = r.sweeper->due();
        CHECK(r.sweeper->tick(now));
    }
    CHECK(r.sweeper->phase() == SweepPhase::idle);
    return waits;
}

void test_the_wait_backs_off_while_none_come_off_and_comes_back_on_a_release() {
    const SweepSettings s{600, 4800, kSweepMost};
    CHECK((waits_for({18, 18, 18, 18, 18, 0}, s) == std::vector<std::int64_t>{600, 1200, 2400, 4800, 4800}));
    CHECK((waits_for({5, 5, 4, 4, 0}, s) == std::vector<std::int64_t>{600, 1200, 600, 1200}));
    CHECK((waits_for({2, 1, 0}, SweepSettings{}) == std::vector<std::int64_t>{600, 600}));  // v1 Sweeper
    // v1's numbers: ten minutes, up to four hours.
    CHECK(kSweepEverySeconds == 600 && kSweepLongestSeconds == 4 * 3600 && kSweepMost == 32);
    const std::vector<std::int64_t> w = waits_for({3, 3, 3, 3, 3, 3, 3, 3, 0}, SweepSettings{});
    CHECK((w == std::vector<std::int64_t>{600, 1200, 2400, 4800, 9600, 14400, 14400, 14400}));
}

void test_a_kick_replaces_the_sweep_under_way_and_its_answer_is_stale() {
    Rig r;
    const std::string o1 = r.ssh("space", kJ1), o2 = r.ssh("space", kJ2);
    r.sweeper->kick(0);
    const SweepAsk first = *r.sweeper->asking();
    CHECK(first.own_id == o1);
    r.sweeper->kick(5);  // the turn ends: a fresh sweep
    const SweepAsk second = *r.sweeper->asking();
    CHECK(second.ticket != first.ticket && second.own_id == o1);
    CHECK(!r.sweeper->answer(first.ticket, kExit, 6));  // stale: nothing changes
    CHECK(r.held(o1) && r.held(o2));
    CHECK(r.sweeper->asking()->ticket == second.ticket);
    r.answer_all({{kJ1, kRunning}, {kJ2, kRunning}}, 7);
    CHECK(r.sweeper->phase() == SweepPhase::waiting && r.sweeper->before() == 2);
    // A waiting sweeper kicked sweeps at once, as a fresh loop: its wait comes back to Every.
    r.sweeper->tick(r.sweeper->due());
    r.answer_all({{kJ1, kRunning}, {kJ2, kRunning}}, r.sweeper->due());
    CHECK(r.sweeper->wait_seconds() == 2 * kSweepEverySeconds);
    r.sweeper->kick(100000);
    r.answer_all({{kJ1, kRunning}, {kJ2, kRunning}}, 100000);
    CHECK(r.sweeper->wait_seconds() == kSweepEverySeconds && !r.sweeper->quiet());
    // Closed: no sweep until the next kick, and an answer goes nowhere.
    r.sweeper->kick(200000);
    const SweepAsk last = *r.sweeper->asking();
    r.sweeper->close();
    CHECK(r.sweeper->phase() == SweepPhase::idle && !r.sweeper->tick(10000000));
    CHECK(!r.sweeper->answer(last.ticket, kExit, 200001) && r.held(o1));
}

void test_an_ask_whose_declaration_the_ai_released_releases_nothing() {
    Rig r;
    const std::string o1 = r.ssh("space", kJ1), o2 = r.ssh("space", kJ2);
    r.sweeper->kick(0);
    const SweepAsk a = *r.sweeper->asking();
    CHECK(a.own_id == o1);
    CHECK_OK(r.ledger.note_ssh_job_finished("emma", "space", kJ1));  // the AI's own wait saw it end
    CHECK(!r.sweeper->asking_live());
    const std::string o3 = r.ssh("space", kJ1);  // and ran the same job id again: a new declaration
    CHECK(r.sweeper->answer(a.ticket, kExit, 1));
    CHECK(r.held(o3) && r.held(o2));
    CHECK(r.sweeper->asking().has_value() && r.sweeper->asking()->own_id == o2);
}

void test_the_sweep_goes_round_past_its_most() {
    Rig r(SweepSettings{600, 4800, 2});
    const std::string o1 = r.ssh("space", kJ1), o2 = r.ssh("space", kJ2), o3 = r.ssh("space", kJ3);
    std::vector<std::string> order;
    std::int64_t now = 0;
    r.sweeper->kick(now);
    for (int sweep = 0; sweep < 3; ++sweep) {
        for (int guard = 0; guard < 10 && r.sweeper->asking().has_value(); ++guard) {
            order.push_back(r.sweeper->asking()->own_id);
            CHECK(r.sweeper->answer(r.sweeper->asking()->ticket, kRunning, now));
        }
        now = r.sweeper->due();
        CHECK(r.sweeper->tick(now));
    }
    CHECK((order == std::vector<std::string>{o1, o2, o3, o1, o2, o3}));
    // v1's bound, a sweep: 32 of 40.
    Rig big;
    for (int i = 0; i < 40; ++i) {
        char job[17];
        std::snprintf(job, sizeof job, "%016x", i + 1);
        big.ssh("space", job);
    }
    big.sweeper->kick(0);
    big.answer_all({}, 0);  // no answers: but one machine, so one ask
    CHECK(big.asks.size() == 1);
    big.asks.clear();
    big.sweeper->tick(big.sweeper->due());
    int asked = 0;
    for (int guard = 0; guard < 100 && big.sweeper->asking().has_value(); ++guard) {
        ++asked;
        CHECK(big.sweeper->answer(big.sweeper->asking()->ticket, kRunning, 1));
    }
    CHECK(asked == static_cast<int>(kSweepMost));
}

void test_a_release_the_ledger_does_not_take_stays_held_until_the_next_sweep() {
    Rig r;
    const std::string o1 = r.ssh("space", kJ1);
    r.store.fail_removes = 1;
    r.sweeper->kick(0);
    r.answer_all({{kJ1, kExit}}, 0);
    CHECK(r.held(o1) && r.sweeper->phase() == SweepPhase::waiting);
    CHECK(r.sweeper->tick(r.sweeper->due()));
    r.answer_all({{kJ1, kExit}}, r.sweeper->due());
    CHECK(!r.held(o1) && r.sweeper->phase() == SweepPhase::idle);
}

void test_an_ask_that_cannot_go_is_no_answer_from_its_machine() {
    Rig r;
    const std::string o1 = r.ssh("space", kJ1), o2 = r.ssh("space", kJ2), o3 = r.ssh("vision", kJ3);
    r.sendable = false;
    r.sweeper->kick(0);
    CHECK(r.sweeper->phase() == SweepPhase::waiting);  // nothing could go: all held, the next sweep due
    CHECK(r.sweeper->unreached() == (std::set<std::string>{"space", "vision"}));  // cleared at the next start
    CHECK(r.held(o1) && r.held(o2) && r.held(o3) && r.asks.empty());
}

}  // namespace

int main() {
    test_a_machines_answer_is_read_as_v1_reads_it();
    test_a_sweep_releases_exactly_the_jobs_done_with();
    test_an_unreached_machine_is_asked_once_a_sweep_and_keeps_its_jobs();
    test_an_unknown_job_is_released_once_and_never_asked_again();
    test_the_wait_backs_off_while_none_come_off_and_comes_back_on_a_release();
    test_a_kick_replaces_the_sweep_under_way_and_its_answer_is_stale();
    test_an_ask_whose_declaration_the_ai_released_releases_nothing();
    test_the_sweep_goes_round_past_its_most();
    test_a_release_the_ledger_does_not_take_stays_held_until_the_next_sweep();
    test_an_ask_that_cannot_go_is_no_answer_from_its_machine();
    return check::finish("app_broker_ssh_job_sweep_test");
}
