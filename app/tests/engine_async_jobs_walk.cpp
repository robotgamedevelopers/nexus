// Deterministic C++ trace walk binding app/engine/models/EngineAsyncJobs.tla
// directly to nexus::app::engine::AsyncJobCoordinator (zero real time, threads, or sockets).
// The coordinator runs with 2 workers (the model's Workers): jobs past them are queued, and the
// coordinator's own queues (queued_job_ids_of each AI, queue_turn) are recorded as the model's
// `waiting` and `turn` after every step.
#include "app/engine/async_jobs.h"
#include "walk.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <map>
#include <stdexcept>
#include <string>
#include <vector>

namespace engine = nexus::app::engine;

namespace {
constexpr int kMaxJobs = 30;
constexpr std::size_t kWorkers = 2;
}  // namespace

int main(int argc, char** argv) {
    walk::Args args;
    if (!walk::parse(argc, argv, args)) return 2;

    engine::AsyncJobCoordinator coord(/*manual_executor=*/true);
    coord.set_max_workers_for_test(kWorkers);
    bool engine_open = true;
    bool drain_allowed = false;
    std::uint64_t next_gen = 0;
    std::uint64_t next_job = 0;
    std::array<bool, 3> conn_open{{false, false, false}};
    std::array<std::uint64_t, 3> conn_gen{{0, 0, 0}};
    std::array<bool, kMaxJobs + 1> ext_group_alive{};
    ext_group_alive.fill(false);

    struct DeliveredEntry {
        std::uint64_t job = 0;
        std::uint64_t conn = 0;
        std::uint64_t gen = 0;
        std::string kind;
    };
    std::vector<DeliveredEntry> delivered;
    std::map<std::uint64_t, std::string> pending_kind;

    std::vector<std::string> records;
    bool queue_fault_reached = false;
    auto emit = [&](const char* op, const std::string& ai, std::uint64_t conn,
                    std::uint64_t job, std::uint64_t gen, const std::string& kind) {
        std::string js = "<<";
        std::string ga = "<<";
        std::string wa = "<<";
        for (int j = 1; j <= kMaxJobs; ++j) {
            std::string st = "unused";
            bool alive = false;
            bool w_act = false;
            if (static_cast<std::uint64_t>(j) <= next_job) {
                const auto snap = coord.snapshot_job(static_cast<std::uint64_t>(j));
                if (!snap) {
                    std::fprintf(stderr, "walk: missing snapshot for job %d\n", j);
                    std::exit(1);
                }
                st = engine::async_job_state_name(snap->state);
                alive = snap->group_alive || ext_group_alive[static_cast<std::size_t>(j)];
                w_act = snap->worker_active;
            }
            if (j > 1) {
                js += ", ";
                ga += ", ";
                wa += ", ";
            }
            js += "\"" + st + "\"";
            ga += walk::boolean(alive);
            wa += walk::boolean(w_act);
        }
        js += ">>";
        ga += ">>";
        wa += ">>";

        const std::size_t queued_count = coord.pending_completion_count();
        std::size_t deliv_count = delivered.size();
        if (args.faulty == "double-reply" && op == std::string("deliver") && deliv_count > 0) {
            deliv_count += 1;  // Corrupted duplicate reply count for negative invariant witness.
        }

        auto seq_of = [&](const std::string& ai) {
            auto ids = coord.queued_job_ids_of(ai);
            if (args.faulty == "queue-order" && ids.size() >= 2) {
                std::reverse(ids.begin(), ids.end());  // A misrecorded queue order for the negative check.
                queue_fault_reached = true;
            }
            std::string out = "<<";
            for (std::size_t i = 0; i < ids.size(); ++i) {
                if (i > 0) out += ", ";
                out += std::to_string(ids[i]);
            }
            return out + ">>";
        };
        const std::string wt = "[emma |-> " + seq_of("emma") + ", rowan |-> " + seq_of("rowan") + "]";
        std::string tn = "<<";
        const auto turn = coord.queue_turn();
        for (std::size_t i = 0; i < turn.size(); ++i) {
            if (i > 0) tn += ", ";
            tn += "\"" + turn[i] + "\"";
        }
        tn += ">>";

        const std::string co = "<<" + walk::boolean(conn_open[1]) + ", " + walk::boolean(conn_open[2]) + ">>";
        const std::string cg = "<<" + std::to_string(conn_gen[1]) + ", " + std::to_string(conn_gen[2]) + ">>";

        records.push_back(
            std::string("[op |-> \"") + op +
            "\", ai |-> \"" + ai +
            "\", conn |-> " + std::to_string(conn) +
            ", job |-> " + std::to_string(job) +
            ", gen |-> " + std::to_string(gen) +
            ", kind |-> \"" + kind +
            "\", engineOpen |-> " + walk::boolean(engine_open) +
            ", nextGen |-> " + std::to_string(next_gen) +
            ", nextJob |-> " + std::to_string(next_job) +
            ", drainAllowed |-> " + walk::boolean(drain_allowed) +
            ", queuedCount |-> " + std::to_string(queued_count) +
            ", deliveredCount |-> " + std::to_string(deliv_count) +
            ", connOpen |-> " + co +
            ", connGen |-> " + cg +
            ", jobState |-> " + js +
            ", groupAlive |-> " + ga +
            ", workerActive |-> " + wa +
            ", waiting |-> " + wt +
            ", turn |-> " + tn + "]");
    };

    auto do_open_conn = [&](std::uint64_t c) {
        const auto tag = coord.open_connection(c);
        conn_open[static_cast<std::size_t>(c)] = true;
        conn_gen[static_cast<std::size_t>(c)] = tag.generation;
        next_gen = tag.generation;
        emit("open_conn", "emma", c, 1, tag.generation, "finish");
    };

    auto do_close_conn = [&](std::uint64_t c) {
        coord.on_connection_closed(c);
        conn_open[static_cast<std::size_t>(c)] = false;
        for (auto it = pending_kind.begin(); it != pending_kind.end();) {
            const auto snap = coord.snapshot_job(it->first);
            if (snap && snap->conn.connection_id == c) it = pending_kind.erase(it);
            else ++it;
        }
        emit("close_conn", "emma", c, 1, conn_gen[static_cast<std::size_t>(c)], "finish");
    };

    auto do_submit = [&](const std::string& ai, std::uint64_t c, const std::string& tool,
                         std::uint64_t started_ms, std::uint64_t deadline_ms,
                         bool should_throw = false) -> std::uint64_t {
        const std::uint64_t expected_id = next_job + 1;
        const engine::AsyncConnectionTag tag{c, conn_gen[static_cast<std::size_t>(c)]};
        ext_group_alive[static_cast<std::size_t>(expected_id)] = true;

        engine::AsyncJobSpec spec;
        spec.ai_name = ai;
        spec.session_id = "s-" + ai;
        spec.conn = tag;
        spec.tool_name = tool;
        spec.started_at_ms = started_ms;
        spec.deadline_ms = deadline_ms;
        spec.work = [should_throw](const std::atomic<bool>&) -> std::string {
            if (should_throw) throw std::runtime_error("boom");
            return "finish";
        };
        spec.on_cancel = [&ext_group_alive, expected_id]() {
            ext_group_alive[static_cast<std::size_t>(expected_id)] = false;
        };
        spec.on_reply = [&delivered, expected_id, tag](std::string payload) {
            delivered.push_back(DeliveredEntry{expected_id, tag.connection_id, tag.generation, payload});
        };
        spec.make_timeout_reply = []() { return std::string("timeout"); };
        spec.make_cancel_reply = []() { return std::string("cancel"); };
        spec.make_stop_reply = []() { return std::string("stop"); };
        spec.make_error_reply = [](const std::string&) { return std::string("error"); };

        std::uint64_t jid = 0;
        if (!coord.submit(std::move(spec), &jid).ok() || jid != expected_id) {
            std::fprintf(stderr, "walk: submit failed (a job past the busy workers must queue, never be refused)\n");
            std::exit(1);
        }
        // A queued job has no process group until a worker takes it.
        const auto after = coord.snapshot_job(jid);
        ext_group_alive[static_cast<std::size_t>(jid)] = after && after->state == engine::AsyncJobState::running;
        next_job = jid;
        drain_allowed = false;
        emit("submit", ai, c, jid, tag.generation, "finish");
        return jid;
    };

    // The worker a finishing job frees takes the oldest queued job: its process group starts.
    auto mark_started = [&](const std::vector<std::uint64_t>& was_queued) {
        for (const auto q : was_queued) {
            const auto snap = coord.snapshot_job(q);
            if (snap && snap->state == engine::AsyncJobState::running) {
                ext_group_alive[static_cast<std::size_t>(q)] = true;
            }
        }
    };

    auto do_worker_finish = [&](std::uint64_t j) {
        const auto was_queued = coord.queued_job_ids();
        const auto before = coord.snapshot_job(j);
        const bool was_running = before && before->state == engine::AsyncJobState::running;
        ext_group_alive[static_cast<std::size_t>(j)] = false;
        if (!coord.finish_manual_worker(j)) {
            std::fprintf(stderr, "walk: finish_manual_worker(%llu) failed\n", static_cast<unsigned long long>(j));
            std::exit(1);
        }
        if (was_running && before && coord.is_connection_active(before->conn)) {
            pending_kind[j] = "finish";
        }
        mark_started(was_queued);
        emit("worker_finish", "emma", before ? before->conn.connection_id : 1,
             j, before ? before->conn.generation : 1, "finish");
    };

    auto do_worker_fail = [&](std::uint64_t j) {
        const auto was_queued = coord.queued_job_ids();
        const auto before = coord.snapshot_job(j);
        ext_group_alive[static_cast<std::size_t>(j)] = false;
        if (!coord.finish_manual_worker(j)) {
            std::fprintf(stderr, "walk: finish_manual_worker(%llu) for fail failed\n", static_cast<unsigned long long>(j));
            std::exit(1);
        }
        if (before && coord.is_connection_active(before->conn)) {
            pending_kind[j] = "error";
        }
        mark_started(was_queued);
        emit("worker_fail", "emma", before ? before->conn.connection_id : 1,
             j, before ? before->conn.generation : 1, "error");
    };

    auto do_submit_wait = [&](const std::string& ai, std::uint64_t c, const std::string& tool,
                              std::uint64_t started_ms, std::uint64_t deadline_ms) -> std::uint64_t {
        const std::uint64_t expected_id = next_job + 1;
        const engine::AsyncConnectionTag tag{c, conn_gen[static_cast<std::size_t>(c)]};
        ext_group_alive[static_cast<std::size_t>(expected_id)] = false;

        engine::AsyncJobSpec spec;
        spec.ai_name = ai;
        spec.session_id = "s-" + ai;
        spec.conn = tag;
        spec.tool_name = tool;
        spec.started_at_ms = started_ms;
        spec.deadline_ms = deadline_ms;
        spec.on_reply = [&delivered, expected_id, tag](std::string payload) {
            delivered.push_back(DeliveredEntry{expected_id, tag.connection_id, tag.generation, payload});
        };
        spec.make_timeout_reply = []() { return std::string("timeout"); };
        spec.make_cancel_reply = []() { return std::string("cancel"); };
        spec.make_stop_reply = []() { return std::string("stop"); };

        std::uint64_t jid = 0;
        if (!coord.submit(std::move(spec), &jid).ok() || jid != expected_id) {
            std::fprintf(stderr, "walk: submit_wait failed\n");
            std::exit(1);
        }
        next_job = jid;
        drain_allowed = false;
        emit("submit_wait", ai, c, jid, tag.generation, "finish");
        return jid;
    };

    auto do_abort_silent = [&](std::uint64_t j) {
        const auto before = coord.snapshot_job(j);
        if (!coord.abort_without_reply(j)) {
            std::fprintf(stderr, "walk: abort_without_reply(%llu) failed\n", static_cast<unsigned long long>(j));
            std::exit(1);
        }
        emit("abort_silent", "emma", before ? before->conn.connection_id : 1,
             j, before ? before->conn.generation : 1, "cancel");
    };

    auto do_deadline_expire = [&](std::uint64_t j, std::uint64_t now_ms) {
        const auto before = coord.snapshot_job(j);
        (void)coord.check_deadlines(now_ms);
        if (before && coord.is_connection_active(before->conn)) {
            pending_kind[j] = "timeout";
        }
        if (coord.complete(j, "late_finish_after_timeout")) {
            std::fprintf(stderr, "walk: late worker finish accepted after timeout!\n");
            std::exit(1);
        }
        emit("deadline_expire", "emma", before ? before->conn.connection_id : 1,
             j, before ? before->conn.generation : 1, "timeout");
    };

    auto do_cancel_req = [&](std::uint64_t j) {
        const auto before = coord.snapshot_job(j);
        (void)coord.cancel_job(j);
        if (before && coord.is_connection_active(before->conn)) {
            pending_kind[j] = "cancel";
        }
        emit("cancel_req", "emma", before ? before->conn.connection_id : 1,
             j, before ? before->conn.generation : 1, "cancel");
    };

    auto do_stop_ai = [&](const std::string& ai) {
        for (std::uint64_t j = 1; j <= next_job; ++j) {
            const auto snap = coord.snapshot_job(j);
            if (snap && (snap->state == engine::AsyncJobState::running ||
                         snap->state == engine::AsyncJobState::queued) &&
                snap->ai_name == ai && coord.is_connection_active(snap->conn)) {
                pending_kind[j] = "stop";
            }
        }
        coord.on_ai_stopped(ai);
        emit("stop_ai", ai, 1, 1, 1, "stop");
    };

    auto do_resume_ai = [&](const std::string& ai) {
        coord.on_ai_resumed(ai);
        emit("resume_ai", ai, 1, 1, 1, "finish");
    };

    auto do_deliver = [&]() {
        if (pending_kind.empty() || pending_kind.size() != 1) {
            std::fprintf(stderr, "walk: expected single queued completion before deliver\n");
            std::exit(1);
        }
        const auto j = pending_kind.begin()->first;
        const auto kind = pending_kind.begin()->second;
        const auto snap = coord.snapshot_job(j);
        pending_kind.clear();
        const std::size_t n = coord.drain_completions();
        if (n != 1) {
            std::fprintf(stderr, "walk: expected 1 drained completion, got %zu\n", n);
            std::exit(1);
        }
        emit("deliver", snap->ai_name, snap->conn.connection_id, j, snap->conn.generation, kind);
    };

    auto do_drain_check = [&](std::uint64_t now_ms, bool expect_allowed) {
        const std::string refusal = coord.format_drain_refusal(now_ms);
        drain_allowed = refusal.empty();
        if (drain_allowed != expect_allowed) {
            std::fprintf(stderr, "walk: unexpected drain_allowed=%d (refusal='%s')\n",
                         drain_allowed ? 1 : 0, refusal.c_str());
            std::exit(1);
        }
        emit("drain_check", "emma", 1, 1, 1, "finish");
    };

    auto do_engine_close = [&]() {
        coord.shutdown();
        engine_open = false;
        conn_open[1] = false;
        conn_open[2] = false;
        pending_kind.clear();
        emit("engine_close", "emma", 1, 1, 1, "finish");
    };

    emit("init", "emma", 1, 1, 1, "finish");

    // 1. Open conn 1 (gen 1), submit j1, refuse drain while running, refuse drain while completion queued, deliver, allow drain.
    do_open_conn(1);
    if (args.faulty == "disabled-step") {
        // Plant an impossible step (submit on unopened connection 2) so TLC without -deadlock catches Deadlock reached!
        emit("submit", "emma", 2, 1, 1, "finish");
    }
    const auto j1 = do_submit("emma", 1, "nexus_fleet", 1000, 90000);
    if (coord.format_drain_refusal(43000) != "async jobs in flight: emma nexus_fleet 42s") {
        std::fprintf(stderr, "walk: unexpected drain refusal: %s\n", coord.format_drain_refusal(43000).c_str());
        return 1;
    }
    do_drain_check(43000, /*expect_allowed=*/false);
    do_worker_finish(j1);
    // Worker finished, but completion is still queued -> drain MUST still refuse!
    if (coord.format_drain_refusal(44000) != "async completions pending flush: 1") {
        std::fprintf(stderr, "walk: expected pending completion refusal, got '%s'\n",
                     coord.format_drain_refusal(44000).c_str());
        return 1;
    }
    do_drain_check(44000, /*expect_allowed=*/false);
    do_deliver();
    do_drain_check(44000, /*expect_allowed=*/true);

    // 2. Deadline expire while worker is still active -> drain refuses with "(stopping)" until worker finishes unwinding!
    const auto j2 = do_submit("emma", 1, "project_shell", 50000, 60000);
    do_deadline_expire(j2, 60000);
    do_deliver();
    if (coord.format_drain_refusal(60000) != "async jobs in flight: emma project_shell 10s (stopping)") {
        std::fprintf(stderr, "walk: expected (stopping) refusal, got '%s'\n",
                     coord.format_drain_refusal(60000).c_str());
        return 1;
    }
    do_drain_check(60000, /*expect_allowed=*/false);
    do_worker_finish(j2);  // Worker finishes unwinding after timeout -> 0 extra replies, workerActive=false!
    do_drain_check(61000, /*expect_allowed=*/true);

    // 3. Worker finishes j3 right before conn 1 closes & reopens at gen 2 -> gen-1 reply dropped!
    const auto j3 = do_submit("emma", 1, "nexus_ssh", 70000, 120000);
    do_worker_finish(j3);
    do_close_conn(1);
    if (coord.drain_completions() != 0) {
        std::fprintf(stderr, "walk: stale completion was not purged on close!\n");
        return 1;
    }
    do_open_conn(1);
    const auto j4 = do_submit("rowan", 1, "nexus_sprint", 71000, 120000);

    // 4. Open conn 2 (gen 3), submit emma j5, stop("emma") kills emma's job while rowan's j4 stays alive.
    do_open_conn(2);
    const auto j5 = do_submit("emma", 2, "project_shell", 72000, 120000);
    do_stop_ai("emma");
    do_deliver();
    do_worker_finish(j5);
    do_resume_ai("emma");

    // 5. Worker exception on j6 -> state "failed", reply kind "error" (never "cancel").
    const auto j6 = do_submit("emma", 2, "nexus_github", 75000, 120000, /*should_throw=*/true);
    do_worker_fail(j6);
    do_deliver();

    // 6. Post-submit silent abort on workerless event wait j7 -> state "cancelled", 0 completions queued
    //    (and verify abort_without_reply refuses worker-backed job j4!).
    if (coord.abort_without_reply(j4)) {
        std::fprintf(stderr, "walk: abort_without_reply unexpectedly accepted worker-backed job!\n");
        return 1;
    }
    const auto j7 = do_submit_wait("emma", 2, "nexus_child_batch", 76000, 120000);
    do_abort_silent(j7);

    // 7. Finish and deliver rowan's j4 on reused conn 1 (gen 2).
    do_worker_finish(j4);
    do_deliver();

    // 8. Explicit cancel_job ("cancel_req") on j8 -> delivers "cancel" reply, workerActive stays TRUE until worker_finish.
    const auto j8 = do_submit("emma", 2, "nexus_ssh", 77000, 120000);
    do_cancel_req(j8);
    if (coord.cancel_job(j8)) {
        std::fprintf(stderr, "walk: duplicate cancel_job unexpectedly succeeded!\n");
        return 1;
    }
    do_deliver();
    do_worker_finish(j8);

    // 9. Explicit on_connection_closed ("close_conn") while j9 is actively running -> jobState becomes "conn_closed",
    //    groupAlive becomes FALSE, workerActive stays TRUE ("(stopping)" blocks drain), 0 replies queued, then reopen.
    const auto j9 = do_submit("rowan", 2, "project_shell", 78000, 120000);
    do_close_conn(2);
    if (coord.drain_completions() != 0) {
        std::fprintf(stderr, "walk: closed connection unexpectedly queued a reply!\n");
        return 1;
    }
    if (coord.format_drain_refusal(79000) != "async jobs in flight: rowan project_shell 1s (stopping)") {
        std::fprintf(stderr, "walk: expected conn_closed (stopping) drain refusal, got '%s'\n",
                     coord.format_drain_refusal(79000).c_str());
        return 1;
    }
    do_drain_check(79000, /*expect_allowed=*/false);
    do_worker_finish(j9);
    do_drain_check(79000, /*expect_allowed=*/true);
    do_open_conn(2);

    auto expect = [](bool ok, const char* what) {
        if (!ok) {
            std::fprintf(stderr, "walk: %s\n", what);
            std::exit(1);
        }
    };
    auto state_of = [&](std::uint64_t j) {
        const auto snap = coord.snapshot_job(j);
        return snap ? snap->state : engine::AsyncJobState::finished;
    };

    // 10. Both workers busy: the next three jobs are queued in submission order, never refused.
    const auto ja = do_submit("emma", 1, "project_shell", 100000, 900000);
    const auto jb = do_submit("rowan", 2, "project_shell", 100000, 900000);
    const auto jc = do_submit("emma", 1, "nexus_fleet", 100000, 110000);  // 10 s, counted from its start
    const auto jd = do_submit("emma", 1, "nexus_ssh", 100000, 0);
    const auto je = do_submit("rowan", 2, "nexus_ssh", 100000, 0);
    expect(coord.queued_job_ids_of("emma") == std::vector<std::uint64_t>{jc, jd} &&
               coord.queued_job_ids_of("rowan") == std::vector<std::uint64_t>{je},
           "queues are not emma jc, jd and rowan je");
    expect(!coord.finish_manual_worker(jc), "a queued job had a worker to finish");
    // A queued job's deadline does not run while it waits.
    expect(coord.check_deadlines(500000) == 0 && state_of(jc) == engine::AsyncJobState::queued,
           "a queued job timed out while it waited");
    // Cancel while queued: one cancel reply, and it leaves the queue.
    do_cancel_req(jd);
    do_deliver();
    // ja's worker frees: the oldest queued job (jc) starts in the same step.
    do_worker_finish(ja);
    expect(state_of(jc) == engine::AsyncJobState::running, "the oldest queued job did not start");
    do_deliver();
    // jc's deadline counts from its start, stamped by the first check after it (600 s): 10 s later.
    expect(coord.check_deadlines(600000) == 0, "a job started from the queue timed out at its start");
    expect(coord.snapshot_job(jc)->deadline_ms == 610000, "deadline not counted from the start");
    expect(coord.check_deadlines(609999) == 0, "deadline expired early");
    do_deadline_expire(jc, 610000);
    do_deliver();
    // AI stopped with a job queued: one stop reply, and it leaves the queue.
    const auto jf = do_submit("emma", 1, "project_shell", 700000, 0);
    expect(state_of(jf) == engine::AsyncJobState::queued, "jf should wait: jb runs and jc unwinds");
    do_stop_ai("emma");
    do_deliver();
    do_resume_ai("emma");
    // Connection 2 closes with rowan's jb running and je queued: both end, no reply, je leaves the queue.
    do_close_conn(2);
    expect(coord.drain_completions() == 0, "a closed connection's queued job queued a reply");
    expect(coord.queued_job_count() == 0, "a queued job of a closed connection stayed queued");
    do_worker_finish(jc);  // unwinds after its timeout
    do_worker_finish(jb);  // unwinds after its connection closed
    do_open_conn(2);

    // 11. Order: two run, two wait; whichever worker frees first takes the oldest waiting job.
    const auto jg = do_submit("emma", 1, "nexus_health", 800000, 0);
    const auto jh = do_submit("rowan", 1, "nexus_health", 800000, 0);
    const auto ji = do_submit("emma", 2, "nexus_health", 800000, 0);
    const auto jj = do_submit("rowan", 2, "nexus_health", 800000, 0);
    do_worker_finish(jh);
    expect(state_of(ji) == engine::AsyncJobState::running && state_of(jj) == engine::AsyncJobState::queued,
           "the second worker to free did not take the oldest");
    do_deliver();
    do_worker_finish(jg);
    do_deliver();
    do_worker_finish(jj);
    do_deliver();
    do_worker_finish(ji);
    do_deliver();
    do_drain_check(900000, /*expect_allowed=*/true);

    // 12. Round-robin across AIs: emma fills both workers and queues three more; rowan queues one after
    //     them. The first worker to free takes emma's oldest, the next takes rowan's, not emma's second.
    const auto k1 = do_submit("emma", 1, "project_shell", 900000, 0);
    const auto k2 = do_submit("emma", 1, "project_shell", 900000, 0);
    const auto k3 = do_submit("emma", 1, "project_shell", 900000, 0);
    const auto k4 = do_submit("emma", 1, "project_shell", 900000, 0);
    const auto k5 = do_submit("emma", 1, "project_shell", 900000, 0);
    const auto r1 = do_submit("rowan", 1, "project_shell", 900000, 0);
    expect(coord.queue_turn() == std::vector<std::string>{"emma", "rowan"}, "turn is not emma, rowan");
    do_worker_finish(k1);  // k3 starts
    do_deliver();
    do_worker_finish(k2);  // r1 starts, ahead of k4 and k5
    expect(state_of(r1) == engine::AsyncJobState::running && state_of(k4) == engine::AsyncJobState::queued,
           "round-robin: rowan's job did not start before emma's second queued one");
    do_deliver();
    do_worker_finish(k3);  // k4 starts
    do_deliver();
    do_worker_finish(r1);  // k5 starts
    do_deliver();
    do_worker_finish(k4);
    do_deliver();
    do_worker_finish(k5);
    do_deliver();
    do_drain_check(910000, /*expect_allowed=*/true);

    // Additional seeded steps up to args.steps - 2 if requested.
    walk::Random rnd(args.seed);
    while (static_cast<int>(records.size()) - 1 < args.steps - 2 && next_job + 1 < static_cast<std::uint64_t>(kMaxJobs)) {
        const std::uint64_t c = rnd.below(2) == 0 ? 1 : 2;
        const std::string ai = rnd.below(2) == 0 ? "emma" : "rowan";
        const auto jx = do_submit(ai, c, "nexus_health", 80000, 120000);
        if (rnd.below(2) == 0) {
            do_worker_finish(jx);
            do_deliver();
        } else {
            do_cancel_req(jx);
            do_deliver();
            do_worker_finish(jx);
        }
    }

    // Final steps: submit an in-flight job and close the engine cleanly.
    if (next_job < static_cast<std::uint64_t>(kMaxJobs)) {
        (void)do_submit("rowan", 1, "project_shell", 90000, 180000);
    }
    do_engine_close();

    bool saw_cancel_req = false;
    bool saw_conn_closed = false;
    bool saw_queued = false;
    for (const auto& rec_line : records) {
        if (rec_line.find("op |-> \"cancel_req\"") != std::string::npos) saw_cancel_req = true;
        if (rec_line.find("\"conn_closed\"") != std::string::npos) saw_conn_closed = true;
        if (rec_line.find("\"queued\"") != std::string::npos) saw_queued = true;
    }
    if (!saw_cancel_req || !saw_conn_closed || !saw_queued) {
        std::fprintf(stderr, "walk: missing cancel_req (%d), conn_closed (%d) or queued (%d) in emitted trace!\n",
                     saw_cancel_req ? 1 : 0, saw_conn_closed ? 1 : 0, saw_queued ? 1 : 0);
        return 1;
    }

    if (args.faulty == "queue-order" && !queue_fault_reached) {
        std::fprintf(stderr, "walk: the queue-order fault was never reached (no two jobs queued at once)\n");
        return 1;
    }

    return walk::write(args.out, "EngineAsyncJobsTraceData", records, "") ? 0 : 1;
}
