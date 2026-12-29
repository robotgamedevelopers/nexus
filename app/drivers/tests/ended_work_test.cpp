// What a driver started, and what became of it (ended_work.h, driver_jobs.cpp; v1.0.80 src/server/driver_jobs.h and
// supervisor.cpp noteEndedWork): the tree, the plan of an end, the notice's words, the session manager on a mock host
// whose process table the test keeps, and (--functional) real background programs in process groups of their own.
#include "json.h"
#include "process_group.h"
#include "sessions.h"
#include "upgrade_drain.h"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

#if !defined(_WIN32)
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace {

using namespace nexus::app::drivers;
namespace st = nexus::app::store;

#define CHECK(x)                                                                  \
    do {                                                                          \
        if (!(x)) {                                                               \
            std::fprintf(stderr, "CHECK FAILED at line %d: %s\n", __LINE__, #x);  \
            std::abort();                                                         \
        }                                                                         \
    } while (0)

JobRow row(std::int64_t pid, std::int64_t ppid, std::int64_t pgid, const char* name, std::uint64_t start = 1) {
    return JobRow{pid, ppid, pgid, start, name, false};
}
bool has(const std::vector<std::string>& lines, const std::string& text) {
    return std::any_of(lines.begin(), lines.end(), [&](const auto& l) { return l.find(text) != std::string::npos; });
}

// The tree: descendants by parent id, an orphan kept by its pid and start, a job known by the look after its setsid, a
// reused pid never taken for the process before it.
void test_track() {
    Tracked t = track({}, {row(100, 1, 100, "claude"), row(101, 100, 100, "zsh"), row(900, 1, 900, "other")}, 100);
    CHECK(t.size() == 1 && t[0].pid == 101 && !t[0].job);  // still in the driver's group: not yet a job
    t = track(t, {row(100, 1, 100, "claude"), row(101, 100, 101, "zsh"), row(102, 101, 101, "sleep")}, 100);
    CHECK(t.size() == 2 && t[0].job && !t[1].job);
    t = track(t, {row(101, 1, 101, "zsh"), row(102, 101, 101, "sleep"), row(103, 101, 101, "tail")}, 100);
    CHECK(t.size() == 3 && t[0].job);  // orphaned, still a job, and its new child found
    // The driver was collected and its pid is the person's new shell: nothing of that shell's is the driver's.
    const Tracked other = track(t, {row(100, 1, 100, "bash", 50), row(200, 100, 200, "make", 51), row(101, 1, 101, "zsh")},
                                100, false);
    CHECK(other.size() == 1 && other[0].pid == 101);
    t = track(t, {row(101, 1, 101, "editor", 7)}, 100);
    CHECK(t.empty());  // the pid is another process now
}

// The plan: each job's group, never the driver's, never a daemon that left its job's group, never nexus's own program
// or what is below it, and then the rest of that group one by one.
void test_plan_and_lines() {
    const std::vector<JobRow> table = {row(100, 1, 100, "claude"),       row(101, 100, 101, "zsh"),
                                        row(102, 101, 101, "sleep"),      row(103, 101, 103, "daemon"),
                                        row(110, 100, 110, "bash"),       row(111, 110, 110, "nexus-core"),
                                        row(112, 111, 110, "installer"),  row(120, 100, 100, "node")};
    const Tracked t = track({}, table, 100);
    const EndPlan plan = plan_end(t, 100);
    CHECK((plan.groups == std::vector<std::int64_t>{101}));
    CHECK((plan.pids == std::vector<std::int64_t>{110}));
    CHECK(plan.targets.size() == 3 && plan.targets[2].pid == 110);
    const auto lines = ended_work_lines({}, t, plan, 100, "T");
    CHECK(has(lines, "zsh (pid 101): nexus asked it to stop at T (SIGTERM); outcome unknown"));
    CHECK(has(lines, "daemon (pid 103): unknown: still running at T, left running by nexus (it left its job's group, or "
                     "is nexus's own); check it before starting it again"));
    CHECK(has(lines, "nexus-core (pid 111): unknown") && has(lines, "installer (pid 112): unknown"));
    CHECK(!has(lines, "node") && lines.size() == 6);
    JobRow done = row(130, 100, 130, "make");
    done.job = true;
    CHECK(has(ended_work_lines({done}, t, plan, 100, "T"), "make (pid 130): finished on its own before T"));
    // The kernel's names as it is installed are nexus's own too.
    for (const char* own : {"core", "boot", "nexus-engine", "nexus-server", "nexus", "Nexus"}) {
        CHECK(nexus_program(row(1, 1, 1, own)));
    }
    CHECK(!nexus_program(row(1, 1, 1, "nexus-wall-exec")) && !nexus_program(row(1, 1, 1, "zsh")));
    CHECK(describe_ended(plan.targets) == "3 processes: bash, sleep, zsh");
}

// The notice, word for word as v1.0.80 writes it, and what each step does to it.
void test_notice() {
    EndedWorkNotice n;
    CHECK(n.block().empty() && n.empty());
    n.note({"zsh (pid 5): nexus asked it to stop at T (SIGTERM); outcome unknown"}, 7);
    CHECK(n.block() ==
          "[nexus: notice ended-work-7, what became of your previous driver's background work. nexus started none of it "
          "again for you, and reading this starts nothing; start again only what you still need, after checking that it "
          "is not still running:\n- zsh (pid 5): nexus asked it to stop at T (SIGTERM); outcome unknown]\n\n");
    n.seen({{"zsh (pid 5)", "zsh (pid 5): ended: gone"}}, 8);
    CHECK((n.lines == std::vector<std::string>{"zsh (pid 5): ended: gone"}) && n.id == 7);
    // In flight: evidence waits beside it, and a resend carries it over the line, marked.
    n.turn = 9;
    CHECK(!n.owed() && n.block().empty());
    n.seen({{"zsh (pid 5)", "zsh (pid 5): newer"}}, 9);
    CHECK(n.lines[0] == "zsh (pid 5): ended: gone");
    CHECK(n.shown()[0] == "zsh (pid 5): newer (an update: newer evidence than an earlier notice gave)");
    EndedWorkNotice confirmed = n;
    n.resend(1);
    CHECK(n.block().find("background work; possibly repeated (nexus restarted before it was confirmed). nexus") !=
          std::string::npos);
    CHECK(n.lines[0] == "zsh (pid 5): newer (an update: newer evidence than an earlier notice gave)");
    n.turn = 10;
    n.resend(2);
    CHECK(n.block().find("; possibly repeated (its driver ended before it was confirmed)") != std::string::npos);
    // Confirmed: gone, and what was seen meanwhile is the next notice.
    confirmed.confirm(12);
    CHECK(confirmed.id == 12 && confirmed.turn == 0 && confirmed.repeat == 0 && confirmed.lines.size() == 1);
    confirmed.confirm(13);
    CHECK(confirmed == EndedWorkNotice{});
    // Released by its id only, its lines in the answer.
    std::vector<std::string> carried;
    CHECK(!n.release(8, carried, 20) && carried.empty());
    CHECK(n.release(7, carried, 20) && carried.size() == 1 && n.empty());
    // At most 16 lines, the oldest counted.
    for (int i = 0; i < 20; ++i) n.note({"job " + std::to_string(i)}, 3);
    CHECK(n.lines.size() == kMaxEndedWork && n.lines[0] == "5 more, earlier: in nexus-server's log");
    CHECK(n.lines[1] == "job 5" && n.lines.back() == "job 19");
}

struct Rig {
    st::MemFs mem;
    std::unique_ptr<st::Store> store;
    std::vector<std::string> written;
    MockProcessHost host;
    std::unique_ptr<DriverSessionManager> mgr;
    std::uint64_t now = 1'000'000;

    Rig() {
        host.set_reply_handler([this](std::string_view line) {
            written.emplace_back(line);
            return std::vector<std::string>{};
        });
        open();
        add("a", "ada");
    }
    void open() {
        CHECK(st::Store::open(mem, "ended", st::OpenOptions{}, store).is_ok());
        CHECK(DriverSessionManager::open(*store, host, "srv1", "/srv", mgr, {}, now).is_ok());
        mgr->set_admin_authority([](const std::string&) { return true; });
        mgr->set_driver_log([](std::string_view) {});
    }
    void add(const std::string& sid, const std::string& ai) {
        SessionConfig cfg;
        cfg.session_id = sid;
        cfg.ai_name = ai;
        cfg.harness = Harness::Mock;
        cfg.binary = "/drv/mock";
        cfg.project_dir = "/drv/" + sid;
        CHECK(mgr->create_or_update_session(cfg).is_ok());
    }
    const SessionSnapshot& snap(const std::string& sid = "a") const { return *mgr->session(sid); }
    std::int64_t start(const std::string& sid = "a") {
        CHECK(mgr->start_driver(sid).is_ok());
        const std::int64_t root = mgr->driver_pid(sid);
        CHECK(root > 1);
        host.table.push_back(row(root, 1, root, "harness", 5));
        return root;
    }
    void poll(std::uint64_t ms, const std::string& sid = "a") {
        now += ms;
        CHECK(mgr->poll_session(sid, 0, now).is_ok());
    }
    std::uint64_t prompt(const std::string& text) {
        std::uint64_t turn = 0;
        CHECK(mgr->submit_prompt("a", text, &turn, false, now).is_ok());
        return turn;
    }
    void done(std::uint64_t turn, proto::Outcome outcome = proto::Outcome::Ok) {
        proto::Done d;
        d.turn = turn;
        d.outcome = outcome;
        host.enqueue_stdout_all(proto::encode_driver_message(d));
        poll(0);
    }
    void stop_and_start() {
        mgr->shutdown();
        mgr.reset();
        store.reset();
        open();
    }
};

// /restart: the job's group is told to stop and killed after its grace; a daemon is not touched; the AI's next prompt
// names each, with what the later read showed, and is told once. Catches v2 before this row, which signalled only the
// driver's own group and named no program.
void test_restart_ends_jobs_and_says_so() {
    Rig r;
    const std::int64_t root = r.start();
    r.host.table.push_back(row(5001, root, 5001, "zsh"));
    r.host.table.push_back(row(5002, 5001, 5001, "sleep"));
    r.host.table.push_back(row(5003, 5001, 5003, "daemon"));
    r.host.table.push_back(row(7000, 1, 7000, "sleep"));  // the person's own, of the same name
    r.host.on_signal = [&](const MockProcessHost::JobSignal& s) {
        CHECK(s.group && s.id == 5001);  // nothing else, ever
        if (!s.force) return;            // it ignores SIGTERM
        r.host.table.erase(std::remove_if(r.host.table.begin(), r.host.table.end(),
                                          [](const JobRow& p) { return p.pgid == 5001; }),
                           r.host.table.end());
    };
    r.poll(0);
    CHECK(r.mgr->restart_driver("a", r.now).is_ok());
    CHECK(r.host.job_signals.size() == 1 && !r.host.job_signals[0].force);
    CHECK(has(r.snap().ended.lines, "zsh (pid 5001): nexus asked it to stop at 1970-01-01T00:16:40Z (SIGTERM); outcome"));
    CHECK(has(r.snap().ended.lines, "daemon (pid 5003): unknown: still running"));
    CHECK(!has(r.snap().ended.lines, "7000"));
    r.poll(kJobTermGraceMs - 1);
    CHECK(r.host.job_signals.size() == 1);
    r.poll(1);
    CHECK(r.host.job_signals.size() == 2 && r.host.job_signals[1].force);
    r.poll(kKillLookMs);
    CHECK(has(r.snap().ended.lines, "sleep (pid 5002): ended: nexus asked it to stop at 1970-01-01T00:16:40Z, and it was "
                                    "gone at "));
    const std::uint64_t turn = r.prompt("go on");
    CHECK(r.written.back().find("notice ended-work-") != std::string::npos);
    CHECK(r.written.back().find("zsh (pid 5001): ended") != std::string::npos);
    CHECK(r.snap().ended.turn == turn);
    r.done(turn);
    CHECK(r.snap().ended.empty());
    r.prompt("again");
    CHECK(r.written.back().find("ended-work-") == std::string::npos);
    CHECK(r.host.job_signals.size() == 2);
}

// A pid that names another process by the time the grace is over is never signalled, and one SIGKILL cannot end is
// said to be still running.
void test_kill_checks_the_start_time() {
    Rig r;
    const std::int64_t root = r.start();
    r.host.table.push_back(row(5001, root, 5001, "zsh", 11));
    r.host.table.push_back(row(5004, root, 5004, "stuck", 12));
    r.host.on_signal = [](const MockProcessHost::JobSignal&) {};
    r.poll(0);
    CHECK(r.mgr->handle_driver_crash("a").is_ok());
    CHECK(r.host.job_signals.size() == 2);
    for (auto& p : r.host.table) {
        if (p.pid == 5001) p = row(5001, 1, 5001, "editor", 99);
    }
    r.poll(kJobTermGraceMs);
    CHECK(r.host.job_signals.size() == 3 && r.host.job_signals[2].id == 5004 && r.host.job_signals[2].force);
    CHECK(has(r.snap().ended.lines, "zsh (pid 5001): ended"));
    r.poll(kKillLookMs);
    CHECK(has(r.snap().ended.lines, "stuck (pid 5004): unknown: still running at "));
    CHECK(has(r.snap().ended.lines, "and then killed it (SIGKILL)"));
    r.poll(60'000);
    CHECK(r.host.job_signals.size() == 3);  // no more
}

// The process table cannot be read: nothing is signalled, and nothing is said to have ended.
void test_no_table_no_signal() {
    Rig r;
    const std::int64_t root = r.start();
    r.host.table.push_back(row(5001, root, 5001, "zsh"));
    r.poll(0);
    r.host.table.clear();
    CHECK(r.mgr->handle_driver_crash("a").is_ok());
    CHECK(r.host.job_signals.empty());
    CHECK(has(r.snap().ended.lines, "zsh (pid 5001): unknown") && !has(r.snap().ended.lines, "ended:"));
}

// A driver that exits by itself: the job a look had seen ends with it, one that finished before is said to have.
void test_driver_exit_ends_jobs() {
    Rig r;
    const std::int64_t root = r.start();
    r.host.table.push_back(row(5001, root, 5001, "zsh"));
    r.host.table.push_back(row(5005, root, 5005, "make"));
    r.poll(0);
    r.host.table = {row(root, 1, root, "harness", 5), row(5001, root, 5001, "zsh")};
    r.poll(kJobRefreshMs);
    r.host.table = {row(5001, 1, 5001, "zsh")};
    r.host.exit_all(0);
    r.poll(0);
    r.poll(0);
    CHECK(r.mgr->driver_pid("a") == -1);
    CHECK(r.host.job_signals.size() == 1 && r.host.job_signals[0].id == 5001);
    CHECK(has(r.snap().ended.lines, "make (pid 5005): finished on its own before "));
    CHECK(has(r.snap().ended.lines, "zsh (pid 5001): nexus asked it to stop"));
}

// An ordinary stop and start with an idle AI: it is not shown down, and is told nothing. Catches v2 before this row,
// whose stop stored no end, so that every idle AI came back down and was told to verify work it never had.
void test_ordinary_stop_owes_nothing(bool ordered) {
    Rig r;
    r.start();
    const std::uint64_t turn = r.prompt("hello");
    r.done(turn);
    if (ordered) r.mgr->end_drivers([&] { return r.now; }, [&](int ms) { r.now += ms; });
    r.stop_and_start();
    CHECK(!r.snap().driver_down && !r.snap().durable_live && !r.snap().driver_alive);
    CHECK(r.snap().return_owed == 0 && r.snap().ended.empty());
    CHECK(r.mgr->session_activity("a", r.now) == SessionActivity::Idle);
    r.start();
    r.prompt("after");
    CHECK(r.written.back().find("nexus") == std::string::npos && r.written.back().find("RETURNED") == std::string::npos);
}

// Lose the engine while a polite stop still waits. Recovery must know it never observed an exit.
void test_interrupted_ordered_stop() {
    Rig r;
    const auto pid = r.start();
    r.done(r.prompt("hello"));
    struct Interrupted {};
    try {
        r.mgr->end_drivers([&] { return r.now; }, [&](int) { throw Interrupted{}; });
        CHECK(false);
    } catch (const Interrupted&) {
        st::Bytes raw;
        SessionSnapshot stored;
        CHECK(r.store->try_get_bytes(DriverSessionManager::kSessionKind, "a", raw));
        CHECK(decode_session_record(st::ByteSpan(raw), stored).is_ok());
        CHECK(stored.durable_live && stored.last_driver_pid == pid);
    }
    r.mgr.reset();
    r.store.reset();
    r.open();
    CHECK(r.snap().return_owed == 1 && has(r.snap().ended.lines, "did not see that driver end"));
}

// As v1's Supervisor::shutdown does, keep the text accepted before stopping and ignore messages while ending.
void test_ordered_stop_keeps_accepted_reply() {
    class HoldingRedactor final : public TurnStreamRedactor {
    public:
        std::string feed(std::string_view chunk) override {
            std::string ready = finish();
            held_.assign(chunk);
            return ready;
        }
        std::string finish() override {
            std::string ready;
            ready.swap(held_);
            return ready;
        }
        bool mark_cut() override { return false; }
        std::vector<std::size_t> take_cuts() override { return {}; }
        bool holds_input() const override { return !held_.empty(); }

    private:
        std::string held_;
    };

    Rig r;
    r.mgr->set_turn_redactor_factory([] { return std::make_unique<HoldingRedactor>(); });
    r.start();
    std::uint64_t turn = 0;
    CHECK(r.mgr->submit_prompt("a", "peer prompt", &turn, true, r.now).is_ok());
    CHECK(turn != 0 && r.snap().open_turn_is_peer);
    CHECK(r.prompt("next prompt") == 0);
    r.host.enqueue_stdout_all(proto::encode_driver_message(proto::Text{turn, "Accepted prefix "}));
    r.host.enqueue_stdout_all(proto::encode_driver_message(proto::Text{turn, "and held suffix."}));
    r.poll(0);
    CHECK(r.snap().growing_text == "Accepted prefix ");

    const auto writes = r.written.size();
    bool sent_during_grace = false;
    r.mgr->end_drivers([&] { return r.now; }, [&](int ms) {
        r.now += ms;
        if (sent_during_grace) return;
        sent_during_grace = true;
        r.host.enqueue_stdout_all(proto::encode_driver_message(proto::Text{turn, "Ignored late text."}));
        proto::Done done;
        done.turn = turn;
        done.outcome = proto::Outcome::Ok;
        r.host.enqueue_stdout_all(proto::encode_driver_message(done));
        r.host.exit_all(0);
    });
    CHECK(sent_during_grace && r.written.size() == writes);
    r.stop_and_start();

    const auto& snap = r.snap();
    CHECK(snap.open_turn == 0 && snap.return_owed == 1);
    CHECK(snap.growing_text.empty());
    CHECK(snap.queue.size() == 2 && snap.queue.front().is_wake && snap.queue.back().text == "next prompt");
    std::size_t replies = 0;
    for (const auto& item : snap.transcript) {
        if (item.kind != SessionSnapshot::TranscriptItem::Kind::AiText) continue;
        ++replies;
        CHECK(item.turn == turn && item.peer);
        CHECK(item.text == "Accepted prefix and held suffix.");
    }
    CHECK(replies == 1);
}

// The same stop with a job running: the server waits out its grace, so the notice of the next start says it is gone;
// a turn the stop cut is still returned.
void test_stop_waits_for_jobs(bool ordered) {
    Rig r;
    const std::int64_t root = r.start();
    r.host.table.push_back(row(5001, root, 5001, "zsh"));
    r.host.on_signal = [&](const MockProcessHost::JobSignal& s) {
        if (s.force) r.host.table = {row(root, 1, root, "harness", 5)};
    };
    r.prompt("cut by the stop");
    if (ordered) {
        r.mgr->end_drivers([&] { return r.now; }, [&](int ms) {
            r.now += ms;
            r.host.exit_all(0);  // the driver ends at once, its job ignores TERM
        });
        CHECK(r.host.job_signals.size() == 2 && r.host.job_signals.back().force);
    }
    r.stop_and_start();
    CHECK(r.host.job_signals.size() == 2);
    CHECK(has(r.snap().ended.lines, "zsh (pid 5001): ended: nexus asked it to stop at "));
    CHECK(!has(r.snap().ended.lines, "nexus did not see that driver end"));
    CHECK(r.snap().return_owed == 1);
}

void test_upgrade_waits_for_job_cleanup() {
    Rig r;
    const std::int64_t root = r.start();
    r.done(r.prompt("hello"));
    r.host.table.push_back(row(5001, root, 5001, "zsh"));
    r.poll(kJobRefreshMs);
    const std::vector<JobRow> unrelated = {row(6001, 1, 6001, "unrelated")};
    r.host.on_signal = [&](const MockProcessHost::JobSignal& signal) {
        CHECK(signal.group && signal.id == 5001);
        if (signal.force) r.host.table = unrelated;
    };

    UpgradeDrain drain;
    CHECK(drain.ask(*r.mgr, r.now).verdict == UpgradeDrain::Verdict::wait);
    r.host.exit_all(0);
    r.host.table = {unrelated.front(), row(5001, 1, 5001, "zsh")};
    r.poll(1);
    CHECK(r.mgr->driver_pid("a") <= 0);
    CHECK(r.host.job_signals.size() == 1 && !r.host.job_signals.back().force);

    const std::uint64_t kill_at = r.now + kJobTermGraceMs;
    const auto before_kill = drain.ask(*r.mgr, kill_at - 1);
    CHECK(before_kill.verdict == UpgradeDrain::Verdict::wait && !before_kill.work && !before_kill.stop_failed);
    CHECK(r.host.job_signals.size() == 1);
    CHECK(drain.ask(*r.mgr, kill_at).verdict == UpgradeDrain::Verdict::wait);
    CHECK(r.host.job_signals.size() == 2 && r.host.job_signals.back().force);
    CHECK(drain.ask(*r.mgr, kill_at + kKillLookMs).verdict == UpgradeDrain::Verdict::hand_over);
    CHECK(has(r.snap().ended.lines, "zsh (pid 5001): ended:"));
}

// A server that dies stores no end: the next start owes one "unknown", in v1's words. A notice in flight at that moment
// goes again, labelled.
void test_crash_is_unknown_and_repeats() {
    Rig r;
    const std::int64_t root = r.start();
    r.host.table.push_back(row(5001, root, 5001, "zsh"));
    CHECK(r.mgr->handle_driver_crash("a").is_ok());
    r.host.table.clear();
    r.start();
    r.prompt("carries it");
    CHECK(r.snap().ended.turn != 0);
    r.host.table.clear();  // a dead server signals nothing
    r.mgr.reset();
    r.store.reset();
    r.open();
    CHECK(r.snap().ended.turn == 0 && r.snap().ended.repeat == 1);
    CHECK(has(r.snap().ended.lines, "zsh (pid 5001): "));
    CHECK(has(r.snap().ended.lines, "your previous driver, and the background programs and sub-agents it ran: unknown. "
                                    "nexus did not see that driver end"));
    CHECK(r.snap().ended.block().find("possibly repeated (nexus restarted before") != std::string::npos);
}

void test_crash_seals_saved_reply_once() {
    Rig r;
    r.start();
    std::uint64_t cut_turn = 0;
    CHECK(r.mgr->submit_prompt("a", "peer prompt", &cut_turn, true, r.now).is_ok());
    CHECK(cut_turn != 0 && r.snap().open_turn_is_peer);
    const std::string partial = "Partial reply before the crash.\n";
    r.host.enqueue_stdout_all(proto::encode_driver_message(proto::Text{cut_turn, partial}));
    r.poll(0);
    // Storing a queued prompt also checkpoints the unsealed reply without ending its turn.
    CHECK(r.prompt("next prompt") == 0);
    st::Bytes raw;
    SessionSnapshot stored;
    CHECK(r.store->try_get_bytes(DriverSessionManager::kSessionKind, "a", raw));
    CHECK(decode_session_record(st::ByteSpan(raw), stored).is_ok());
    CHECK(stored.open_turn == cut_turn && stored.open_turn_is_peer && stored.growing_text == partial);

    const std::string fresh = "A separate reply on the next turn.\n";
    const auto check_replies = [&](std::uint64_t next_turn) {
        CHECK(r.snap().growing_text.empty());
        std::size_t replies = 0;
        for (const auto& item : r.snap().transcript) {
            if (item.kind != SessionSnapshot::TranscriptItem::Kind::AiText) continue;
            if (replies++ == 0) {
                CHECK(item.turn == cut_turn && item.peer && item.text == partial);
            } else {
                CHECK(item.turn == next_turn && !item.peer && !item.continues && item.text == fresh);
            }
        }
        CHECK(replies == (next_turn == 0 ? 1u : 2u));
    };
    for (int i = 0; i < 2; ++i) {
        // Lose the server without a stop checkpoint, then reopen the same store.
        r.mgr.reset();
        r.store.reset();
        r.open();
        CHECK(r.snap().open_turn == 0);
        check_replies(0);
    }

    r.poll(1);
    r.poll(1);
    CHECK(r.snap().open_turn > cut_turn && r.snap().open_turn_is_wake);
    r.done(r.snap().open_turn);
    const std::uint64_t next_turn = r.snap().open_turn;
    CHECK(next_turn > cut_turn && !r.snap().open_turn_is_wake && !r.snap().open_turn_is_peer);
    CHECK(r.written.back().find("next prompt") != std::string::npos);
    r.host.enqueue_stdout_all(proto::encode_driver_message(proto::Text{next_turn, fresh}));
    r.done(next_turn);
    check_replies(next_turn);
}

// A visible tool seals the preceding reply. Both entries must survive a crash before Done.
void test_crash_keeps_reply_sealed_by_visible_tool() {
    Rig r;
    r.start();
    const std::uint64_t turn = r.prompt("start");
    constexpr const char* reply = "Accepted reply before the tool. ";
    constexpr const char* tool_summary = "Inspect the fixture";
    r.host.enqueue_stdout_all(proto::encode_driver_message(proto::Text{turn, reply}));
    r.poll(0);
    CHECK(r.snap().growing_text == reply);
    r.host.enqueue_stdout_all(proto::encode_driver_message(proto::Tool{turn, "Read", tool_summary}));
    r.poll(0);
    CHECK(r.snap().growing_text.empty());

    const auto check_entries = [&] {
        using Kind = SessionSnapshot::TranscriptItem::Kind;
        std::size_t seen = 0;
        for (const auto& entry : r.snap().transcript) {
            if (entry.kind != Kind::AiText && entry.kind != Kind::Tool) continue;
            CHECK(entry.turn == turn);
            if (seen == 0) CHECK(entry.kind == Kind::AiText && entry.text == reply);
            else CHECK(seen == 1 && entry.kind == Kind::Tool && entry.text.find(tool_summary) != std::string::npos);
            ++seen;
        }
        CHECK(seen == 2);
    };
    check_entries();
    // Lose the session manager without running either shutdown checkpoint.
    r.mgr.reset();
    r.store.reset();
    r.open();
    CHECK(r.snap().open_turn == 0 && r.snap().growing_text.empty());
    check_entries();
}

// No earlier head may confirm delivery and forget the first reply in this read.
void test_confirmation_shares_the_first_answer_checkpoint() {
    Rig r;
    const auto root = r.start();
    r.host.table.push_back(row(5001, root, 5001, "zsh"));
    CHECK(r.mgr->handle_driver_crash("a").is_ok());
    r.host.table.clear();
    r.start();
    const auto turn = r.prompt("carries it");
    CHECK(turn != 0 && r.snap().ended.turn == turn && r.snap().deferred_write_turn == turn);
    std::size_t commits = 0;
    const auto watch = r.store->watch({std::string(DriverSessionManager::kSessionKind), "a"},
                                      [&](const st::WatchBatch&) { ++commits; });
    r.host.enqueue_stdout_all(proto::encode_driver_message(proto::Text{turn, "First reply."}));
    r.host.enqueue_stdout_all(proto::encode_driver_message(proto::TextEnd{turn}));
    r.poll(0);
    r.store->unwatch(watch);
    CHECK(commits == 1);
    CHECK(r.snap().ended.empty() && r.snap().turn_answered);
    r.mgr.reset();
    r.store.reset();
    r.open();
    std::size_t seen = 0;
    for (const auto& item : r.snap().transcript) {
        if (item.kind == SessionSnapshot::TranscriptItem::Kind::AiText && item.text == "First reply.") ++seen;
    }
    CHECK(seen == 1);
}

// Several reply boundaries from one read share a checkpoint. An idle read has nothing to store.
void test_sealed_transcript_uses_one_commit_per_poll() {
    Rig r;
    r.start();
    const std::uint64_t turn = r.prompt("start");
    CHECK(turn != 0);
    const auto before = r.snap().transcript.size();
    std::size_t commits = 0;
    const auto watch = r.store->watch({std::string(DriverSessionManager::kSessionKind), "a"},
                                      [&](const st::WatchBatch&) { ++commits; });

    r.host.enqueue_stdout_all(proto::encode_driver_message(proto::Text{turn, "First reply."}));
    r.host.enqueue_stdout_all(proto::encode_driver_message(proto::TextEnd{turn}));
    r.host.enqueue_stdout_all(proto::encode_driver_message(proto::Tool{turn, "Read", "First input"}));
    r.host.enqueue_stdout_all(proto::encode_driver_message(proto::Text{turn, "Second reply."}));
    r.host.enqueue_stdout_all(proto::encode_driver_message(proto::Tool{turn, "Read", "Second input"}));
    r.poll(0);

    CHECK(commits == 1);
    const auto& transcript = r.snap().transcript;
    using Kind = SessionSnapshot::TranscriptItem::Kind;
    CHECK(r.snap().open_turn == turn && transcript.size() == before + 4);
    CHECK(transcript[before].kind == Kind::AiText && transcript[before].text == "First reply.");
    CHECK(transcript[before + 1].kind == Kind::Tool);
    CHECK(transcript[before + 2].kind == Kind::AiText && transcript[before + 2].text == "Second reply.");
    CHECK(transcript[before + 3].kind == Kind::Tool);
    r.poll(1);
    CHECK(commits == 1);
    r.store->unwatch(watch);
}

// nexus_own: the list names each notice and its conversation, and the release takes it off by that id, for that AI only,
// its lines in the answer; across a restart it stays off.
void test_list_and_release() {
    Rig r;
    r.add("b", "bo");
    const std::int64_t root = r.start();
    r.host.table.push_back(row(5001, root, 5001, "zsh"));
    CHECK(r.mgr->handle_driver_crash("a").is_ok());
    r.poll(kJobTermGraceMs);  // all that is to be known of it is known
    const std::string id = std::to_string(r.snap().ended.id);
    const auto list = r.mgr->ended_work_list("ada");
    CHECK(list.size() == 2 && list[0] == "- notice ended-work-" + id + ", conversation a:");
    CHECK(list[1].rfind("  - zsh (pid 5001): ", 0) == 0);
    CHECK(r.mgr->ended_work_list("bo").empty());
    std::string answer, why;
    CHECK(!r.mgr->release_ended_work("bo", id, answer, why));
    CHECK(why == "No notice ended-work-" + id + " of yours waits. nexus_own list shows what does.");
    for (const char* wrong : {"", "0", "01", "x", "-1", "99999999999999999999999"}) {
        CHECK(!r.mgr->release_ended_work("ada", wrong, answer, why) && answer.empty());
    }
    CHECK(r.mgr->release_ended_work("ada", id, answer, why));
    CHECK(answer.rfind("Released ended-work-" + id + ", conversation a. What it said, now off your ledger:\n- zsh (pid", 0) == 0);
    CHECK(r.snap().ended.empty() && r.mgr->ended_work_list("ada").empty());
    r.stop_and_start();
    CHECK(r.snap().ended.empty());
}

// A swap hands on what the driver started with the driver: a job orphaned before it is still ended afterwards.
void test_swap_carries_the_jobs() {
    Rig r;
    const std::int64_t root = r.start();
    r.host.table.push_back(row(5001, root, 5001, "zsh"));
    r.poll(0);
    r.host.table.back().ppid = 1;  // its harness went; only what was followed finds it now
    std::map<std::string, HandoverProcessState> held;
    CHECK(r.mgr->detach_session_for_handover("a", held["a"]).is_ok());
    r.mgr->shutdown();
    CHECK(r.host.job_signals.empty());
    r.mgr.reset();
    CHECK(DriverSessionManager::open_for_swap(*r.store, r.host, "srv1", "/srv", held, r.mgr, {}, r.now,
                                              [](const std::string&) { return true; }).is_ok());
    CHECK(r.mgr->driver_pid("a") == root && r.snap().ended.empty());
    CHECK(r.mgr->handle_driver_crash("a").is_ok());
    CHECK(r.host.job_signals.size() == 1 && r.host.job_signals[0].id == 5001);
}

// The exit is seen after the driver's pid was collected and given to the person's new shell, whose pipelines lead
// groups of their own under it: none of them is the driver's work. Catches a look that trusts the old pid.
void test_reused_root_pid_is_not_the_driver() {
    Rig r;
    const std::int64_t root = r.start();
    r.host.table.push_back(row(5001, root, 5001, "zsh"));
    r.poll(0);
    r.host.table = {row(root, 1, root, "bash", 900), row(6001, root, 6001, "make", 901), row(5001, 1, 5001, "zsh")};
    r.host.exit_all(0);
    r.poll(0);
    r.poll(0);
    CHECK(r.mgr->driver_pid("a") == -1);
    CHECK(r.host.job_signals.size() == 1 && r.host.job_signals[0].id == 5001);
    CHECK(!has(r.snap().ended.lines, "6001"));
}

// A driver that exits is held (its pid its own) until its exit is collected, and a look collects nothing.
void test_a_look_collects_no_exit() {
    MockProcessHost host;
    std::unique_ptr<ProcessHandle> h;
    CHECK(host.spawn(HarnessLaunchSpec{}, {}, h).is_ok());
    host.exit_all(0);
    CHECK(h->holds_pid() && h->holds_pid());
    CHECK(h->poll_exit().exited && !h->holds_pid());
}

// Jobs that finished before the last prompt are not told again at the driver's end: the harness was there to say so.
// Catches an idle AI told, after an ordinary stop, of commands it ran and read long ago.
void test_old_finished_jobs_are_not_news() {
    Rig r;
    const std::int64_t root = r.start();
    r.host.table.push_back(row(5001, root, 5001, "make"));
    r.poll(0);
    r.host.table.pop_back();
    r.poll(kJobRefreshMs);
    const std::uint64_t turn = r.prompt("thanks");
    r.done(turn);
    r.stop_and_start();
    CHECK(r.snap().ended.empty());
}

// A driver told to end keeps its grace: a job that only then leaves its group is ended too, once.
void test_job_started_in_the_grace() {
    Rig r;
    const std::int64_t root = r.start();
    r.host.table.push_back(row(5001, root, 5001, "zsh"));
    r.host.table.push_back(row(5002, root, root, "sh"));  // not yet a job
    r.host.on_signal = [](const MockProcessHost::JobSignal&) {};
    r.host.ignore_term = true;
    r.poll(0);
    CHECK(r.mgr->restart_driver("a", r.now).is_ok());
    CHECK(r.host.job_signals.size() == 1 && r.host.job_signals[0].id == 5001);
    CHECK(!has(r.snap().ended.lines, "5002"));
    for (auto& p : r.host.table) {
        if (p.pid == 5002) p.pgid = 5002;
    }
    r.poll(20);
    r.poll(20);
    CHECK(r.host.job_signals.size() == 2 && r.host.job_signals[1].id == 5002 && !r.host.job_signals[1].force);
    CHECK(has(r.snap().ended.lines, "sh (pid 5002): nexus asked it to stop at "));
    CHECK(r.snap().ended.lines.size() == 2);
    r.poll(DriverSessionManager::kTermGraceMs);
    CHECK(r.host.job_signals.size() == 2);
    r.poll(kJobTermGraceMs);
    CHECK(r.host.job_signals.size() == 4 && r.host.job_signals[2].force && r.host.job_signals[3].force);
}

void test_server_stop_sweeps_job_of_preparked_driver() {
    Rig r;
    const std::int64_t root = r.start();
    r.host.ignore_term = true;
    CHECK(r.mgr->restart_driver("a", r.now).is_ok());
    CHECK(r.host.job_signals.empty());

    r.host.table.push_back(row(5001, root, 5001, "make"));
    r.host.on_signal = [&](const MockProcessHost::JobSignal& signal) {
        CHECK(signal.group && signal.id == 5001);
        if (signal.force) r.host.table = {row(root, 1, root, "harness", 5)};
    };
    r.mgr->end_drivers([&] { return r.now; }, [&](int ms) { r.now += ms; });
    CHECK(r.host.job_signals.size() == 2);
    CHECK(!r.host.job_signals.front().force && r.host.job_signals.back().force);

    st::Bytes raw;
    SessionSnapshot stored;
    CHECK(r.store->try_get_bytes(DriverSessionManager::kSessionKind, "a", raw));
    CHECK(decode_session_record(st::ByteSpan(raw), stored).is_ok());
    CHECK(has(stored.ended.lines, "make (pid 5001): ended: nexus asked it to stop at "));
}

// /clear: what became of the old driver's jobs is said in the fresh context, and a notice already owed is not lost.
void test_clear_keeps_the_notice() {
    Rig r;
    std::int64_t root = r.start();
    r.host.table.push_back(row(5001, root, 5001, "zsh"));
    CHECK(r.mgr->handle_driver_crash("a").is_ok());
    root = r.start();
    r.host.table.push_back(row(5002, root, 5002, "make"));
    // Between its two commits, as the old driver's job is signalled: a server that died here would still owe the old
    // notice, and an "unknown" for the driver.
    int between = 0;
    r.host.on_signal = [&](const MockProcessHost::JobSignal&) {
        st::Bytes raw;
        SessionSnapshot stored;
        CHECK(r.store->try_get_bytes(DriverSessionManager::kSessionKind, "a", raw));
        CHECK(decode_session_record(st::ByteSpan(raw), stored).is_ok());
        CHECK(stored.durable_live && has(stored.ended.lines, "zsh (pid 5001): "));
        ++between;
    };
    CHECK(r.mgr->clear_session_context("a").is_ok());
    CHECK(between == 1);
    r.host.on_signal = nullptr;
    CHECK(has(r.snap().ended.lines, "zsh (pid 5001): ") && has(r.snap().ended.lines, "make (pid 5002): "));
    CHECK(!r.snap().durable_live);
    r.host.table.push_back(row(77, 1, 77, "other"));
    r.stop_and_start();
    CHECK(has(r.snap().ended.lines, "make (pid 5002): ") && !has(r.snap().ended.lines, "did not see that driver end"));
}

// A line over the limit makes nexus kill the driver; its exit, seen later, is not said to be the driver's own doing.
void test_cause_is_nexus_when_it_killed_it() {
    Rig r;
    r.host.set_stdout_line_limit(1024);
    r.start();
    r.prompt("go on");
    proto::ChildAgents kids;
    kids.count = 1;
    kids.labels = {"bench"};
    r.host.enqueue_stdout_all(proto::encode_driver_message(kids));
    r.poll(0);
    CHECK(r.snap().child_count == 1);
    r.host.enqueue_stdout_bytes_all(std::string(4096, 'x') + "\n");
    r.poll(0);
    r.poll(1);
    r.poll(DriverSessionManager::kEofReapGraceMs);
    CHECK(r.mgr->driver_pid("a") == -1);
    CHECK(has(r.snap().ended.lines, "sub-agent or task \"bench\" of your harness: nexus ended its driver at "));
}

#if !defined(_WIN32)
bool alive(pid_t p) { return ::kill(p, 0) == 0; }

pid_t read_pid(const std::filesystem::path& p) {
    for (int i = 0; i < 1000; ++i) {
        std::ifstream in(p);
        long v = 0;
        if (in >> v && v > 1) return static_cast<pid_t>(v);
        ::usleep(10'000);
    }
    CHECK(!"the fake harness never wrote its job's pid");
    return -1;
}

// The fake harness: two background programs, each in a group of its own as Claude Code starts its shells, one deaf to
// SIGTERM, then it reads its input until it is ended. Run in the session's project directory.
int fake_harness() {
    for (const char* file : {"job.pid", "deaf.pid"}) {
        const pid_t pid = ::fork();
        if (pid < 0) return 1;
        if (pid == 0) {
            (void)::setpgid(0, 0);
            if (std::string(file) == "deaf.pid") (void)::signal(SIGTERM, SIG_IGN);
            for (int fd = 0; fd < 3; ++fd) (void)::close(fd);
            {
                std::ofstream out(std::string(file) + ".tmp");
                out << ::getpid() << "\n";
            }
            (void)::rename((std::string(file) + ".tmp").c_str(), file);
            ::alarm(50);  // whatever happens to the test, it does not stay
            for (;;) ::pause();
        }
    }
    char c;
    while (::read(0, &c, 1) > 0) {
    }
    return 0;
}

// Real processes: both jobs outlived the driver before this row. At a crash of the driver the polls end them; at an
// ordinary stop the stop itself does. A program of this test's own, in its own group, is not touched.
void test_real_jobs_end(const std::string& self) {
    namespace fs = std::filesystem;
    const pid_t bystander = ::fork();
    CHECK(bystander >= 0);
    if (bystander == 0) {
        (void)::setpgid(0, 0);
        ::alarm(50);
        for (;;) ::pause();
    }
    for (const bool stop : {false, true}) {
        const fs::path dir = fs::current_path() / (stop ? "stop" : "crash");
        fs::remove_all(dir);
        fs::create_directories(dir / "project");
        auto disk = st::make_os_fs();
        std::unique_ptr<st::Store> store;
        CHECK(st::Store::open(*disk, (dir / "store").string(), st::OpenOptions{}, store).is_ok());
        auto host = make_os_process_host();
        std::unique_ptr<DriverSessionManager> mgr;
        std::uint64_t now = 1'000'000;
        CHECK(DriverSessionManager::open(*store, *host, "srv1", dir.string(), mgr, {}, now).is_ok());
        mgr->set_admin_authority([](const std::string&) { return true; });
        SessionConfig cfg;
        cfg.session_id = "a";
        cfg.ai_name = "ada";
        cfg.harness = Harness::Mock;
        cfg.binary = self;
        cfg.project_dir = (dir / "project").string();
        CHECK(mgr->create_or_update_session(cfg).is_ok());
        CHECK(mgr->start_driver("a").is_ok());
        const pid_t job = read_pid(dir / "project" / "job.pid");
        const pid_t deaf = read_pid(dir / "project" / "deaf.pid");
        CHECK(alive(job) && alive(deaf) && ::getpgid(job) == job);
        if (stop) {
            mgr->shutdown();
        } else {
            CHECK(mgr->handle_driver_crash("a").is_ok());
            for (int i = 0; i < 1000 && (alive(job) || alive(deaf)); ++i) {
                now += 50;
                CHECK(mgr->poll_session("a", 0, now).is_ok());
                ::usleep(5'000);
            }
        }
        for (int i = 0; i < 200 && (alive(job) || alive(deaf)); ++i) ::usleep(10'000);  // init collects them
        CHECK(!alive(job) && !alive(deaf));
        mgr.reset();
        CHECK(DriverSessionManager::open(*store, *host, "srv1", dir.string(), mgr, {}, now).is_ok());
        const auto& lines = mgr->session("a")->ended.lines;
        CHECK(has(lines, "(pid " + std::to_string(job) + "): ") && has(lines, "(pid " + std::to_string(deaf) + "): "));
        if (stop) CHECK(has(lines, "(pid " + std::to_string(deaf) + "): ended: nexus asked it to stop at "));
        CHECK(alive(bystander));
        CHECK(::waitpid(bystander, nullptr, WNOHANG) == 0);
    }
    (void)::kill(bystander, SIGKILL);
    (void)::waitpid(bystander, nullptr, 0);
}

std::vector<std::pair<pid_t, int>> g_signals;
pid_t g_leader = -1;

// Sends the signal on, after checking that the driver's exit has not been collected: only then is the number its own.
int watched_kill(pid_t target, int sig) {
    g_signals.emplace_back(target, sig);
    siginfo_t info{};
    CHECK(::waitid(P_PID, static_cast<id_t>(g_leader), &info, WEXITED | WNOHANG | WNOWAIT) == 0);
    return ::kill(target, sig);
}

// A driver that exits and leaves a child in its own group: the group is killed while the driver is still a zombie, and
// once its exit is collected no signal goes to the group's number again, which may be another program's by then.
// Catches a terminate() after the exit was collected signalling that number, as it did.
void test_group_signalled_only_while_held() {
    namespace fs = std::filesystem;
    const fs::path dir = fs::current_path() / "held";
    fs::remove_all(dir);
    fs::create_directories(dir);
    auto host = make_os_process_host();
    HarnessLaunchSpec spec;
    spec.cwd = dir.string();
    // The child is deaf to SIGTERM, stays in the driver's group, and ends by itself should the test not end it.
    spec.argv = {"/bin/sh", "-c",
                 "trap '' TERM; /bin/sleep 50 </dev/null >/dev/null 2>&1 & echo $! > child.tmp; "
                 "/bin/mv child.tmp child.pid; read -r go; exit 3"};
    std::unique_ptr<ProcessHandle> proc;
    CHECK(host->spawn(spec, {}, proc).is_ok());
    g_leader = static_cast<pid_t>(proc->pid());
    const pid_t child = read_pid(dir / "child.pid");
    CHECK(alive(child) && ::getpgid(child) == g_leader);
    set_kill_for_test(watched_kill);
    CHECK(!proc->poll_exit().exited && g_signals.empty());
    CHECK(proc->write_line("go").is_ok());
    ProcessExit ex;
    for (int i = 0; i < 1000 && !ex.exited; ++i) {
        ::usleep(5'000);
        ex = proc->poll_exit();
    }
    CHECK(ex.exited && ex.status == 3 && !proc->holds_pid());
    CHECK((g_signals == std::vector<std::pair<pid_t, int>>{{-g_leader, SIGKILL}}));
    for (int i = 0; i < 1000 && alive(child); ++i) ::usleep(5'000);  // init collects it
    CHECK(!alive(child));
    CHECK(proc->terminate(false).is_ok() && proc->terminate(true).is_ok());
    CHECK(proc->poll_exit().exited);
    proc.reset();
    host->reap_at_close();
    CHECK(g_signals.size() == 1);
    set_kill_for_test(nullptr);
}
#endif

}  // namespace

int main(int argc, char** argv) {
    const std::string mode = argc > 1 ? argv[1] : "";
#if !defined(_WIN32)
    if (mode.empty()) return fake_harness();  // as the Mock harness is started: with no argument
    if (mode == "--functional") {
        test_real_jobs_end(std::filesystem::absolute(argv[0]).string());
        test_group_signalled_only_while_held();
        std::printf("ended work, real processes: passed\n");
        return 0;
    }
#endif
    if (mode != "--unit") return 2;
    test_track();
    test_plan_and_lines();
    test_notice();
    test_restart_ends_jobs_and_says_so();
    test_kill_checks_the_start_time();
    test_no_table_no_signal();
    test_driver_exit_ends_jobs();
    test_interrupted_ordered_stop();
    test_ordered_stop_keeps_accepted_reply();
    test_ordinary_stop_owes_nothing(false);
    test_ordinary_stop_owes_nothing(true);
    test_stop_waits_for_jobs(false);
    test_stop_waits_for_jobs(true);
    test_upgrade_waits_for_job_cleanup();
    test_crash_is_unknown_and_repeats();
    test_crash_seals_saved_reply_once();
    test_crash_keeps_reply_sealed_by_visible_tool();
    test_confirmation_shares_the_first_answer_checkpoint();
    test_sealed_transcript_uses_one_commit_per_poll();
    test_list_and_release();
    test_swap_carries_the_jobs();
    test_reused_root_pid_is_not_the_driver();
    test_a_look_collects_no_exit();
    test_old_finished_jobs_are_not_news();
    test_job_started_in_the_grace();
    test_server_stop_sweeps_job_of_preparked_driver();
    test_clear_keeps_the_notice();
    test_cause_is_nexus_when_it_killed_it();
    std::printf("ended work: passed\n");
    return 0;
}
