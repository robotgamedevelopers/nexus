// Deterministic C++ trace walk binding app/engine/models/WalledRunner.tla directly to
// nexus::app::engine::WalledProcessRunner + AsyncJobCoordinator (zero real OS processes,
// zero real clocks, zero threads, zero sleeps).
#include "app/engine/walled_runner.h"
#include "walk.h"

#include <array>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <optional>
#include <string>
#include <vector>

#if !defined(_WIN32)
#include <sys/stat.h>
#endif

namespace fs = std::filesystem;
namespace engine = nexus::app::engine;
namespace cp = nexus::core::platform;

namespace {

constexpr int kMaxRuns = 8;

struct ModelRun {
    int conn = 0;
    std::string phase = "unused";
    bool cancel_registered = false;
    bool cancel_pending = false;
    bool group_alive = false;
    bool leader_exited = false;
    bool leader_reaped = false;
    bool pipes_open = false;
    int drain_steps = 0;
    int chunks_emitted = 0;
    int stream_queued = 0;
    bool retired = false;
    bool reply_decided = false;
    bool reply_queued = false;
    int replies_delivered = 0;
    // BrokerOwned (row 1.12): read from the runner's real objects, never set by hand.
    bool broker = false;
    bool seat_roots = false;
    std::string scratch_path;
};

class WalkWallBuilder final : public engine::SeatWallBuilder {
public:
    mutable int seat_calls = 0;
    mutable int broker_calls = 0;
    mutable engine::BrokerWallRequest last_broker;

    cp::Status wrap_broker_argv(const engine::BrokerWallRequest& req,
                                std::vector<std::string>& argv,
                                std::vector<std::string>&,
                                std::vector<int>&) const override {
        ++broker_calls;
        last_broker = req;
        std::vector<std::string> wrapped = {"/usr/bin/fake-broker-wall", "--"};
        for (const std::string& a : argv) wrapped.push_back(a);
        argv = std::move(wrapped);
        return cp::Status{};
    }

    cp::Status wrap_seat_argv(const engine::SeatWallRequest& req,
                              std::vector<std::string>& argv,
                              std::vector<std::string>& environment,
                              std::vector<int>&) const override {
        ++seat_calls;
        std::vector<std::string> wrapped = {"/usr/bin/fake-wall", "--seat", req.seat_name, "--"};
        for (const std::string& a : argv) wrapped.push_back(a);
        argv = std::move(wrapped);
        environment.push_back("TMPDIR=/fake/tmp/" + req.seat_name);
        return cp::Status{};
    }
};

class ScriptedWalkBackend final : public engine::WalledProcessBackend {
public:
    std::function<cp::Status(const engine::WalledBackendCallbacks&, engine::WalledBackendOutcome&)> next_driver;

    cp::Status execute(const engine::WalledPreparedSpawn&,
                       const std::vector<std::pair<std::string, nexus::app::vault::SecretBytes>>&,
                       std::uint64_t,
                       const std::atomic<bool>&,
                       const engine::WalledBackendCallbacks& callbacks,
                       engine::WalledBackendOutcome& out) override {
        if (!next_driver) {
            std::fprintf(stderr, "walled_runner_walk: missing next_driver\n");
            std::abort();
        }
        auto fn = std::move(next_driver);
        next_driver = {};
        return fn(callbacks, out);
    }
};

void fail_walk(const char* msg) {
    std::fprintf(stderr, "walled_runner_walk FAIL: %s\n", msg);
    std::exit(1);
}

}  // namespace

int main(int argc, char** argv) {
    walk::Args args;
    if (!walk::parse(argc, argv, args)) return 2;
    if (!args.faulty.empty() && args.faulty != "double-reply" && args.faulty != "disabled-step") {
        std::fprintf(stderr, "walled_runner_walk: unknown fault '%s'\n", args.faulty.c_str());
        return 1;
    }
    bool fault_reached = false;

    const fs::path base = fs::temp_directory_path() /
                          ("nx_wrun_walk_" + std::to_string(cp::current_process_id()));
    std::error_code ec;
    fs::remove_all(base, ec);
    const fs::path state_dir = base / "state";
    const fs::path work_emma = state_dir / "work" / "emma";
    const fs::path bin_dir = base / "bin";
    const fs::path broker_root = base / "broker";
    const fs::path broker_gh = broker_root / "gh";
    fs::create_directories(work_emma, ec);
    fs::create_directories(bin_dir, ec);
    fs::create_directories(broker_gh, ec);
#if !defined(_WIN32)
    (void)::chmod(base.c_str(), 0700);
    (void)::chmod(bin_dir.c_str(), 0755);
    (void)::chmod(broker_root.c_str(), 0700);
    (void)::chmod(broker_gh.c_str(), 0700);
#endif
    {
        std::ofstream ofs(bin_dir / "nova-cairn", std::ios::binary | std::ios::trunc);
        ofs << "#!/bin/sh\nexit 0\n";
    }
#if !defined(_WIN32)
    (void)::chmod((bin_dir / "nova-cairn").c_str(), 0755);
#endif
    struct Cleanup {
        fs::path p;
        ~Cleanup() {
            std::error_code e;
            fs::remove_all(p, e);
        }
    } cleanup{base};

    engine::AsyncJobCoordinator coord(/*manual_executor=*/true);
    WalkWallBuilder wall_builder;
    auto backend = std::make_shared<ScriptedWalkBackend>();
    std::uint64_t now_ms = 10000;

    engine::WalledRunnerConfig cfg;
    cfg.state_dir = state_dir.string();
    cfg.pinned_helper_dir = bin_dir.string();
    cfg.wall_builder = &wall_builder;
    cfg.backend = backend;
    cfg.clock_ms = [&]() { return now_ms; };
    cfg.broker_root = broker_root.string();
    cfg.seat_lookup = [&](std::string_view caller, engine::AsyncConnectionTag tag)
        -> std::optional<engine::WalledSeatConfig> {
        if (caller != "emma") return std::nullopt;
        engine::WalledSeatConfig sc;
        sc.seat_name = "emma";
        sc.session_id = "sess-" + std::to_string(tag.connection_id);
        sc.is_admin = false;
        sc.rw_roots = {work_emma.string()};
        return sc;
    };
    engine::WalledProcessRunner runner(coord, cfg);

    std::array<bool, 3> conn_open{{false, false, false}};
    std::array<engine::AsyncConnectionTag, 3> conn_tags{};
    int next_run = 0;
    std::array<ModelRun, kMaxRuns + 1> runs{};

    std::vector<std::string> records;
    auto scratch_state = [](const ModelRun& m) -> std::string {
        if (!m.broker || m.scratch_path.empty()) return "\"none\"";
        std::error_code sec;
        return fs::exists(fs::path(m.scratch_path), sec) ? "\"made\"" : "\"removed\"";
    };
    auto emit = [&](const char* op, int conn, int run, bool eof = false) {
        auto vec_str = [&](auto getter) {
            std::string s = "<<";
            for (int r = 1; r <= kMaxRuns; ++r) {
                if (r > 1) s += ", ";
                s += getter(runs[static_cast<std::size_t>(r)]);
            }
            s += ">>";
            return s;
        };

        int corrupt_run = 0;
        if (args.faulty == "double-reply" && std::string(op) == "deliver_completion" && run >= 1) {
            corrupt_run = run;
            fault_reached = true;
        }

        std::string rec = "[";
        rec += "op |-> \"" + std::string(op) + "\"";
        rec += ", conn |-> " + std::to_string(conn);
        rec += ", run |-> " + std::to_string(run);
        rec += ", eof |-> " + std::string(walk::boolean(eof));
        rec += ", broker |-> " +
               std::string(walk::boolean(run >= 1 && runs[static_cast<std::size_t>(run)].broker));
        rec += ", connOpen |-> <<" + std::string(walk::boolean(conn_open[1])) + ", " +
               std::string(walk::boolean(conn_open[2])) + ">>";
        rec += ", nextRun |-> " + std::to_string(next_run);
        rec += ", phase |-> " + vec_str([](const ModelRun& m) { return "\"" + m.phase + "\""; });
        rec += ", groupAlive |-> " + vec_str([](const ModelRun& m) { return std::string(walk::boolean(m.group_alive)); });
        rec += ", leaderExited |-> " + vec_str([](const ModelRun& m) { return std::string(walk::boolean(m.leader_exited)); });
        rec += ", leaderReaped |-> " + vec_str([](const ModelRun& m) { return std::string(walk::boolean(m.leader_reaped)); });
        rec += ", pipesOpen |-> " + vec_str([](const ModelRun& m) { return std::string(walk::boolean(m.pipes_open)); });
        rec += ", drainSteps |-> " + vec_str([](const ModelRun& m) { return std::to_string(m.drain_steps); });
        rec += ", streamQueued |-> " + vec_str([](const ModelRun& m) { return std::to_string(m.stream_queued); });
        rec += ", retired |-> " + vec_str([](const ModelRun& m) { return std::string(walk::boolean(m.retired)); });
        rec += ", repliesDelivered |-> " + vec_str([&](const ModelRun& m) {
            int val = m.replies_delivered;
            if (corrupt_run > 0 && &m == &runs[static_cast<std::size_t>(corrupt_run)]) val = 2;
            return std::to_string(val);
        });
        rec += ", brokerRun |-> " + vec_str([](const ModelRun& m) { return std::string(walk::boolean(m.broker)); });
        rec += ", scratch |-> " + vec_str(scratch_state);
        rec += ", seatRootsGranted |-> " +
               vec_str([](const ModelRun& m) { return std::string(walk::boolean(m.seat_roots)); });
        rec += "]";
        records.push_back(std::move(rec));
    };

    // Initial state (cursor = 1)
    emit("init", 0, 0);

    auto do_open_conn = [&](int c) {
        conn_tags[static_cast<std::size_t>(c)] = coord.open_connection(static_cast<std::uint64_t>(c));
        conn_open[static_cast<std::size_t>(c)] = true;
        emit("open_conn", c, 0);
    };

    auto do_close_conn = [&](int c) {
        coord.on_connection_closed(static_cast<std::uint64_t>(c));
        conn_open[static_cast<std::size_t>(c)] = false;
        for (int r = 1; r <= next_run; ++r) {
            ModelRun& mr = runs[static_cast<std::size_t>(r)];
            if (mr.conn == c) {
                if (mr.phase != "unused" && mr.phase != "done") {
                    mr.cancel_pending = true;
                    mr.reply_decided = true;
                }
                if (mr.phase != "unused") mr.retired = true;
                mr.stream_queued = 0;
                if (mr.cancel_registered && mr.group_alive) {
                    mr.group_alive = false;
                    mr.leader_exited = true;
                }
                mr.reply_queued = false;
            }
        }
        emit("close_conn", c, 0);
    };

    struct RunTracker {
        int stream_callbacks = 0;
        int complete_callbacks = 0;
        std::optional<engine::WalledRunResult> result;
    };
    std::array<RunTracker, kMaxRuns + 1> trackers{};
    std::array<std::uint64_t, kMaxRuns + 1> job_ids{};

    auto submit_run = [&](int c, std::uint64_t timeout_ms, bool broker = false) -> int {
        const int r = ++next_run;
        ModelRun& mr = runs[static_cast<std::size_t>(r)];
        mr.conn = c;
        mr.phase = "submitted";
        mr.broker = broker;
        const int seat_calls_before = wall_builder.seat_calls;
        const int broker_calls_before = wall_builder.broker_calls;

        engine::WalledRunRequest req;
        req.caller_ai = "emma";
        req.conn = conn_tags[static_cast<std::size_t>(c)];
        req.tool_name = broker ? "nexus_github" : "project_shell";
        req.mode = broker ? engine::WalledRunMode::BrokerOwned : engine::WalledRunMode::SeatWorkspace;
        req.argv = {"/bin/echo", "walk"};
        if (broker) req.broker_grant.read_dirs = {broker_gh.string()};
        req.timeout_ms = timeout_ms;
        req.on_output = [&, r](engine::WalledStreamKind, std::string_view) {
            if (runs[static_cast<std::size_t>(r)].retired) {
                fail_walk("on_output fired after run was retired!");
            }
            ++trackers[static_cast<std::size_t>(r)].stream_callbacks;
        };

        std::uint64_t jid = 0;
        if (!runner.submit(
                std::move(req),
                [&, r](engine::WalledRunResult res) {
                    ++trackers[static_cast<std::size_t>(r)].complete_callbacks;
                    trackers[static_cast<std::size_t>(r)].result = std::move(res);
                },
                &jid).ok()) {
            fail_walk("runner.submit failed");
        }
        job_ids[static_cast<std::size_t>(r)] = jid;
        // What the plan granted, from the wall builder the runner called: a seat run's roots come through
        // wrap_seat_argv; a broker run must call wrap_broker_argv alone, with no seat root among its reads.
        mr.seat_roots = wall_builder.seat_calls > seat_calls_before;
        if (broker) {
            if (wall_builder.broker_calls != broker_calls_before + 1) fail_walk("broker run did not build a broker wall");
            // The plan made at the submit is given up at once; the start makes the run's own (the drivers below).
            std::error_code sec;
            if (fs::exists(fs::path(wall_builder.last_broker.scratch_dir), sec)) fail_walk("a run that waits holds a scratch directory");
            for (const std::string& rd : wall_builder.last_broker.read_dirs) {
                if (rd.find(work_emma.filename().string()) != std::string::npos) mr.seat_roots = true;
            }
        }
        emit("submit", c, r);
        return r;
    };

    // -------------------------------------------------------------------------
    // Run 1 (conn 1): Normal daemon-holding-pipe run (Behaviors 2, 3, 4, 5):
    //   leader exits while group stays alive -> sweep group BEFORE reap -> bounded drain -> 1 reply!
    // -------------------------------------------------------------------------
    do_open_conn(1);
    const int r1 = submit_run(1, 30000);
    if (args.faulty == "disabled-step") {
        fault_reached = true;
        // Impossible disabled transition: sweep_group before spawn/leader_exit -> TraceNext deadlocks without -deadlock!
        emit("sweep_group", 1, r1);
        while (static_cast<int>(records.size()) < args.steps + 1) {
            emit("sweep_group", 1, r1);
        }
        if (!args.faulty.empty() && !fault_reached) {
        std::fprintf(stderr, "walled_runner_walk: fault '%s' was never reached\n", args.faulty.c_str());
        return 1;
    }
    return walk::write(args.out, "WalledRunnerTraceData", records, "") ? 0 : 1;
    }

    backend->next_driver = [&](const engine::WalledBackendCallbacks& cb,
                               engine::WalledBackendOutcome& out) -> cp::Status {
        ModelRun& mr = runs[static_cast<std::size_t>(r1)];
        if (cb.on_spawned) cb.on_spawned();
        mr.phase = "spawned";
        mr.group_alive = true;
        mr.pipes_open = true;
        emit("spawn", 1, r1);

        if (!cb.register_live_cancel([&]() {
                mr.group_alive = false;
                mr.leader_exited = true;
            })) {
            fail_walk("r1 expected register_live_cancel == true");
        }
        mr.cancel_registered = true;
        mr.phase = "registered";
        emit("register_cancel", 1, r1);

        // Emit streaming chunk and drain on loop thread while active.
        cb.on_raw_chunk(engine::WalledStreamKind::Stdout, "chunk-r1\n");
        mr.chunks_emitted += 1;
        mr.stream_queued += 1;
        emit("emit_chunk", 1, r1);

        if (runner.drain_stream_chunks() != 1 || trackers[r1].stream_callbacks != 1) {
            fail_walk("r1 expected 1 streamed chunk");
        }
        mr.stream_queued = 0;
        emit("drain_stream", 1, r1);

        // Behavior 2: leader exits while daemon group stays alive!
        mr.leader_exited = true;
        emit("leader_exit", 1, r1);

        // Behavior 3: sweep group strictly BEFORE reaping leader!
        mr.group_alive = false;
        emit("sweep_group", 1, r1);

        if (cb.clear_live_cancel) cb.clear_live_cancel();
        mr.cancel_registered = false;
        mr.leader_reaped = true;
        mr.phase = "draining";
        mr.drain_steps = 0;
        emit("reap_leader", 1, r1);

        // Behavior 4: 2 bounded final drain steps ending in EOF.
        mr.drain_steps = 1;
        emit("final_drain", 1, r1, /*eof=*/false);
        mr.drain_steps = 2;
        mr.pipes_open = false;
        emit("final_drain", 1, r1, /*eof=*/true);

        out.launched = true;
        out.exit_code = 0;
        return cp::Status{};
    };
    if (!coord.run_next_manual_work()) fail_walk("r1 manual work did not run");
    {
        ModelRun& mr = runs[static_cast<std::size_t>(r1)];
        mr.phase = "completing";
        mr.reply_decided = true;
        mr.reply_queued = true;
        emit("finish_worker", 1, r1);

        if (coord.drain_completions() != 1 || trackers[r1].complete_callbacks != 1 ||
            !trackers[r1].result.has_value() || !trackers[r1].result->ok) {
            fail_walk("r1 expected 1 ok completion");
        }
        mr.reply_queued = false;
        mr.retired = true;
        mr.replies_delivered = 1;
        mr.phase = "done";
        emit("deliver_completion", 1, r1);
    }

    // -------------------------------------------------------------------------
    // Run 2 (conn 1): Cancel in the spawn-to-register window (Behavior 1)!
    // -------------------------------------------------------------------------
    const int r2 = submit_run(1, 30000);
    backend->next_driver = [&](const engine::WalledBackendCallbacks& cb,
                               engine::WalledBackendOutcome& out) -> cp::Status {
        ModelRun& mr = runs[static_cast<std::size_t>(r2)];
        if (cb.on_spawned) cb.on_spawned();
        mr.phase = "spawned";
        mr.group_alive = true;
        mr.pipes_open = true;
        emit("spawn", 1, r2);

        // Cancel arrives BEFORE register_live_cancel runs!
        if (!coord.cancel_job(job_ids[r2])) fail_walk("r2 cancel_job failed");
        mr.cancel_pending = true;
        mr.retired = true;
        mr.stream_queued = 0;
        mr.reply_decided = true;
        mr.reply_queued = true;
        emit("cancel_or_timeout", 1, r2);

        // Real LiveCancelSlot MUST return false here, immediately sweeping the group!
        if (cb.register_live_cancel([]() {})) {
            fail_walk("r2 register_live_cancel unexpectedly returned true after cancel!");
        }
        mr.cancel_registered = false;
        mr.group_alive = false;
        mr.leader_exited = true;
        mr.leader_reaped = true;
        mr.phase = "draining";
        mr.drain_steps = 0;
        emit("register_cancel", 1, r2);

        mr.drain_steps = 1;
        mr.pipes_open = false;
        emit("final_drain", 1, r2, /*eof=*/true);

        out.launched = true;
        out.cancelled = true;
        out.signaled = true;
        out.exit_code = 9;
        return cp::Status{};
    };
    if (!coord.run_next_manual_work()) fail_walk("r2 manual work did not run");
    {
        ModelRun& mr = runs[static_cast<std::size_t>(r2)];
        mr.phase = "completing";
        emit("finish_worker", 1, r2);

        if (coord.drain_completions() != 1 || trackers[r2].complete_callbacks != 1 ||
            !trackers[r2].result->cancelled) {
            fail_walk("r2 expected 1 cancelled completion");
        }
        mr.reply_queued = false;
        mr.replies_delivered = 1;
        mr.phase = "done";
        emit("deliver_completion", 1, r2);
    }

    // -------------------------------------------------------------------------
    // Run 3 (conn 1): Deadline timeout in the spawn-to-register window + retired stream purge (Behaviors 1 & 5)!
    // -------------------------------------------------------------------------
    const int r3 = submit_run(1, 1000);
    backend->next_driver = [&](const engine::WalledBackendCallbacks& cb,
                               engine::WalledBackendOutcome& out) -> cp::Status {
        ModelRun& mr = runs[static_cast<std::size_t>(r3)];
        if (cb.on_spawned) cb.on_spawned();
        mr.phase = "spawned";
        mr.group_alive = true;
        mr.pipes_open = true;
        emit("spawn", 1, r3);

        // Worker queues a chunk right before timeout fires in the spawn-to-register window.
        cb.on_raw_chunk(engine::WalledStreamKind::Stdout, "dropped-on-timeout\n");
        mr.chunks_emitted += 1;
        mr.stream_queued += 1;
        emit("emit_chunk", 1, r3);

        now_ms += 1500;
        if (coord.check_deadlines(now_ms) != 1) fail_walk("r3 deadline did not fire");
        // StreamHub retired & purged run_seq in spec.on_cancel!
        if (runner.drain_stream_chunks() != 0 || trackers[r3].stream_callbacks != 0) {
            fail_walk("r3 leaked stream chunk after timeout retirement!");
        }
        mr.cancel_pending = true;
        mr.retired = true;
        mr.stream_queued = 0;
        mr.reply_decided = true;
        mr.reply_queued = true;
        emit("cancel_or_timeout", 1, r3);

        // Timeout reply can even deliver before worker finishes unwinding; then worker reclaims cleanly.
        if (coord.drain_completions() != 1 || trackers[r3].complete_callbacks != 1 ||
            !trackers[r3].result->timed_out) {
            fail_walk("r3 expected 1 timeout completion");
        }
        mr.reply_queued = false;
        mr.replies_delivered = 1;
        emit("deliver_completion", 1, r3);

        if (cb.register_live_cancel([]() {})) {
            fail_walk("r3 register_live_cancel returned true after deadline!");
        }
        mr.group_alive = false;
        mr.leader_exited = true;
        mr.leader_reaped = true;
        mr.phase = "draining";
        mr.drain_steps = 0;
        emit("register_cancel", 1, r3);

        mr.drain_steps = 1;
        mr.pipes_open = false;
        emit("final_drain", 1, r3, /*eof=*/true);

        out.launched = true;
        out.timed_out = true;
        return cp::Status{};
    };
    if (!coord.run_next_manual_work()) fail_walk("r3 manual work did not run");
    {
        ModelRun& mr = runs[static_cast<std::size_t>(r3)];
        mr.phase = "completing";
        emit("finish_worker", 1, r3);
        if (coord.drain_completions() != 0 || trackers[r3].complete_callbacks != 1) {
            fail_walk("r3 delivered duplicate completion!");
        }
        mr.phase = "done";
        emit("reclaim_worker", 1, r3);
    }

    // -------------------------------------------------------------------------
    // Run 4 (conn 2): Mid-run cancel_job after register_cancel + late chunk dropped (Behavior 5)!
    // -------------------------------------------------------------------------
    do_open_conn(2);
    const int r4 = submit_run(2, 30000);
    backend->next_driver = [&](const engine::WalledBackendCallbacks& cb,
                               engine::WalledBackendOutcome& out) -> cp::Status {
        ModelRun& mr = runs[static_cast<std::size_t>(r4)];
        if (cb.on_spawned) cb.on_spawned();
        mr.phase = "spawned";
        mr.group_alive = true;
        mr.pipes_open = true;
        emit("spawn", 2, r4);

        bool hook_killed = false;
        if (!cb.register_live_cancel([&]() {
                hook_killed = true;
                mr.group_alive = false;
                mr.leader_exited = true;
            })) {
            fail_walk("r4 register_live_cancel failed");
        }
        mr.cancel_registered = true;
        mr.phase = "registered";
        emit("register_cancel", 2, r4);

        cb.on_raw_chunk(engine::WalledStreamKind::Stdout, "queued-before-cancel\n");
        mr.chunks_emitted += 1;
        mr.stream_queued += 1;
        emit("emit_chunk", 2, r4);

        if (!coord.cancel_job(job_ids[r4]) || !hook_killed) {
            fail_walk("r4 cancel_job did not fire registered live kill hook!");
        }
        mr.cancel_pending = true;
        mr.retired = true;
        mr.stream_queued = 0;
        mr.reply_decided = true;
        mr.reply_queued = true;
        emit("cancel_or_timeout", 2, r4);

        // Late chunk emitted after cancel is dropped on enqueue by StreamHub!
        cb.on_raw_chunk(engine::WalledStreamKind::Stdout, "late-after-cancel\n");
        mr.chunks_emitted += 1;
        emit("emit_chunk", 2, r4);
        if (runner.drain_stream_chunks() != 0 || trackers[r4].stream_callbacks != 0) {
            fail_walk("r4 delivered stream chunk after cancel!");
        }

        if (cb.clear_live_cancel) cb.clear_live_cancel();
        mr.cancel_registered = false;
        mr.leader_reaped = true;
        mr.phase = "draining";
        mr.drain_steps = 0;
        emit("reap_leader", 2, r4);

        mr.drain_steps = 1;
        mr.pipes_open = false;
        emit("final_drain", 2, r4, /*eof=*/true);

        out.launched = true;
        out.cancelled = true;
        return cp::Status{};
    };
    if (!coord.run_next_manual_work()) fail_walk("r4 manual work did not run");
    {
        ModelRun& mr = runs[static_cast<std::size_t>(r4)];
        mr.phase = "completing";
        emit("finish_worker", 2, r4);
        if (coord.drain_completions() != 1 || trackers[r4].complete_callbacks != 1) {
            fail_walk("r4 expected 1 cancelled completion");
        }
        mr.reply_queued = false;
        mr.replies_delivered = 1;
        mr.phase = "done";
        emit("deliver_completion", 2, r4);
    }

    // -------------------------------------------------------------------------
    // Run 5 (conn 2): Mid-run connection close kills live group, drops stream & reply (0 replies)!
    // -------------------------------------------------------------------------
    const int r5 = submit_run(2, 30000);
    backend->next_driver = [&](const engine::WalledBackendCallbacks& cb,
                               engine::WalledBackendOutcome& out) -> cp::Status {
        ModelRun& mr = runs[static_cast<std::size_t>(r5)];
        if (cb.on_spawned) cb.on_spawned();
        mr.phase = "spawned";
        mr.group_alive = true;
        mr.pipes_open = true;
        emit("spawn", 2, r5);

        bool close_killed = false;
        if (!cb.register_live_cancel([&]() { close_killed = true; })) {
            fail_walk("r5 register_live_cancel failed");
        }
        mr.cancel_registered = true;
        mr.phase = "registered";
        emit("register_cancel", 2, r5);

        cb.on_raw_chunk(engine::WalledStreamKind::Stdout, "dropped-on-close\n");
        mr.chunks_emitted += 1;
        mr.stream_queued += 1;
        emit("emit_chunk", 2, r5);

        do_close_conn(2);
        if (!close_killed) fail_walk("r5 close_conn did not kill live group!");
        if (runner.drain_stream_chunks() != 0 || trackers[r5].stream_callbacks != 0) {
            fail_walk("r5 leaked stream chunk after close_conn!");
        }

        if (cb.clear_live_cancel) cb.clear_live_cancel();
        mr.cancel_registered = false;
        mr.leader_reaped = true;
        mr.phase = "draining";
        mr.drain_steps = 0;
        emit("reap_leader", 2, r5);

        mr.drain_steps = 1;
        mr.pipes_open = false;
        emit("final_drain", 2, r5, /*eof=*/true);

        out.launched = true;
        out.cancelled = true;
        return cp::Status{};
    };
    if (!coord.run_next_manual_work()) fail_walk("r5 manual work did not run");
    {
        ModelRun& mr = runs[static_cast<std::size_t>(r5)];
        mr.phase = "completing";
        emit("finish_worker", 2, r5);
        if (coord.drain_completions() != 0 || trackers[r5].complete_callbacks != 0) {
            fail_walk("r5 unexpectedly delivered completion on closed connection!");
        }
        mr.phase = "done";
        emit("reclaim_worker", 2, r5);
    }

    // -------------------------------------------------------------------------
    // Run 6 (conn 1): Final pipe drain hits MaxDrainSteps=2 cap without EOF, closes pipes cleanly (Behavior 4)!
    // -------------------------------------------------------------------------
    const int r6 = submit_run(1, 30000);
    backend->next_driver = [&](const engine::WalledBackendCallbacks& cb,
                               engine::WalledBackendOutcome& out) -> cp::Status {
        ModelRun& mr = runs[static_cast<std::size_t>(r6)];
        if (cb.on_spawned) cb.on_spawned();
        mr.phase = "spawned";
        mr.group_alive = true;
        mr.pipes_open = true;
        emit("spawn", 1, r6);

        if (!cb.register_live_cancel([]() {})) fail_walk("r6 register_live_cancel failed");
        mr.cancel_registered = true;
        mr.phase = "registered";
        emit("register_cancel", 1, r6);

        mr.leader_exited = true;
        emit("leader_exit", 1, r6);
        mr.group_alive = false;
        emit("sweep_group", 1, r6);

        if (cb.clear_live_cancel) cb.clear_live_cancel();
        mr.cancel_registered = false;
        mr.leader_reaped = true;
        mr.phase = "draining";
        mr.drain_steps = 0;
        emit("reap_leader", 1, r6);

        mr.drain_steps = 1;
        emit("final_drain", 1, r6, /*eof=*/false);
        mr.drain_steps = 2;
        emit("final_drain", 1, r6, /*eof=*/false);

        out.launched = true;
        out.exit_code = 0;
        return cp::Status{};
    };
    if (!coord.run_next_manual_work()) fail_walk("r6 manual work did not run");
    {
        ModelRun& mr = runs[static_cast<std::size_t>(r6)];
        mr.pipes_open = false;
        mr.phase = "completing";
        mr.reply_decided = true;
        mr.reply_queued = true;
        emit("finish_worker", 1, r6);

        if (coord.drain_completions() != 1 || trackers[r6].complete_callbacks != 1 ||
            !trackers[r6].result->ok) {
            fail_walk("r6 expected 1 ok completion");
        }
        mr.reply_queued = false;
        mr.retired = true;
        mr.replies_delivered = 1;
        mr.phase = "done";
        emit("deliver_completion", 1, r6);
    }

    // -------------------------------------------------------------------------
    // Run 7 (conn 1): BrokerOwned run (row 1.12). Its scratch directory exists while the program runs and is gone
    // once the worker has finished; the plan granted no seat root.
    // -------------------------------------------------------------------------
    const int r7 = submit_run(1, 30000, /*broker=*/true);
    backend->next_driver = [&](const engine::WalledBackendCallbacks& cb,
                               engine::WalledBackendOutcome& out) -> cp::Status {
        ModelRun& mr = runs[static_cast<std::size_t>(r7)];
        if (cb.on_spawned) cb.on_spawned();
        mr.scratch_path = wall_builder.last_broker.scratch_dir;
        mr.phase = "spawned";
        mr.group_alive = true;
        mr.pipes_open = true;
        emit("spawn", 1, r7);

        if (!cb.register_live_cancel([]() {})) fail_walk("r7 register_live_cancel failed");
        mr.cancel_registered = true;
        mr.phase = "registered";
        emit("register_cancel", 1, r7);

        mr.leader_exited = true;
        emit("leader_exit", 1, r7);
        mr.group_alive = false;
        emit("sweep_group", 1, r7);

        if (cb.clear_live_cancel) cb.clear_live_cancel();
        mr.cancel_registered = false;
        mr.leader_reaped = true;
        mr.phase = "draining";
        mr.drain_steps = 0;
        emit("reap_leader", 1, r7);

        mr.drain_steps = 1;
        mr.pipes_open = false;
        emit("final_drain", 1, r7, /*eof=*/true);

        out.launched = true;
        out.exit_code = 0;
        return cp::Status{};
    };
    if (!coord.run_next_manual_work()) fail_walk("r7 manual work did not run");
    {
        ModelRun& mr = runs[static_cast<std::size_t>(r7)];
        mr.phase = "completing";
        mr.reply_decided = true;
        mr.reply_queued = true;
        emit("finish_worker", 1, r7);

        if (coord.drain_completions() != 1 || trackers[r7].complete_callbacks != 1 ||
            !trackers[r7].result.has_value() || !trackers[r7].result->ok) {
            fail_walk("r7 expected 1 ok completion");
        }
        mr.reply_queued = false;
        mr.retired = true;
        mr.replies_delivered = 1;
        mr.phase = "done";
        emit("deliver_completion", 1, r7);
    }

    // -------------------------------------------------------------------------
    // Run 8 (conn 1): BrokerOwned run cancelled mid-run: the scratch directory stays until the program has ended.
    // -------------------------------------------------------------------------
    const int r8 = submit_run(1, 30000, /*broker=*/true);
    backend->next_driver = [&](const engine::WalledBackendCallbacks& cb,
                               engine::WalledBackendOutcome& out) -> cp::Status {
        ModelRun& mr = runs[static_cast<std::size_t>(r8)];
        if (cb.on_spawned) cb.on_spawned();
        mr.scratch_path = wall_builder.last_broker.scratch_dir;
        mr.phase = "spawned";
        mr.group_alive = true;
        mr.pipes_open = true;
        emit("spawn", 1, r8);

        bool killed = false;
        if (!cb.register_live_cancel([&]() {
                killed = true;
                mr.group_alive = false;
                mr.leader_exited = true;
            })) {
            fail_walk("r8 register_live_cancel failed");
        }
        mr.cancel_registered = true;
        mr.phase = "registered";
        emit("register_cancel", 1, r8);

        if (!coord.cancel_job(job_ids[r8]) || !killed) fail_walk("r8 cancel_job did not kill the group");
        mr.cancel_pending = true;
        mr.retired = true;
        mr.stream_queued = 0;
        mr.reply_decided = true;
        mr.reply_queued = true;
        emit("cancel_or_timeout", 1, r8);

        if (cb.clear_live_cancel) cb.clear_live_cancel();
        mr.cancel_registered = false;
        mr.leader_reaped = true;
        mr.phase = "draining";
        mr.drain_steps = 0;
        emit("reap_leader", 1, r8);

        mr.drain_steps = 1;
        mr.pipes_open = false;
        emit("final_drain", 1, r8, /*eof=*/true);

        out.launched = true;
        out.cancelled = true;
        return cp::Status{};
    };
    if (!coord.run_next_manual_work()) fail_walk("r8 manual work did not run");
    {
        ModelRun& mr = runs[static_cast<std::size_t>(r8)];
        mr.phase = "completing";
        emit("finish_worker", 1, r8);
        if (coord.drain_completions() != 1 || trackers[r8].complete_callbacks != 1 ||
            !trackers[r8].result->cancelled) {
            fail_walk("r8 expected 1 cancelled completion");
        }
        mr.reply_queued = false;
        mr.replies_delivered = 1;
        mr.phase = "done";
        emit("deliver_completion", 1, r8);
    }

    if (!args.faulty.empty() && !fault_reached) {
        std::fprintf(stderr, "walled_runner_walk: fault '%s' was never reached\n", args.faulty.c_str());
        return 1;
    }
    return walk::write(args.out, "WalledRunnerTraceData", records, "") ? 0 : 1;
}
