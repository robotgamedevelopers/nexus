// The Grok child batch (app/drivers/grok_batch.h): ported from v1's drivers/rpc/test_grok_batch.py and
// test_acp_session_params.py (v1.0.80). No real time (a counter clock), no sockets, no network, no processes
// (MockProcessHost); the ledger is written in a private temporary directory.

#include "grok_batch.h"
#include "adapters.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <stdexcept>
#include <string>
#include <vector>

#if !defined(_WIN32)
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace {

using namespace nexus::app::drivers;
using namespace nexus::app::drivers::grok_batch;

int g_checks = 0;
int g_failed = 0;

#define CHECK(cond)                                                                    \
    do {                                                                               \
        ++g_checks;                                                                    \
        if (!(cond)) {                                                                 \
            ++g_failed;                                                                \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);       \
        }                                                                              \
    } while (0)

bool has(const std::string& s, std::string_view part) { return s.find(part) != std::string::npos; }

struct FakeClock {
    double now = 1000.0;
    Clock fn() {
        return [this] { return now; };
    }
};

JsonValue parse(const std::string& text) {
    JsonValue v;
    if (!parse_json(text, v).is_ok()) std::fprintf(stderr, "bad JSON in test: %s\n", text.c_str());
    return v;
}

JsonValue tasks_of(int n, const std::string& prefix = "t") {
    JsonValue::Array a;
    for (int i = 1; i <= n; ++i) {
        JsonValue::Object o;
        o["id"] = prefix + std::to_string(i);
        o["prompt"] = "work " + std::to_string(i);
        a.emplace_back(std::move(o));
    }
    return JsonValue(std::move(a));
}

JsonValue submit_args(const JsonValue& tasks, int limit = 0) {
    JsonValue::Object o;
    o["action"] = "submit";
    o["tasks"] = tasks;
    if (limit) o["limit"] = limit;
    return JsonValue(std::move(o));
}

JsonValue action(const std::string& a, const std::string& task_id = {}) {
    JsonValue::Object o;
    o["action"] = a;
    if (!task_id.empty()) o["task_id"] = task_id;
    return JsonValue(std::move(o));
}

// A worker host whose children the test ends.
struct FakeHost : GrokWorkerHost {
    std::vector<std::string> started, ended;
    std::set<std::string> live;
    void start(const BatchTask& t) override {
        started.push_back(t.id);
        live.insert(t.id);
    }
    void terminate(const std::string& id) override {
        ended.push_back(id);
        live.erase(id);
    }
};

struct TempHome {
    std::string path;
    TempHome() {
#if !defined(_WIN32)
        std::string pattern = (std::filesystem::temp_directory_path() / "grok-batch-test-XXXXXX").string();
        const char* created = ::mkdtemp(pattern.data());
        if (!created) throw std::runtime_error("could not create Grok batch test directory");
        path = created;
#endif
    }
    ~TempHome() { std::filesystem::remove_all(path); }
    std::string ledger(const std::string& conv) const { return path + "/.nexus-grok-batches/" + conv + ".json"; }
};

// ---- the state machine ----

void test_one_child_lifecycle_and_kept_result() {
    FakeClock c;
    GrokBatchState st(4, c.fn());
    SubmitResult r;
    CHECK(st.submit(tasks_of(1), nullptr, "", r).is_ok());
    CHECK(r.batch_id == "b1");
    CHECK(r.promoted == std::vector<std::string>{"t1"});
    CHECK(st.task("t1")->state == TaskState::Working);
    st.mark_waiting("t1", "running project_shell");
    CHECK(st.task("t1")->state == TaskState::Waiting);
    c.now += 2.0;
    CHECK(st.complete("t1", "  done  ").empty());
    CHECK(st.task("t1")->result == "done");
    CHECK(has(st.format_status({}, {}, true), "  result: done"));
    CHECK(has(st.format_status(), "- t1 [finished] batch=b1 placement=local label='t1' (2.0s)"));
    CHECK(has(st.format_results(), "=== t1 (t1) [placement=local] ===\ndone"));
    CHECK(st.health_line() == "Grok batch: depth 1; batch 0/4 active (queued 0, finished 1, refused 0); remote shell jobs 0.");
}

void test_64_tasks_limit_and_refill() {
    FakeClock c;
    GrokBatchState st(1024, c.fn());
    SubmitResult r;
    const JsonValue limit(8);
    CHECK(st.submit(tasks_of(64), &limit, "", r).is_ok());
    CHECK(r.promoted.size() == 8);
    CHECK(st.counts().queued == 56);
    CHECK(has(st.task("t9")->reason, "at concurrency limit (8/8)"));
    for (int i = 1; i <= 64; ++i) {
        c.now += 1.0;
        (void)st.complete("t" + std::to_string(i), "r");
        CHECK(st.active_count() <= 8);
    }
    CHECK(st.counts().finished == 64);
    CHECK(has(st.format_status(), "Throughput: 64 finished"));
    // 80 lines shown; the rest are said, to be read by task id.
    SubmitResult r2;
    CHECK(st.submit(tasks_of(30, "u"), nullptr, "", r2).is_ok());
    CHECK(has(st.format_status(), "... (14 more tasks omitted; filter by batch_id or task_id)"));
}

void test_large_batch_queues_above_concurrency_limit() {
    FakeClock c;
    FakeHost host;
    GrokBatchRunner runner(1024, &host, c.fn());
    const auto submitted = runner.handle_tool(submit_args(tasks_of(1500)));
    CHECK(submitted && !submitted->is_error && has(submitted->text, "1500 accepted, 0 refused"));
    CHECK(host.started.size() == 1024);
    CHECK(runner.state().counts().queued == 476);
    for (int i = 1; i <= 476; ++i) runner.worker_finished("t" + std::to_string(i), "done");
    CHECK(host.started.size() == 1500);
    CHECK(host.started.size() > 1024 && host.started[1024] == "t1025");
    CHECK(!host.started.empty() && host.started.back() == "t1500");
    CHECK(runner.state().counts().queued == 0);
    CHECK(runner.state().active_count() == 1024);
    c.now += 901.0;
    runner.poll();
    CHECK(host.ended.empty());
}

void test_native_release_refills_batch_without_another_tool_call() {
    FakeClock c;
    FakeHost host;
    GrokBatchRunner runner(1, &host, c.fn());
    runner.set_native_running(1);
    (void)runner.handle_tool(submit_args(tasks_of(2)));
    CHECK(host.started.empty());
    CHECK(runner.state().counts().queued == 2);
    runner.set_native_running(0);
    CHECK(host.started == std::vector<std::string>{"t1"});
    runner.worker_finished("t1", "done");
    CHECK((host.started == std::vector<std::string>{"t1", "t2"}));
}

void test_failed_launch_preserves_fifo_refill() {
    struct FailingHost : FakeHost {
        GrokBatchRunner* runner = nullptr;
        void start(const BatchTask& task) override {
            if (task.id == "t1") runner->worker_failed(task.id, "could not spawn");
            else FakeHost::start(task);
        }
    };
    FakeClock c;
    FailingHost host;
    GrokBatchRunner runner(2, &host, c.fn());
    host.runner = &runner;
    (void)runner.handle_tool(submit_args(tasks_of(3)));
    CHECK((host.started == std::vector<std::string>{"t2", "t3"}));
    CHECK(runner.state().counts().refused == 1);

    GrokBatchRunner no_host(1, nullptr, c.fn());
    (void)no_host.handle_tool(submit_args(tasks_of(3)));
    CHECK(no_host.state().counts().refused == 3);
    CHECK(no_host.state().counts().queued == 0);
    CHECK(no_host.state().active_count() == 0);
}

void test_refusal_id_collision_preserves_running_worker() {
    FakeClock c;
    FakeHost host;
    GrokBatchRunner runner(1, &host, c.fn());
    (void)runner.handle_tool(parse(R"({"action":"submit","tasks":[{"id":"b2-t1","prompt":"work"}]})"));
    const auto rejected = runner.handle_tool(parse(R"({"action":"submit","tasks":[null]})"));
    CHECK(rejected && !rejected->is_error && has(rejected->text, "0 accepted, 1 refused"));
    CHECK(runner.state().task("b2-t1")->state == TaskState::Working);
    CHECK(runner.state().counts().refused == 1);
    runner.stop();
    CHECK(host.ended == std::vector<std::string>{"b2-t1"});
    const auto invalid = runner.handle_tool(parse(R"({"action":"submit","limit":1.5,"tasks":[{"prompt":"new work"}]})"));
    CHECK(invalid && invalid->is_error);
    CHECK(runner.state().stopped());
}

void test_duplicate_and_invalid_refused_with_reasons() {
    FakeClock c;
    GrokBatchState st(4, c.fn());
    SubmitResult r;
    CHECK(st.submit(parse(R"([{"id":"a","prompt":"x"},{"id":"a","prompt":"y"},{"id":"b","prompt":"  "},
                              {"id":"","prompt":"z"},7,{"prompt":"auto"}])"),
                    nullptr, "", r).is_ok());
    CHECK(r.submitted.size() == 6);
    CHECK(has(st.task("a#dup-1-2")->reason, "duplicate task id 'a' already exists (state=queued)"));
    CHECK(st.task("b")->reason == "missing or empty prompt");
    CHECK(st.task("b1-t4")->reason == "invalid task id");
    CHECK(st.task("b1-t5")->reason == "task entry is not an object");
    CHECK(st.task("b1-t6")->state == TaskState::Working);
    CHECK(!st.submit(JsonValue::array(), nullptr, "", r).is_ok());
    const JsonValue zero(0);
    CHECK(!st.submit(tasks_of(1, "z"), &zero, "", r).is_ok());
}

void test_cancel_and_stop_keep_results_and_block_refill() {
    FakeClock c;
    GrokBatchState st(2, c.fn());
    SubmitResult r;
    CHECK(st.submit(tasks_of(4), nullptr, "", r).is_ok());
    (void)st.complete("t1", "kept");
    CHECK(st.task("t3")->state == TaskState::Working);
    auto ended = st.cancel("t2");
    CHECK(ended == std::vector<std::string>{"t2"});
    CHECK(st.task("t4")->state == TaskState::Working);  // the cancel's refill
    ended = st.stop();
    CHECK(ended.size() == 2);
    CHECK(st.stopped());
    CHECK(st.task("t1")->result == "kept");
    CHECK(st.task("t3")->reason == "stopped by user");
    CHECK(st.refill().empty());
    CHECK(has(st.format_status(), "State: stopped"));
}

// ---- the runner ----

void test_runner_refill_wait_and_answers() {
    FakeClock c;
    FakeHost host;
    GrokBatchRunner runner(1024, &host, c.fn());
    std::map<std::uint64_t, std::string> answers;
    runner.set_on_answer([&](std::uint64_t id, const ToolResult& r) { answers[id] = r.text; });
    auto res = runner.handle_tool(submit_args(tasks_of(64), 4), 1);
    CHECK(res && !res->is_error && has(res->text, "Submitted batch b1: 64 accepted, 0 refused."));
    CHECK(host.started.size() == 4);
    // A wait with no timeout ceiling (#2046): a day.
    auto w = runner.handle_tool(parse(R"({"action":"wait","timeoutSeconds":86400})"), 7);
    CHECK(!w.has_value());
    runner.worker_finished("t1", "one");
    CHECK(answers.count(7) && has(answers[7], "result: one"));
    CHECK(host.started.size() == 5);  // refilled
    auto all = runner.handle_tool(parse(R"({"action":"wait","all":true,"timeoutSeconds":5})"), 8);
    CHECK(!all.has_value());
    c.now += 6.0;
    runner.poll();
    CHECK(answers.count(8));
    for (int i = 2; i <= 64; ++i) runner.worker_finished("t" + std::to_string(i), "r");
    CHECK(runner.state().counts().finished == 64);
    auto done = runner.handle_tool(parse(R"({"action":"wait"})"), 9);
    CHECK(done.has_value());  // nothing unfinished: answered at once
    CHECK(runner.handle_tool(action("bogus"))->is_error);
}

void test_runner_wait_for_task_ignores_other_completions() {
    FakeClock c;
    FakeHost host;
    GrokBatchRunner runner(2, &host, c.fn());
    std::map<std::uint64_t, std::string> answers;
    runner.set_on_answer([&](std::uint64_t id, const ToolResult& r) { answers[id] = r.text; });
    (void)runner.handle_tool(submit_args(tasks_of(2)));

    const auto wait = runner.handle_tool(parse(R"({"action":"wait","task_id":"t2","all":false})"), 7);
    CHECK(!wait.has_value());
    runner.worker_finished("t1", "other result");
    CHECK(answers.empty());
    runner.worker_finished("t2", "requested result");
    CHECK(answers.count(7) && has(answers[7], "result: requested result"));
}

void test_runner_cancel_starts_what_its_refill_promoted() {
    FakeClock c;
    FakeHost host;
    GrokBatchRunner runner(1024, &host, c.fn());
    (void)runner.handle_tool(submit_args(tasks_of(3), 1));
    CHECK(host.started == std::vector<std::string>{"t1"});
    auto r = runner.handle_tool(action("cancel", "t1"));
    CHECK(r && has(r->text, "(1 running stopped)"));
    CHECK(host.ended == std::vector<std::string>{"t1"});
    // Negative control for v1's #2054 trace finding: the promoted t2 has a child, not only a "working" state.
    CHECK(host.started.size() == 2 && host.started[1] == "t2");
    CHECK(runner.running("t2"));
    runner.worker_finished("t1", "late");  // an end from a terminated child is ignored
    CHECK(runner.state().task("t1")->state == TaskState::Cancelled);
}

void test_runner_failure_and_timeout_reported_as_themselves() {
    FakeClock c;
    FakeHost host;
    GrokBatchRunner runner(1024, &host, c.fn());
    runner.set_task_timeout(60);
    (void)runner.handle_tool(submit_args(tasks_of(2)));
    runner.worker_failed("t1", "grok worker exited before answering");
    CHECK(runner.state().task("t1")->reason == "worker failed: grok worker exited before answering");
    c.now += 61;
    runner.poll();
    CHECK(has(runner.state().task("t2")->reason, "timed out: the worker ran past its 60.0s task limit"));
    CHECK(host.ended == std::vector<std::string>{"t2"});
}

void test_end_reasons() {
    CHECK(turn_end(TurnOutcome::Stopped, false).kind == EndKind::Stop);
    CHECK(turn_end(TurnOutcome::Stopped, false).reason == kStoppedByUser);
    CHECK(turn_end(TurnOutcome::Ok, true).reason == kDriverStopped);
    CHECK(turn_end(TurnOutcome::Ok, false).kind == EndKind::Clear);
    CHECK(turn_end(TurnOutcome::Ok, false).reason == kHostEnded);
    CHECK(turn_end(TurnOutcome::Error, false).reason == kTurnFailed);
    CHECK(host_end("x", true, false).reason == kStoppedByUser);
    CHECK(host_end("x", false, true).reason == kDriverStopped);
    CHECK(host_end("its account was signed out", false, false).reason ==
          "its Grok host ended: its account was signed out");

    FakeClock c;
    FakeHost host;
    GrokBatchRunner runner(1024, &host, c.fn());
    (void)runner.handle_tool(submit_args(tasks_of(1)));
    runner.end(turn_end(TurnOutcome::Error, false));
    // Negative control for the driver before turn_end: never "conversation cleared" for a failed turn.
    CHECK(runner.state().task("t1")->reason == kTurnFailed);
    CHECK(!runner.state().stopped());
    (void)runner.handle_tool(submit_args(tasks_of(1, "s")));
    runner.end(host_end("the person stopped your turn", true, false));
    CHECK(runner.state().task("s1")->reason == kStoppedByUser);
    CHECK(runner.state().stopped());
}

// ---- the ledger ----

#if !defined(_WIN32)

void test_restart_round_trip_reports_lost_and_keeps_results() {
    TempHome home;
    FakeClock c;
    FakeHost host;
    int sweeps = 0;
    auto sweep = [&](const std::string&) { ++sweeps; return 1; };
    {
        GrokBatchRunner old(1024, &host, c.fn(), sweep);
        old.attach_ledger(home.path, "conv-1");
        (void)old.handle_tool(submit_args(tasks_of(3), 2));
        old.worker_finished("t1", "kept result");
        CHECK(old.state().save_problem().empty());
        // the driver dies here: nothing more is written
    }
    struct stat info {};
    CHECK(::stat(home.ledger("conv-1").c_str(), &info) == 0 && (info.st_mode & 0777) == 0600);
    CHECK(::stat((home.path + "/.nexus-grok-batches").c_str(), &info) == 0 && (info.st_mode & 0777) == 0700);
    {
        std::ifstream f(home.ledger("conv-1"));
        const std::string data((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
        CHECK(!has(data, "work 1"));  // prompts are never kept
    }
    c.now += 100;
    FakeHost host2;
    GrokBatchRunner next(1024, &host2, c.fn(), sweep);
    next.attach_ledger(home.path, "conv-1");
    const auto& st = next.state();
    CHECK(st.task("t1")->state == TaskState::Finished && st.task("t1")->result == "kept result");
    CHECK(st.task("t2")->state == TaskState::Cancelled && st.task("t2")->reason == kLostRunning);
    CHECK(st.task("t3")->state == TaskState::Cancelled && st.task("t3")->reason == kLostRunning);
    CHECK(sweeps == 1 && next.swept() == 1);
    CHECK(has(st.format_status(), "Driver restart: 3 tasks restored from the saved ledger; 2 of them"));
    CHECK(has(st.health_line(), "restored after a driver restart (2 lost)"));
    CHECK(host2.started.empty());  // a restored task never runs again
    // The batch sequence goes on: no id given twice.
    auto r = next.handle_tool(submit_args(tasks_of(1, "n")));
    CHECK(r && has(r->text, "Submitted batch b2"));
    // A second restart keeps the restored state.
    GrokBatchRunner third(1024, nullptr, c.fn(), sweep);
    third.attach_ledger(home.path, "conv-1");
    CHECK(third.state().task("t2")->reason == kLostRunning);
    CHECK(third.state().task("n1")->reason == kLostRunning);
    // Same conversation again: no-op; another: empty.
    third.attach_ledger(home.path, "conv-1");
    GrokBatchRunner other(1024, nullptr, c.fn());
    other.attach_ledger(home.path, "conv-2");
    CHECK(other.state().order().empty());
}

void test_queued_task_lost_says_so() {
    TempHome home;
    FakeClock c;
    FakeHost host;
    {
        GrokBatchRunner old(1024, &host, c.fn());
        old.attach_ledger(home.path, "c");
        (void)old.handle_tool(submit_args(tasks_of(2), 1));
    }
    GrokBatchRunner next(1024, nullptr, c.fn());
    next.attach_ledger(home.path, "c");
    CHECK(next.state().task("t2")->reason == kLostQueued);
}

void test_unread_ledgers_are_said_never_a_crash() {
    TempHome home;
    FakeClock c;
    const std::string dir = home.path + "/.nexus-grok-batches";
    ::mkdir(dir.c_str(), 0700);
    auto write = [&](const std::string& conv, const std::string& text, mode_t mode) {
        const std::string p = home.ledger(conv);
        std::ofstream(p) << text;
        ::chmod(p.c_str(), mode);
    };
    write("bad-json", "{nope", 0600);
    write("bad-mode", "{}", 0644);
    write("other", R"({"format":"nexus-grok-batch-ledger","version":1,"conversation":"else"})", 0600);
    write("version", R"({"format":"nexus-grok-batch-ledger","version":2})", 0600);
    CHECK(::symlink(home.ledger("bad-json").c_str(), home.ledger("link").c_str()) == 0);
    const std::map<std::string, std::string> want = {
        {"bad-json", "not JSON"}, {"bad-mode", "its mode is 0644"}, {"other", "a ledger of another conversation"},
        {"version", "a ledger of version 2"}, {"link", "(a link)"}};
    for (const auto& [conv, why] : want) {
        GrokBatchRunner r(1024, nullptr, c.fn());
        r.attach_ledger(home.path, conv);
        CHECK(has(r.state().format_status(), "the saved batch ledger was not read"));
        CHECK(has(r.state().restart_note(), why));
        CHECK(has(r.state().health_line(), "saved ledger not read"));
    }
    // A directory that is not private is never read.
    ::chmod(dir.c_str(), 0755);
    GrokBatchRunner r(1024, nullptr, c.fn());
    r.attach_ledger(home.path, "bad-json");
    CHECK(has(r.state().restart_note(), "not the driver's own private directory"));
    // ...and a save into it is said, not silent.
    (void)r.handle_tool(submit_args(tasks_of(1)));
    CHECK(has(r.state().format_status(), "Ledger: not saved"));
    CHECK(has(r.state().health_line(), "ledger not saved"));
}

void test_reads_a_v1_ledger() {
    // A ledger as v1's Python driver writes it (json.dumps, float times): the v2 driver reads it at cutover.
    TempHome home;
    const std::string dir = home.path + "/.nexus-grok-batches";
    ::mkdir(dir.c_str(), 0700);
    const std::string p = home.ledger("v1conv");
    std::ofstream(p) << R"({"format":"nexus-grok-batch-ledger","version":1,"conversation":"v1conv","saved_at":12.5,)"
                        R"("batch_seq":3,"task_seq":0,"limit":2,"stopped":false,"first_started_at":1.25,"tasks":[)"
                        R"({"id":"a","batch_id":"b1","label":"a","placement":"local","model":"","state":"finished",)"
                        R"("reason":"","next_step":"","result":"ok","created_at":1.0,"started_at":1.25,"finished_at":3.5},)"
                        R"({"id":"b","batch_id":"b3","label":"b","placement":"local","model":"","state":"waiting",)"
                        R"("reason":"running x","next_step":"","result":"","created_at":4.0,"started_at":5.0,"finished_at":null}]})";
    ::chmod(p.c_str(), 0600);
    FakeClock c;
    GrokBatchRunner r(1024, nullptr, c.fn());
    r.attach_ledger(home.path, "v1conv");
    CHECK(r.state().task("a")->result == "ok");
    CHECK(r.state().task("b")->reason == kLostRunning);
    CHECK(r.state().batch_seq() == 3);
}

#endif

void test_orphaned_workers_only_the_ones_no_driver_holds() {
    const std::string marker = "/h/.grok/agents/nexus-worker.md";
    std::vector<ProcRow> rows = {
        {10, 1, 10, "/usr/bin/sandbox-exec ... agent --no-leader --agent-profile " + marker + " stdio"},  // orphan
        {20, 30, 20, "grok agent --agent-profile " + marker + " stdio"},  // its driver lives
        {30, 1, 30, "nexus-driver --session x"},
        {40, 1, 41, "grok agent --agent-profile " + marker + " stdio"},  // not a group leader
        {50, 1, 50, "grok agent --agent-profile /other/.grok/agents/nexus-worker.md stdio"},
    };
    CHECK(orphaned_workers(rows, marker, "nexus-driver") == std::vector<std::int64_t>{10});
}

// ---- one session/new constructor, the worker's ACP conversation ----

void test_session_params_have_name_and_env() {
    const McpCommand mcp{"/usr/bin/nc", {"-U", "/s/project.sock"}};
    const JsonValue p = acp_session_params("/h/room", &mcp);
    const JsonValue* s = &(*p.get("mcpServers")->as_array())[0];
    CHECK(s->get_str("name") == std::optional<std::string>("nexus_project"));
    CHECK(s->get_str("command") == std::optional<std::string>("/usr/bin/nc"));
    CHECK(s->get("args")->as_array()->size() == 2);
    CHECK(s->get("env") && s->get("env")->is_array());
    CHECK(acp_session_params("/h/room", nullptr).get("mcpServers")->as_array()->empty());

    const HarnessAdapter parent(Harness::Grok);
    JsonValue request;
    CHECK(parse_json(parent.encode_session_open(1, "/h/room", "", true, {}, {}, &mcp), request).is_ok());
    CHECK(request.get("params") && *request.get("params") == p);
    CHECK(parse_json(parent.encode_session_open(2, "/h/room", "existing", false, {}, {}, &mcp), request).is_ok());
    CHECK(request.get_str("method") == "session/load");
    JsonValue expected = acp_session_params("/h/room", nullptr);
    (*expected.as_object_mut())["sessionId"] = "existing";
    CHECK(request.get("params") && *request.get("params") == expected);
}

// A Grok worker as the harness answers: session/new refused unless every McpServer has name, command, args and env
// (the 2026-12-14 refusal of every child).
std::vector<std::string> fake_grok(std::string_view line, std::vector<JsonValue>* seen) {
    JsonValue m;
    (void)parse_json(line, m);
    if (seen) seen->push_back(m);
    const auto method = m.get_str("method").value_or("");
    const std::string id = m.get("id") ? m.get("id")->dump() : "null";
    if (method == "initialize") return {R"({"jsonrpc":"2.0","id":)" + id + R"(,"result":{}})"};
    if (method == "session/new") {
        for (const JsonValue& s : *m.get("params")->get("mcpServers")->as_array()) {
            if (!s.get("name") || !s.get("command") || !s.get("args") || !s.get("env")) {
                return {R"({"jsonrpc":"2.0","id":)" + id +
                        R"(,"error":{"code":-32602,"message":"Invalid params","data":"untagged enum McpServer"}})"};
            }
        }
        return {R"({"jsonrpc":"2.0","id":)" + id + R"(,"result":{"sessionId":"w-1"}})"};
    }
    if (method == "session/set_config_option") return {R"({"jsonrpc":"2.0","id":)" + id + R"(,"result":{}})"};
    if (method == "session/prompt") {
        return {R"({"jsonrpc":"2.0","method":"session/update","params":{"sessionId":"w-1","update":{"sessionUpdate":"tool_call","title":"project_shell"}}})",
                R"({"jsonrpc":"2.0","id":99,"method":"session/request_permission","params":{"sessionId":"w-1","toolCall":{"rawInput":{"variant":"UseTool","tool_name":"nexus_project__project_shell"},"_meta":{"x.ai/tool":{"name":"use_tool"}}},"options":[{"kind":"allow_once","optionId":"yes"},{"kind":"reject_once","optionId":"no"}]}})",
                R"({"jsonrpc":"2.0","method":"session/update","params":{"sessionId":"w-1","update":{"sessionUpdate":"agent_message_chunk","content":{"type":"text","text":"the answer"}}}})",
                R"({"jsonrpc":"2.0","id":)" + id + R"(,"result":{"stopReason":"end_turn"}})"};
    }
    return {};
}

void test_worker_session_new_is_the_parents() {
    std::vector<JsonValue> seen;
    MockProcessHost procs([&](std::string_view line) { return fake_grok(line, &seen); });
    HarnessLaunchSpec parent;
    parent.harness = Harness::Grok;
    parent.argv = {"/usr/bin/sandbox-exec", "-p", "x", "/bin/grok", "agent", "--no-leader", "--agent-profile",
                   "/h/room/nexus-bus-agent.md", "stdio"};
    HarnessLaunchSpec worker;
    CHECK(build_grok_worker_launch_spec(parent, "/h", worker).is_ok());
    CHECK(worker.argv[7] == "/h/.grok/agents/nexus-worker.md");
    const McpCommand mcp{"/usr/bin/nc", {"-U", "/s/p.sock"}};
    ProcessGrokWorkerHost host(procs, worker, "/h/room", mcp, {"project_shell"});
    FakeClock c;
    GrokBatchRunner runner(1024, &host, c.fn());
    host.bind(&runner);
    bool saw_waiting = false;
    runner.set_on_change([&] {
        const BatchTask* t = runner.state().task("t1");
        saw_waiting = saw_waiting || (t && t->state == TaskState::Waiting);
    });
    (void)runner.handle_tool(parse(R"({"action":"submit","tasks":[{"id":"t1","prompt":"go","model":"grok-4"}]})"));
    for (int i = 0; i < 4 && host.live(); ++i) host.pump();
    CHECK(runner.state().task("t1")->state == TaskState::Finished);
    CHECK(runner.state().task("t1")->result == "the answer");
    CHECK(saw_waiting);
    CHECK(procs.spawned_specs().size() == 1 && procs.spawned_specs()[0].cwd == "/h/room");
    const JsonValue* sent_new = nullptr;
    bool allowed = false, model_set = false;
    for (const auto& m : seen) {
        if (m.get_str("method") == std::optional<std::string>("session/new")) sent_new = m.get("params");
        if (m.get_str("method") == std::optional<std::string>("session/set_config_option")) model_set = true;
        if (const JsonValue* r = m.get("result")) {
            allowed = allowed || r->get("outcome")->get_str("optionId") == std::optional<std::string>("yes");
        }
    }
    CHECK(sent_new && *sent_new == acp_session_params("/h/room", &mcp));
    CHECK(allowed && model_set);
}

void test_malformed_session_new_is_refused_with_the_harness_cause() {
    // Negative control: a worker whose session/new is not the parent's shape (the 2026-12-14 entry: command and args
    // only) is refused by the harness, and the task says so with the harness's own words.
    GrokWorkerSession bare("/h/room", std::nullopt, {}, "", "", "go");
    std::vector<std::string> w;
    (void)bare.begin();
    const auto ev = bare.feed(R"({"jsonrpc":"2.0","id":2,"error":{"code":-32602,"message":"Invalid params"}})", w);
    CHECK(ev.kind == GrokWorkerSession::Event::Kind::None);  // id 2 is not the awaited initialize (1)
    const auto init = bare.feed(R"({"jsonrpc":"2.0","id":1,"result":{}})", w);
    CHECK(init.kind == GrokWorkerSession::Event::Kind::None && w.size() == 1);
    const auto refused = bare.feed(R"({"jsonrpc":"2.0","id":2,"error":{"code":-32602,"message":"Invalid params"}})", w);
    CHECK(refused.kind == GrokWorkerSession::Event::Kind::Failed && has(refused.text, "Invalid params"));
    GrokWorkerSession gone("/h/room", std::nullopt, {}, "", "", "go");
    (void)gone.begin();
    CHECK(gone.eof().text == kWorkerExited);
}

// v1 test_grok_batch.py: a worker's turn is a result only when Grok ended it itself.
void test_a_turn_grok_cancelled_is_no_result() {
    const auto turn = [](const std::string& answer, const std::string& said) {
        GrokWorkerSession w("/h/room", std::nullopt, {"project_shell"}, "", "", "go");
        std::vector<std::string> out;
        (void)w.begin();
        (void)w.feed(R"({"id":1,"result":{}})", out);
        (void)w.feed(R"({"id":2,"result":{"sessionId":"w"}})", out);
        (void)w.feed(R"({"method":"session/update","params":{"update":{"sessionUpdate":"tool_call_update","status":"completed"}}})", out);
        (void)w.feed(R"({"id":7,"method":"session/request_permission","params":{"sessionId":"w","toolCall":{"rawInput":{"variant":"UseTool","tool_name":"open_page"},"_meta":{"x.ai/tool":{"name":"use_tool"}}},"options":[{"kind":"allow_once","optionId":"y"},{"kind":"reject_once","optionId":"n"}]}})", out);
        (void)w.feed(R"({"method":"session/update","params":{"update":{"sessionUpdate":"agent_message_chunk","content":{"type":"text","text":")" + said + "\"}}}}", out);
        return w.feed(R"({"id":3,"result":)" + answer + "}", out);
    };
    const auto cut = turn(R"({"stopReason":"cancelled"})", "First I'll read the sources");
    CHECK(cut.kind == GrokWorkerSession::Event::Kind::Failed);
    CHECK(cut.text == "grok worker stopped: cancelled after 1 tool call(s) ran; nexus refused open_page; its last words: "
                      "First I'll read the sources");
    CHECK(has(turn("{}", "").text, "grok worker stopped: no stopReason after 1"));
    CHECK(turn(R"({"stopReason":"cancelled"})", std::string(500, 'x')).text.size() < 420);
    const auto done = turn(R"({"stopReason":"end_turn"})", "done");
    CHECK(done.kind == GrokWorkerSession::Event::Kind::Finished && done.text == "done");
}

// v1 test_child_model_effort.py: a task's effort, set on its session after the model; one Grok refuses is no failure.
void test_a_task_runs_at_its_effort() {
    FakeClock c;
    GrokBatchState st(4, c.fn());
    SubmitResult r;
    CHECK(st.submit(parse(R"([{"id":"a","prompt":"go","effort":" high "},{"id":"b","prompt":"go"},{"id":"c","prompt":"go","effort":"High!"}])"),
                    nullptr, "", r).is_ok());
    CHECK(st.task("a")->effort == "high" && st.task("b")->effort.empty());
    CHECK((st.active_runs() == std::vector<std::pair<std::string, std::string>>{{"", "high"}, {"", "medium"}}));
    CHECK(st.task("c")->state == TaskState::Refused && st.task("c")->reason == "effort 'High!' is not an effort level");
    const JsonValue kept = st.to_record("conv");
    GrokBatchState next(4, c.fn());
    (void)next.restore(kept);
    CHECK(next.task("a")->effort == "high");

    for (const bool taken : {true, false}) {
        GrokWorkerSession w("/h/room", std::nullopt, {}, "grok-4", "high", "go");
        std::vector<std::string> out;
        (void)w.begin();
        (void)w.feed(R"({"id":1,"result":{}})", out);
        (void)w.feed(R"({"id":2,"result":{"sessionId":"w"}})", out);
        (void)w.feed(R"({"id":3,"result":{}})", out);
        CHECK(out.size() == 3);
        const JsonValue asked = parse(out.back());
        CHECK(asked.get_str("method") == std::optional<std::string>("session/set_config_option"));
        CHECK(asked.get("params")->get_str("configId") == std::optional<std::string>("reasoning_effort"));
        CHECK(asked.get("params")->get_str("value") == std::optional<std::string>("high"));
        const auto ev = w.feed(taken ? R"({"id":4,"result":{}})" : R"({"id":4,"error":{"code":-32602,"message":"no"}})", out);
        CHECK(ev.kind == GrokWorkerSession::Event::Kind::None && out.size() == 4);
        CHECK(parse(out.back()).get_str("method") == std::optional<std::string>("session/prompt"));
    }
}

void test_permission_only_served_tools_on_own_session() {
    const std::set<std::string> tools = {"project_shell"};
    auto ask = [&](const std::string& sid, const std::string& tool, const std::string& via) {
        JsonValue p = parse(R"({"sessionId":")" + sid + R"(","toolCall":{"rawInput":{"variant":"UseTool","tool_name":")" +
                            tool + R"("},"_meta":{"x.ai/tool":{"name":")" + via +
                            R"("}}},"options":[{"kind":"allow_once","optionId":"y"},{"kind":"reject_once","optionId":"n"}]})");
        return grok_permission_outcome(p, "w-1", tools).get_str("optionId").value_or("");
    };
    CHECK(ask("w-1", "nexus_project__project_shell", "use_tool") == "y");
    CHECK(ask("w-2", "nexus_project__project_shell", "use_tool") == "n");
    // A served tool's bare name goes ahead: Grok fails that call itself. Its own tools by name do not.
    CHECK(ask("w-1", "project_shell", "use_tool") == "y");
    CHECK(ask("w-1", "open_page", "use_tool") == "n");
    CHECK(ask("w-1", "nexus_project__other", "use_tool") == "n");
    CHECK(ask("w-1", "nexus_project__project_shell", "task") == "n");
    // A worker cannot start children (depth 1): its task tool is refused.
    JsonValue task = parse(R"({"sessionId":"w-1","toolCall":{"rawInput":{"variant":"Task","subagent_type":"nexus-worker"},"_meta":{"x.ai/tool":{"name":"task"}}},"options":[{"kind":"allow_once","optionId":"y"},{"kind":"reject_once","optionId":"n"}]})");
    CHECK(grok_permission_outcome(task, "w-1", tools).get_str("optionId") == std::optional<std::string>("n"));
}

} // namespace

int main() {
    std::printf("Running app_drivers grok_batch tests:\n");
    test_one_child_lifecycle_and_kept_result();
    test_64_tasks_limit_and_refill();
    test_large_batch_queues_above_concurrency_limit();
    test_native_release_refills_batch_without_another_tool_call();
    test_refusal_id_collision_preserves_running_worker();
    test_failed_launch_preserves_fifo_refill();
    test_duplicate_and_invalid_refused_with_reasons();
    test_cancel_and_stop_keep_results_and_block_refill();
    test_runner_refill_wait_and_answers();
    test_runner_wait_for_task_ignores_other_completions();
    test_runner_cancel_starts_what_its_refill_promoted();
    test_runner_failure_and_timeout_reported_as_themselves();
    test_end_reasons();
#if !defined(_WIN32)
    test_restart_round_trip_reports_lost_and_keeps_results();
    test_queued_task_lost_says_so();
    test_unread_ledgers_are_said_never_a_crash();
    test_reads_a_v1_ledger();
#endif
    test_orphaned_workers_only_the_ones_no_driver_holds();
    test_session_params_have_name_and_env();
    test_worker_session_new_is_the_parents();
    test_malformed_session_new_is_refused_with_the_harness_cause();
    test_a_turn_grok_cancelled_is_no_result();
    test_a_task_runs_at_its_effort();
    test_permission_only_served_tools_on_own_session();
    if (g_failed) {
        std::printf("FAILED %d of %d checks\n", g_failed, g_checks);
        return 1;
    }
    std::printf("ALL PASSED (%d checks)\n", g_checks);
    return 0;
}
