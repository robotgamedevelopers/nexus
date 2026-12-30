// Seeded deterministic trace walk of Engine Layer A8 (DriverSessionManager, Credits, HarnessUpdaterEngine,
// MemoryLoader) over MemFs + MockProcessHost for TLC validation against app/drivers/models/AppDriversTrace.tla.
//
// Usage:
//   app_drivers_walk SEED STEPS OUT.tla [--faulty-KIND]

#include "json.h"
#include "sessions.h"

#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

namespace {

using namespace nexus::app::drivers;
namespace st = nexus::app::store;

struct TraceStep {
    std::string op;
    bool observed = true;
    bool val = false;
    bool verified = false;
    bool canary_ok = false;
    std::uint64_t clock = 0;
    bool driver_alive = false;
    std::uint64_t open_turns = 0;
    std::uint64_t children = 0;
    bool stopped_children = false;
    bool credits_out = false;
    bool quota_zero = false;
    bool has_fallback = false;
    std::uint64_t reset_at = 0;
    bool wake_pending = false;
    bool driver_down = false;
    std::uint64_t return_owed = 0;
    bool return_carried = false;
    std::uint64_t cli_active = 1;
    bool mcp_wait = false;
    std::uint64_t in_flight_steers = 0;
    bool sign_in_held = false;
    bool stopped = false;
    std::uint64_t wakes_queued = 0;
    bool open_wake = false;
    // Which code path made the step, where one model action has more than one: "reader" for the crash step reached
    // through a stdout line over the reader's limit (row 1.15), "" otherwise. Written to the trace and read by
    // nothing in the model; it lets a checked trace be searched for the step.
    std::string via;
    // Row 3.8: the store's copy of the session's record after the step (open_turn != 0, next_turn - 1, credits_out),
    // whether the store still takes commits, and how many lines the step wrote to the driver.
    bool store_ok = true;
    std::uint64_t stored_open = 0;
    std::uint64_t stored_seq = 0;
    bool stored_out = false;
    std::uint64_t wrote = 0;
    std::uint64_t queue_len = 0;
    std::uint64_t turn_seq = 0;  // turns opened so far (next_turn - 1); not written
    std::uint64_t unwritten_steers = 0;  // accepted and not written to the harness; not written to the trace
};

std::string tbool(bool b) { return b ? "TRUE" : "FALSE"; }

// reset_at 0: the limit says no reset time (AppDrivers.tla HitQuotaLimit(s, FALSE)).
std::string make_usage_limit_json(Harness h, std::uint64_t turn, std::uint64_t reset_at, const char* msg) {
    if (h == Harness::Antigravity) {
        // In the harness's own words for its account's limit (provider_refusal.h).
        return std::string(R"({"jsonrpc":"2.0","error":{"code":-32000,"message":"Individual quota reached. )") + msg +
               R"(","data":{"resetsAt":)" + std::to_string(reset_at) + "}}}";
    }
    proto::Error e;
    e.cause = msg;
    e.fix = "wait";
    e.turn = turn;
    e.code = proto::ErrorCode::UsageLimit;
    if (reset_at != 0) e.resets_at = reset_at;
    return proto::encode_driver_message(e);
}

std::string make_meter_quota_json(bool is_zero) {
    proto::Quota q;
    q.minutes = 300;
    q.used_percent = is_zero ? 100 : 0;
    return proto::encode_driver_message(q);
}

std::string make_done_ok_json(Harness h, std::uint64_t turn) {
    if (h == Harness::Antigravity) {
        return R"({"jsonrpc":"2.0","id":1,"result":{"stopReason":"end_turn"}})";
    }
    proto::Done d;
    d.turn = turn;
    d.outcome = proto::Outcome::Ok;
    return proto::encode_driver_message(d);
}

std::string make_child_msg_json(Harness h, std::uint32_t count, const char* cid, bool start) {
    if (h == Harness::Antigravity) {
        if (start) {
            return std::string(R"({"jsonrpc":"2.0","method":"session/update","params":{"update":{"sessionUpdate":"tool_call","toolCallId":")") +
                   cid + R"(","kind":"subagent","title":"worker"}}})";
        }
        return std::string(R"({"jsonrpc":"2.0","method":"session/update","params":{"update":{"sessionUpdate":"tool_call_update","toolCallId":")") +
               cid + R"(","status":"completed"}}})";
    }
    proto::ChildAgents ca;
    ca.count = count;
    ca.wake_required = !start;
    for (std::uint32_t i = 0; i < count; ++i) ca.labels.push_back("sub-" + std::to_string(i + 1));
    return proto::encode_driver_message(ca);
}

std::string make_agy_invoke_subagent_json(const char* tid, const char* role) {
    return std::string(R"({"jsonrpc":"2.0","method":"session/update","params":{"update":{"sessionUpdate":"tool_call_update","toolCallId":")") +
           tid + R"(","name":"invoke_subagent","status":"completed","rawInput":{"Role":")" + role + R"("}}}})";
}

std::string make_agy_kill_subagent_json(const char* tid, const char* conv_id) {
    return std::string(R"({"jsonrpc":"2.0","method":"session/update","params":{"update":{"sessionUpdate":"tool_call_update","toolCallId":")") +
           tid + R"(","name":"manage_subagents","status":"completed","rawInput":{"Action":"kill","ConversationIds":[")" +
           conv_id + R"("]}}}})";
}

std::string make_mcp_call_json(const char* cid, const char* title) {
    return std::string(R"({"jsonrpc":"2.0","method":"session/update","params":{"update":{"sessionUpdate":"tool_call","toolCallId":")") +
           cid + R"(","kind":"mcp","title":")" + title + R"("}}})";
}


} // namespace

int main(int argc, char** argv) {
    if (argc < 4) {
        std::fprintf(stderr, "Usage: %s SEED STEPS OUT.tla [--faulty-KIND]\n", argv[0]);
        return 2;
    }
    std::uint64_t seed = std::strtoull(argv[1], nullptr, 10);
    const std::uint64_t seed0 = seed;
    const std::uint64_t min_steps = std::strtoull(argv[2], nullptr, 10);
    const std::string out_path = argv[3];
    std::string faulty;
    if (argc >= 5 && std::strncmp(argv[4], "--faulty-", 9) == 0) {
        faulty = argv[4] + 9;
    }

    auto next_rand = [&seed]() -> std::uint32_t {
        seed = seed * 6364136223846793005ULL + 1442695040888963407ULL;
        return static_cast<std::uint32_t>((seed >> 32) & 0xFFFFFFFFu);
    };

    st::MemFs fs;
    std::unique_ptr<st::Store> store;
    if (!st::Store::open(fs, "a8walk", st::OpenOptions{}, store).is_ok()) return 1;

    // Every line written to a driver is counted: a step whose commit fails must have written none (row 3.8).
    std::uint64_t lines_written = 0;
    // A harness that boots with calls of its own (row 2.3) gets its session open answered, as the CLI answers it.
    MockProcessHost host([&lines_written](std::string_view line) {
        ++lines_written;
        JsonValue call;
        if (!parse_json(std::string(line), call).is_ok() || call.get("id") == nullptr) return std::vector<std::string>{};
        const std::string method = call.get_str("method").value_or("");
        if (method != "session/new" && method != "session/load") return std::vector<std::string>{};
        return std::vector<std::string>{R"({"jsonrpc":"2.0","id":)" + call.get("id")->dump() +
                                        R"(,"result":{"sessionId":"walk-session"}})"};
    });
    host.ends_on_eof = true;
    // Row 1.15: the walk's drivers cut stdout bytes with a small line limit, so a line over it (the
    // "crash" step through the reader below) costs a few KiB, not the 64 MiB of the vendor limit; the rule is the same.
    constexpr std::size_t kWalkLineLimit = 4096;
    host.set_stdout_line_limit(kWalkLineLimit);
    DriverFaultToggles faults;
        if (faulty == "wakewhilethrottled") faults.wake_while_throttled = true;
    if (faulty == "adminstartzero") faults.allow_admin_start_zero_quota = true;
    if (faulty == "lostturnreturn") faults.drop_turn_return_on_crash = true;
    if (faulty == "cancelonpreempt") faults.send_cancel_on_person_preempt = true;
    if (faulty == "ignorekillsubagent") faults.ignore_manage_subagents_kill = true;
    if (faulty == "concurrentsteer") faults.unbounded_queue_steers = true;
    if (faulty == "strandchildwake") faults.strand_child_wake = true;
    if (faulty == "peersteerwhileheld") faults.peer_steer_while_held = true;

    std::unique_ptr<DriverSessionManager> mgr;
    if (!DriverSessionManager::open(*store, host, "srv-guid-walk", "/srv", mgr, faults).is_ok()) return 1;
    mgr->set_wall_wrapper([](const SessionConfig&, const HarnessLaunchOptions&, std::vector<std::string>& command,
                             std::vector<int>&) {
        command.insert(command.begin(), {"/test/wall-exec", "--"});
        return Status::ok();
    });

    SessionConfig cfg;
    cfg.session_id = "s1";
    cfg.ai_name = "emma";
    cfg.harness = Harness::Mock;
    cfg.account = "acct-main";
    cfg.binary = "/bin/mock-cli";
    // A real directory of the walk's own: an Antigravity start writes its room there (row 1.16) and is refused where it
    // cannot.
    const std::filesystem::path walk_home = std::filesystem::current_path() / "drivers-walk-home";
    std::error_code home_ec;
    std::filesystem::remove_all(walk_home, home_ec);
    cfg.account_home = walk_home.string();
    cfg.project_dir = "/srv/proj";
    if (!mgr->create_or_update_session(cfg).is_ok()) return 1;

    // Seed PQ trusted keys once for HarnessUpdate verification.
    std::array<std::uint8_t, kEd25519SeedBytes> ed_seed{};
    ed_seed[0] = 7;
    std::array<std::uint8_t, kEd25519PublicKeyBytes> ed_pk{};
    std::array<std::uint8_t, kEd25519SecretKeyBytes> ed_sk{};
    ed25519_keypair_from_seed(ed_seed, ed_pk, ed_sk);

    std::array<std::uint8_t, kMlDsa65SeedBytes> pq_seed{};
    pq_seed[0] = 9;
    Bytes pq_pk, pq_sk;
    if (!mldsa65_keypair_from_seed(pq_seed, pq_pk, pq_sk).is_ok()) return 1;
    HybridTrustedKeys trusted{Bytes(ed_pk.begin(), ed_pk.end()), pq_pk};

    mgr->updater().use("mock", "/bin/mock-cli", "1.0.0");

    std::uint64_t clock = 0;
    bool has_fallback = false;
    std::uint32_t children_shadow = 0;
    bool person_woke_down = false;

    std::uint64_t lines_at_last_record = 0;
    std::uint64_t from_queue_turn = 0;
    bool refused_waited = false;        // at the last record, first in the queue
    std::uint64_t turns_at_last_record = 0;
    auto emit_state = [&](std::string op, bool val = false, bool ver = false, bool can = false) -> TraceStep {
        const SessionSnapshot* snap = mgr->session("s1");
        TraceStep ts;
        if (snap->next_turn - 1 != turns_at_last_record && refused_waited) from_queue_turn = snap->next_turn - 1;
        turns_at_last_record = snap->next_turn - 1;
        refused_waited = !snap->queue.empty() && snap->queue.front().unfinished;
        ts.store_ok = !store->failed();
        if (const auto rec = store->get(DriverSessionManager::kSessionKind, "s1")) {
            JsonValue doc;
            const std::string text(rec->value.begin(), rec->value.end());
            if (parse_json(text, doc).is_ok()) {
                ts.stored_open = doc.get_u64("open_turn").value_or(0) != 0 ? 1 : 0;
                const std::uint64_t next_turn = doc.get_u64("next_turn").value_or(1);
                ts.stored_seq = next_turn > 0 ? next_turn - 1 : 0;
                ts.stored_out = doc.get_bool("credits_out").value_or(false);
            }
        }
        ts.wrote = lines_written - lines_at_last_record;
        lines_at_last_record = lines_written;
        ts.op = std::move(op);
        ts.val = val;
        ts.verified = ver;
        ts.canary_ok = can;
        ts.mcp_wait = snap->mcp_wait_active;
        ts.clock = clock;
        ts.driver_alive = snap->driver_alive;
        const UpdateBook* ub = mgr->updater().book("mock");
        ts.open_turns = (snap->open_turn != 0) ? 1 : 0;
        ts.children = snap->child_count;
        ts.stopped_children = snap->stopped_children;
        ts.credits_out = snap->credits.out();
        ts.quota_zero = snap->meter.has_value() &&
                        !zero_quota_window(snap->config.harness, snap->config.account_has_fallback,
                                           snap->meter->quota, snap->config.model).empty();
        ts.has_fallback = snap->config.account_has_fallback;
        ts.reset_at = snap->credits.reset_at();
        ts.wake_pending = snap->wake_pending;
        ts.driver_down = snap->driver_down;
        ts.return_owed = snap->return_owed;
        ts.return_carried = snap->return_carried;
        ts.cli_active = (ub != nullptr && ub->installed_version != "1.0.0") ? 2 : 1;
        ts.in_flight_steers = static_cast<std::uint64_t>(snap->in_flight_steers.size());
        ts.sign_in_held = snap->sign_in_held;
        ts.stopped = snap->stopped_by_person;
        for (const auto& q : snap->queue) ts.wakes_queued += q.is_wake && !q.unfinished ? 1 : 0;
        // One that a limit refused and the queue gave again is no wake that opened by itself.
        ts.open_wake = snap->open_turn_is_wake && snap->next_turn - 1 != from_queue_turn;
        ts.queue_len = snap->queue.size();
        ts.turn_seq = snap->next_turn - 1;
        ts.unwritten_steers = snap->pending_steers.size();
        return ts;
    };

    // A turn waits for the boot of its driver: what a step opened behind a boot opens at the poll that reads the
    // session open's answer, and is recorded as the one step it is.
    auto settle = [&]() {
        const SessionSnapshot* now = mgr->session("s1");
        if (!now->driver_alive || now->open_turn != 0) return true;
        return mgr->poll_session("s1", 0, clock * 1000ULL).is_ok();
    };

    std::vector<TraceStep> trace;
    std::size_t reader_cuts = 0;
    trace.push_back(emit_state("init"));
    // A step that ends a turn gives the steers its harness never took back to the queue (row 2.10, give_back.h), and
    // the queue's oldest then opens in the same step, as it does at an admin start. The model has an action for each:
    // the steers join the queue, the turn ends, the next opens; only the last is the state the code was seen in.
    // As many join as the turn held: a turn that opens from anything else, a steer given back twice or one lost ends the
    // walk here, before the model is asked.
    const auto record = [&trace](TraceStep ts) {
        const TraceStep before = trace.back();
        if (ts.op == "complete_ok" || ts.op == "quota_limit" || ts.op == "crash" || ts.op == "sign_out" ||
            ts.op == "admin_start") {
            const std::uint64_t opened = ts.turn_seq - before.turn_seq;
            // The model's own step has the refused request join the queue.
            const std::uint64_t cut = ts.op == "quota_limit" ? 1 : 0;
            const std::uint64_t least = before.queue_len + before.unwritten_steers + cut;
            const std::uint64_t now = ts.queue_len + opened;
            if (now < least || now > least + before.in_flight_steers) {
                std::fprintf(stderr, "app_drivers_walk: %s at record %zu: %llu waited and %llu unwritten and %llu "
                             "written steers were held, and %llu wait or opened after it\n", ts.op.c_str(), trace.size(),
                             static_cast<unsigned long long>(before.queue_len),
                             static_cast<unsigned long long>(before.unwritten_steers),
                             static_cast<unsigned long long>(before.in_flight_steers),
                             static_cast<unsigned long long>(now));
                std::exit(1);
            }
            for (std::uint64_t back = before.queue_len; back + cut < ts.queue_len + opened; ++back) {
                TraceStep queued = before;
                queued.op = "queue";
                queued.observed = false;
                trace.push_back(std::move(queued));
            }
            if (opened != 0) {
                TraceStep ended = ts;
                ended.observed = false;
                trace.push_back(std::move(ended));
                ts.op = "take_queued";
            }
        }
        trace.push_back(std::move(ts));
    };

    auto drain_and_switch = [&](bool want_fallback, Harness want_harness) -> bool {
        if (cfg.harness == want_harness && has_fallback == want_fallback) return false;
        if (mgr->session("s1")->sign_in_held) {
            if (!mgr->resume_after_sign_in("s1", clock * 1000ULL).is_ok()) return 1;
            record(emit_state("sign_in"));
            return true;
        }
        if (mgr->session("s1")->open_turn != 0) {
            host.enqueue_stdout_all(make_done_ok_json(cfg.harness, mgr->session("s1")->open_turn));
            if (!mgr->poll_session("s1", 0, clock * 1000ULL).is_ok()) return 1;
            record(emit_state("complete_ok"));
            return true;
        }
        if (children_shadow > 0) {
            const std::uint32_t old_c = children_shadow;
            --children_shadow;
            host.enqueue_stdout_all(
                make_child_msg_json(cfg.harness, children_shadow, old_c == 2 ? "sub-2" : "sub-1", false));
            if (!mgr->poll_session("s1", 0, clock * 1000ULL).is_ok()) return 1;
            record(emit_state(cfg.harness == Harness::Antigravity ? "finish_child_quiet" : "finish_child"));
            return true;
        }
        if (mgr->session("s1")->driver_alive) {
            const SessionSnapshot* cur = mgr->session("s1");
            if (cfg.harness == Harness::Mock && cur->meter.has_value() &&
                !zero_quota_window(cur->config.harness, cur->config.account_has_fallback,
                                   cur->meter->quota, cur->config.model).empty()) {
                host.enqueue_stdout_all(make_meter_quota_json(false));
                if (!mgr->poll_session("s1", 0, clock * 1000ULL).is_ok()) return 1;
                record(emit_state("meter_quota", false));
                return true;
            }
            if (!mgr->handle_driver_crash("s1", "harness switch").is_ok()) return 1;
                        record(emit_state("crash"));
            return true;
        }
        has_fallback = want_fallback;
        cfg.account_has_fallback = want_fallback;
        cfg.harness = want_harness;
        if (!mgr->create_or_update_session(cfg).is_ok()) return 1;
        record(emit_state("fallback", want_fallback));
        return true;
    };

    bool fault_fired = false;
    std::string commit_fault;  // the kind of step whose commit the store failed (row 3.8); empty until then
    for (std::uint64_t step = 0; trace.size() < min_steps + 40 && step < 1200; ++step) {
        const SessionSnapshot* snap = mgr->session("s1");
        const bool is_held = snap->credits.out() && snap->credits.reset_at() > clock;

        // Deterministic fault trigger past halfway point so clean prefix + violation trace are captured cleanly.
        if (!faulty.empty() && !fault_fired && trace.size() >= min_steps) {
            if (faulty == "wakewhilethrottled") {
                if (drain_and_switch(false, Harness::Mock)) continue;
                if (snap->driver_down && !snap->credits.out()) {
                    if (mgr->admin_start("s1", true, clock * 1000ULL).is_ok()) {
                        if (!settle()) return 1;
                        record(emit_state("admin_start"));
                        continue;
                    }
                }
                if (!snap->credits.out() && snap->open_turn == 0 && !snap->driver_down) {
                    if (mgr->submit_prompt("s1", "pre-limit", nullptr, false).is_ok()) {
                        if (!settle()) return 1;
                                                                        record(emit_state("open"));
                        continue;
                    }
                }
                if (snap->open_turn != 0 && !has_fallback) {
                    host.enqueue_stdout_all(make_usage_limit_json(cfg.harness, snap->open_turn, clock + 1, "limit"));
                    if (!mgr->poll_session("s1", 0, clock * 1000ULL).is_ok()) return 1;
                                                            record(emit_state("quota_limit"));
                    continue;
                }
                if (is_held && snap->open_turn == 0) {
                    if (mgr->send_automated_wake("s1", "illegal-early-wake", clock * 1000ULL).is_ok()) {
                        if (!settle()) return 1;
                                                fault_fired = true;
                        record(emit_state("wake"));
                        break;
                    }
                }
            } else if (faulty == "peersteerwhileheld") {
                // Another AI's message steered into the person's turn that opened while held (AppDrivers.tla
                // PeerSteer): the manager's own check is off, so the steer goes, and the model has no such step.
                if (drain_and_switch(false, Harness::Mock)) continue;
                if (snap->driver_down && !snap->credits.out()) {
                    if (mgr->admin_start("s1", true, clock * 1000ULL).is_ok()) {
                        record(emit_state("admin_start"));
                        continue;
                    }
                }
                if (snap->open_turn == 0 && (is_held || !snap->driver_down)) {
                    if (mgr->submit_prompt("s1", is_held ? "check" : "pre-limit", nullptr, false,
                                           clock * 1000ULL).is_ok()) {
                        record(emit_state("open"));
                        continue;
                    }
                }
                if (snap->open_turn != 0 && !is_held) {
                    host.enqueue_stdout_all(make_usage_limit_json(cfg.harness, snap->open_turn, clock + 1, "limit"));
                    if (!mgr->poll_session("s1", 0, clock * 1000ULL).is_ok()) return 1;
                    record(emit_state("quota_limit"));
                    continue;
                }
                if (snap->open_turn != 0 && is_held) {
                    if (mgr->steer_open_turn("s1", "peer-while-held", false, nullptr, clock * 1000ULL).is_ok()) {
                        fault_fired = true;
                        record(emit_state("peer_steer"));
                        break;
                    }
                }
            } else if (faulty == "adminstartzero") {
                if (drain_and_switch(false, Harness::Mock)) continue;
                if (snap->driver_down && !snap->credits.out() && !snap->credits.out()) {
                    if (mgr->admin_start("s1", true, clock * 1000ULL).is_ok()) {
                        if (!settle()) return 1;
                        record(emit_state("admin_start"));
                        continue;
                    }
                }
                if (!snap->driver_down && snap->open_turn == 0) {
                    if (mgr->submit_prompt("s1", "pre-zero", nullptr, false).is_ok()) {
                        if (!settle()) return 1;
                                                                        record(emit_state("open"));
                        continue;
                    }
                }
                if (snap->open_turn != 0 && !has_fallback) {
                    host.enqueue_stdout_all(make_usage_limit_json(cfg.harness, snap->open_turn, clock + 1, "0% quota"));
                    if (!mgr->poll_session("s1", 0, clock * 1000ULL).is_ok()) return 1;
                                                            record(emit_state("quota_limit"));
                    continue;
                }
                if (snap->driver_down && snap->credits.out() && !has_fallback) {
                    if (mgr->admin_start("s1", true, clock * 1000ULL).is_ok()) {
                        if (!settle()) return 1;
                        fault_fired = true;
                        record(emit_state("admin_start"));
                        break;
                    }
                }
            } else if (faulty == "unverifiedcli") {
                if (snap->open_turn != 0) {
                    host.enqueue_stdout_all(make_done_ok_json(cfg.harness, snap->open_turn));
                    if (!mgr->poll_session("s1", 0, clock * 1000ULL).is_ok()) return 1;
                    record(emit_state("complete_ok"));
                    continue;
                }
                // Its child agents end first, or no update may start.
                if (children_shadow > 0 && drain_and_switch(!has_fallback, cfg.harness)) continue;
                const UpdateBook* ub = mgr->updater().book("mock");
                if (ub != nullptr && ub->installed_version == "1.0.0" && snap->open_turn == 0 && snap->child_count == 0) {
                    // Drive the real CLI updater with a tampered/unverified candidate and verify real refusal.
                    Bytes fake_bin{1, 2, 3, 4};
                    SignedReleaseManifest mf;
                    if (!sign_release_manifest("mock", "1.99.0", "linux-x64", ByteSpan(fake_bin), ed_sk, ByteSpan(pq_sk), mf).is_ok()) return 1;
                    Bytes tampered_bin{9, 9, 9, 9};
                    UpdatePorts ports;
                    ports.fetch_release = [&](const std::string&, const std::string&, Bytes& b, SignedReleaseManifest& m) {
                        b = tampered_bin; m = mf; return Status::ok();
                    };
                    ports.stage_backup_and_relink = [](const std::string&, const std::string&, const std::string&,
                                                       const std::string&, ByteSpan, std::string& kept) {
                        kept = "/kept/1.0.0"; return Status::ok();
                    };
                    ports.restore_backup = [](const std::string&, const std::string&) { return Status::ok(); };
                    ports.run_canary = [](const std::string&, const std::string&, std::vector<CanaryAiResult>& res) {
                        res.push_back(CanaryAiResult{"emma", true, ""});
                        return Status::ok();
                    };
                    const UpdateResult ures = mgr->updater().apply_verified_update(
                        "mock", clock * 1000ULL, "1.99.0", trusted, UpdatePolicy{}, true, ports);
                    if (ures.end == UpdateResult::End::Updated) return 1;
                    fault_fired = true;
                    record(emit_state("try_cli", false, false, true));
                    break;
                }
            } else if (faulty == "lostturnreturn") {
                if (snap->open_turn == 0 && !snap->driver_down) {
                    if (mgr->submit_prompt("s1", "before-crash", nullptr, false).is_ok()) {
                        if (!settle()) return 1;
                                                                        record(emit_state("open"));
                        continue;
                    }
                }
                if (snap->durable_live) {
                    if (!mgr->handle_driver_crash("s1", "abrupt crash").is_ok()) return 1;
                                                            children_shadow = 0;
                    fault_fired = true;
                    record(emit_state("crash"));
                    break;
                }
            } else if (faulty == "cancelonpreempt") {
                if (drain_and_switch(true, Harness::Antigravity)) continue;
                {
                    if (snap->open_turn == 0 && !snap->driver_down) {
                        if (mgr->submit_prompt("s1", "peer-turn", nullptr, true).is_ok()) {
                            if (!settle()) return 1;
                                                                                    record(emit_state("open"));
                            continue;
                        }
                    }
                    if (snap->open_turn != 0 && children_shadow == 0) {
                        children_shadow = 1;
                        host.enqueue_stdout_all(make_agy_invoke_subagent_json("inv-cop", "Worker 1"));
                        if (!mgr->poll_session("s1", 0, clock * 1000ULL).is_ok()) return 1;
                        record(emit_state("spawn_child"));
                        continue;
                    }
                    if (snap->open_turn != 0 && !snap->mcp_wait_active) {
                        host.enqueue_stdout_all(make_mcp_call_json("mcp-f", "nexus_bus_status"));
                        if (!mgr->poll_session("s1", 0, clock * 1000ULL).is_ok()) return 1;
                        record(emit_state("begin_mcp"));
                        continue;
                    }
                    if (snap->open_turn != 0 && snap->mcp_wait_active) {
                        std::string yield_note;
                        if (mgr->steer_open_turn("s1", "live user steer", true, &yield_note).is_ok()) {
                            children_shadow = 0;
                            fault_fired = true;
                            record(emit_state("preempt_mcp"));
                            break;
                        }
                    }
                }
            } else if (faulty == "ignorekillsubagent") {
                if (drain_and_switch(true, Harness::Antigravity)) continue;
                if (snap->open_turn == 0 && !snap->driver_down) {
                    if (mgr->submit_prompt("s1", "spawn-worker", nullptr, false).is_ok()) {
                        if (!settle()) return 1;
                                                                        record(emit_state("open"));
                        continue;
                    }
                }
                if (snap->open_turn != 0 && children_shadow == 0) {
                    children_shadow = 1;
                    host.enqueue_stdout_all(make_agy_invoke_subagent_json("inv-f1", "Worker 1"));
                    if (!mgr->poll_session("s1", 0, clock * 1000ULL).is_ok()) return 1;
                    record(emit_state("spawn_child"));
                    continue;
                }
                if (snap->open_turn != 0 && children_shadow == 1) {
                    host.enqueue_stdout_all(make_agy_kill_subagent_json("kill-f1", "conv-uuid-f1"));
                    if (!mgr->poll_session("s1", 0, clock * 1000ULL).is_ok()) return 1;
                    if (children_shadow > 0) --children_shadow;
                    fault_fired = true;
                    record(emit_state("kill_child"));
                    break;
                }
            } else if (faulty == "strandchildwake") {
                // A child that ends with no turn open and nothing holding the account: the model opens its wake turn
                // in that step; the faulty code only marks wake_pending, so the trace's Matches refuses it.
                if (drain_and_switch(false, Harness::Mock)) continue;
                if (snap->open_turn == 0 && children_shadow == 0 && !snap->driver_down && !snap->credits.out()) {
                    if (mgr->submit_prompt("s1", "spawn-then-rest", nullptr, false).is_ok()) {
                        record(emit_state("open"));
                        continue;
                    }
                }
                if (snap->open_turn != 0 && children_shadow == 0) {
                    children_shadow = 1;
                    host.enqueue_stdout_all(make_child_msg_json(cfg.harness, 1, "sub-1", true));
                    if (!mgr->poll_session("s1", 0, clock * 1000ULL).is_ok()) return 1;
                    record(emit_state("spawn_child"));
                    continue;
                }
                if (snap->open_turn != 0) {
                    host.enqueue_stdout_all(make_done_ok_json(cfg.harness, snap->open_turn));
                    if (!mgr->poll_session("s1", 0, clock * 1000ULL).is_ok()) return 1;
                    record(emit_state("complete_ok"));
                    continue;
                }
                if (children_shadow == 1 && !is_held && !snap->driver_down && snap->queue.empty()) {
                    children_shadow = 0;
                    host.enqueue_stdout_all(make_child_msg_json(cfg.harness, 0, "sub-1", false));
                    if (!mgr->poll_session("s1", 0, clock * 1000ULL).is_ok()) return 1;
                    fault_fired = true;
                    record(emit_state("finish_child"));
                    break;
                }
            } else if (faulty == "concurrentsteer") {
                if (drain_and_switch(true, Harness::Antigravity)) continue;
                if (snap->open_turn == 0 && !snap->driver_down) {
                    if (mgr->submit_prompt("s1", "p0-active", nullptr, false).is_ok()) {
                        if (!settle()) return 1;
                                                                        record(emit_state("open"));
                        continue;
                    }
                }
                if (snap->open_turn != 0) {
                    (void)mgr->steer_open_turn("s1", "s1-back-to-back", true, nullptr, clock * 1000ULL);
                    (void)mgr->steer_open_turn("s1", "s2-back-to-back", true, nullptr, clock * 1000ULL);
                    fault_fired = true;
                    record(emit_state("steer_fifo"));
                    break;
                }
            }
        }

        // The engine's tick for a session out of credits (engine.cpp tick_bus, check_session_credit_reset): once the
        // reset time has passed (or with fallback credits) the hold lifts and an owed wake opens its turn. Without it a
        // walk whose driver went down out of credits could never come back (row 3.8 cold read).
        if (faulty.empty() && snap->credits.out()) {
            bool reset = false;
            if (!mgr->check_session_credit_reset("s1", clock * 1000ULL, reset).is_ok()) return 1;
            if (reset) {
                if (!settle()) return 1;
                record(emit_state("credit_reset"));
                continue;
            }
        }

        const std::uint32_t c = next_rand() % 100u;
        // The person's prompt opens whatever the credits or the quota say (AppDrivers.tla OpenHumanTurn), so wanting
        // it on a down driver never repeats a refused step to the step limit.
        const bool want_person_wake =
            faulty.empty() && !person_woke_down && snap->driver_down && snap->open_turn == 0;
        // Row 3.8: a clean walk ends with one commit the store fails (MemFs fail_next_write, the knob the after-commit
        // checks use), from its last record on, at a step of the seed's own kind (seed mod 6: an open, a Done, a
        // usage-limit Error, a steer, an automated wake, a crash) if one can be taken within 20 records, else the
        // first that can from there in that order. The step must fail with the store failed, write nothing to the
        // driver and leave memory as it was (AppDrivers.tla FailStop; a crash ends the turn with its driver,
        // CrashOrCutDriver); the engine stops there, and so does the walk.
        if (faulty.empty() && trace.size() + 1 >= min_steps) {
            static const char* const kinds[] = {"open", "done", "error", "steer", "wake", "crash"};
            // For its first 20 records from there the walk waits for the seed's own kind, then takes any.
            const std::uint64_t tries = trace.size() + 1 < min_steps + 20 ? 1 : 6;
            for (std::uint64_t k = 0; k < tries && commit_fault.empty(); ++k) {
                const std::string kind = kinds[(seed0 + k) % 6];
                const std::uint64_t now = clock * 1000ULL;
                Status st = Status::ok();
                if (kind == "open" && snap->open_turn == 0 && !snap->sign_in_held &&
                    (snap->queue.empty() || snap->limit.waits == SessionSnapshot::Limit::Waits::Left)) {
                    fs.fail_next_write(4);
                    st = mgr->submit_prompt("s1", "work-at-fault", nullptr, false, now);
                } else if (kind == "done" && snap->open_turn != 0) {
                    fs.fail_next_write(4);
                    host.enqueue_stdout_all(make_done_ok_json(cfg.harness, snap->open_turn));
                    st = mgr->poll_session("s1", 0, now);
                } else if (kind == "error" && snap->open_turn != 0 && !snap->credits.out()) {
                    fs.fail_next_write(4);
                    host.enqueue_stdout_all(make_usage_limit_json(cfg.harness, snap->open_turn, clock + 1, "limit"));
                    st = mgr->poll_session("s1", 0, now);
                } else if (kind == "steer" && snap->open_turn != 0 && !snap->mcp_wait_active && !is_held) {
                    fs.fail_next_write(4);
                    st = mgr->steer_open_turn("s1", "steer-at-fault", false, nullptr, now);
                } else if (kind == "wake" && snap->wake_pending && snap->queue.empty() && snap->open_turn == 0 && !is_held && !snap->stopped_by_person &&
                           !snap->sign_in_held) {
                    fs.fail_next_write(4);
                    st = mgr->send_automated_wake("s1", "wake-at-fault", now);
                } else if (kind == "crash" && snap->durable_live) {
                    fs.fail_next_write(4);
                    st = mgr->handle_driver_crash("s1", "crash at the failed commit");
                } else {
                    continue;
                }
                if (st.is_ok() || !store->failed()) {
                    std::fprintf(stderr, "app_drivers_walk: the %s step went on past its failed commit: %s\n",
                                 kind.c_str(), st.message().c_str());
                    return 1;
                }
                commit_fault = kind;
                // A crash is the one step whose memory change stands after its failed commit (the driver is gone).
                TraceStep stop = emit_state(kind == "crash" ? "crash" : "fail_stop");
                stop.via = kind;
                record(std::move(stop));
            }
            if (!commit_fault.empty()) break;
        }

        if ((c < 18 || want_person_wake) && snap->open_turn == 0) {
            const bool was_down = snap->driver_down;
            if (mgr->submit_prompt("s1", "work-" + std::to_string(trace.size()), nullptr, false).is_ok()) {
                if (!settle()) return 1;
                if (was_down) person_woke_down = true;
                record(emit_state("open"));
            }
        } else if (c < 36 && snap->open_turn != 0) {
            host.enqueue_stdout_all(make_done_ok_json(cfg.harness, snap->open_turn));
            if (!mgr->poll_session("s1", 0, clock * 1000ULL).is_ok()) return 1;
                                    record(emit_state("complete_ok"));
        } else if (c < 42 && snap->driver_alive && snap->open_turn == 0 && children_shadow == 0 && cfg.harness == Harness::Mock && !has_fallback && !snap->credits.out()) {
            const bool cur_qz = snap->meter.has_value() &&
                                !zero_quota_window(snap->config.harness, snap->config.account_has_fallback,
                                                   snap->meter->quota, snap->config.model).empty();
            const bool next_qz = !cur_qz;
            host.enqueue_stdout_all(make_meter_quota_json(next_qz));
            if (!mgr->poll_session("s1", 0, clock * 1000ULL).is_ok()) return 1;
            record(emit_state("meter_quota", next_qz));
        } else if (c < 46 && snap->open_turn != 0 && (!has_fallback || (children_shadow == 0 && !snap->mcp_wait_active))) {
            const bool untimed = cfg.harness == Harness::Mock && next_rand() % 3u == 0;
            host.enqueue_stdout_all(
                make_usage_limit_json(cfg.harness, snap->open_turn, untimed ? 0 : clock + 1, "usage limit"));
            if (!mgr->poll_session("s1", 0, clock * 1000ULL).is_ok()) return 1;
            record(emit_state("quota_limit", untimed));
        } else if (c < 58 && is_held && snap->open_turn == 0 && snap->driver_alive && !snap->sign_in_held &&
                   cfg.harness == Harness::Mock) {
            // A wake the harness sends while held is kept (v1 heldWake_): it goes first at the reset, through the
            // engine's reset path below.
            host.enqueue_stdout_all(proto::encode_driver_message(proto::Wake{"kept-wake"}));
            if (!mgr->poll_session("s1", 0, clock * 1000ULL).is_ok()) return 1;
            record(emit_state("driver_wake"));
        } else if (c < 58 && ((snap->wake_pending && snap->queue.empty()) || (!snap->queue.empty() && snap->credits.out() && snap->driver_alive)) &&
                   snap->open_turn == 0 && !is_held && !snap->stopped_by_person && !snap->sign_in_held) {
            // Out of credits, the reset is the engine's own path (engine.cpp's tick: check_session_credit_reset), which
            // puts a kept wake first, else opens the limit's go-on. Any other owed wake, or one the reset no longer
            // sends (its reset time woke once already), goes as an automated wake.
            bool woke = false;
            if (snap->credits.out()) {
                if (!mgr->check_session_credit_reset("s1", clock * 1000ULL, woke).is_ok()) return 1;
                if (woke) {
                    if (mgr->session("s1")->open_turn == 0) {
                        std::fprintf(stderr, "app_drivers_walk: the reset woke and opened no turn\n");
                        return 1;
                    }
                    TraceStep st = emit_state("wake");
                    st.via = "reset";
                    record(std::move(st));
                }
            }
            if (!woke && mgr->send_automated_wake("s1", "wake", clock * 1000ULL).is_ok()) {
                if (!settle()) return 1;
                // While a request that a limit refused waits, it is kept, as one of the harness's is.
                record(emit_state(mgr->session("s1")->open_turn != 0 ? "wake" : "driver_wake"));
            }
        } else if (c < 66 && snap->driver_down && !snap->credits.out()) {
            if (mgr->admin_start("s1", true, clock * 1000ULL).is_ok()) {
                if (!settle()) return 1;
                record(emit_state("admin_start"));
            }
        } else if (c < 71 && snap->driver_alive && children_shadow < 2) {
            ++children_shadow;
            host.enqueue_stdout_all(
                make_child_msg_json(cfg.harness, children_shadow, children_shadow == 1 ? "sub-1" : "sub-2", true));
            if (!mgr->poll_session("s1", 0, clock * 1000ULL).is_ok()) return 1;
            record(emit_state("spawn_child"));
        } else if (c < 76 && children_shadow > 0) {
            const std::uint32_t old_children = children_shadow;
            --children_shadow;
            host.enqueue_stdout_all(
                make_child_msg_json(cfg.harness, children_shadow, old_children == 2 ? "sub-2" : "sub-1", false));
            if (!mgr->poll_session("s1", 0, clock * 1000ULL).is_ok()) return 1;
            record(emit_state(cfg.harness == Harness::Antigravity ? "finish_child_quiet" : "finish_child"));
        } else if (c < 79 && cfg.harness == Harness::Antigravity && snap->open_turn != 0 && !snap->mcp_wait_active) {
            host.enqueue_stdout_all(make_mcp_call_json("mcp-1", "nexus_bus_status"));
            if (!mgr->poll_session("s1", 0, clock * 1000ULL).is_ok()) return 1;
            record(emit_state("begin_mcp"));
        } else if (c < 81 && cfg.harness == Harness::Antigravity && snap->open_turn != 0 && snap->mcp_wait_active && faulty != "cancelonpreempt") {
            std::string yield_note;
            if (mgr->steer_open_turn("s1", "live user check", true, &yield_note, clock * 1000ULL).is_ok()) {
                record(emit_state("preempt_mcp"));
            }
        } else if (c < 83 && cfg.harness == Harness::Antigravity && snap->open_turn != 0 && !snap->mcp_wait_active && snap->queue.empty() &&
                   snap->pending_steers.empty() && faulty != "concurrentsteer") {
            if (mgr->steer_open_turn("s1", "s1-queued", true, nullptr, clock * 1000ULL).is_ok() &&
                mgr->steer_open_turn("s1", "s2-queued", true, nullptr, clock * 1000ULL).is_ok()) {
                record(emit_state("steer_fifo"));
            }
        } else if (c < 84 && snap->durable_live && faulty.empty()) {
            if (!mgr->handle_driver_crash("s1", "simulated crash").is_ok()) return 1;
                                    children_shadow = 0;
            record(emit_state("crash"));
        } else if (c < 86 && snap->open_turn != 0 && snap->driver_alive && faulty.empty()) {
            // Row 1.15, the same model action by another path: a stdout line over the reader's limit, no newline,
            // ends the open turn and stops the driver (handle_oversized_lines); the next poll's exit path reaps it.
            host.enqueue_stdout_bytes_all(std::string(kWalkLineLimit + 1, 'x'));
            if (!mgr->poll_session("s1", 0, clock * 1000ULL).is_ok()) return 1;
            if (!mgr->poll_session("s1", 0, clock * 1000ULL).is_ok()) return 1;
            if (mgr->session("s1")->driver_alive || mgr->session("s1")->open_turn != 0) return 1;
            children_shadow = 0;
            TraceStep cut = emit_state("crash");
            cut.via = "reader";
            record(std::move(cut));
            ++reader_cuts;
        } else if (c < 90 && snap->open_turn == 0 && children_shadow == 0 && !snap->driver_alive &&
                   !(snap->meter.has_value() && !zero_quota_window(snap->config.harness, false, snap->meter->quota, snap->config.model).empty())) {
            has_fallback = !has_fallback;
            cfg.account_has_fallback = has_fallback;
            cfg.harness = has_fallback ? Harness::Antigravity : Harness::Mock;
            if (!mgr->create_or_update_session(cfg).is_ok()) return 1;
            record(emit_state("fallback", has_fallback));
        } else if (c < 97 && (mgr->updater().book("mock")->installed_version == "1.0.0") && snap->open_turn == 0 && faulty != "unverifiedcli") {
            const bool canary_ok = (next_rand() % 2u == 0);
            static int next_patch = 1; const std::string cand_ver = "1." + std::to_string(next_patch++) + ".0";
            Bytes fake_bin{1, 2, 3, 4};
            SignedReleaseManifest mf;
            if (!sign_release_manifest("mock", cand_ver, "linux-x64", ByteSpan(fake_bin), ed_sk, ByteSpan(pq_sk), mf).is_ok()) return 1;
            UpdatePorts ports;
            ports.fetch_release = [&](const std::string&, const std::string&, Bytes& b, SignedReleaseManifest& m) {
                b = fake_bin; m = mf; return Status::ok();
            };
            ports.stage_backup_and_relink = [](const std::string&, const std::string&, const std::string&,
                                               const std::string&, ByteSpan, std::string& kept) {
                kept = "/kept/1.0.0"; return Status::ok();
            };
            ports.restore_backup = [](const std::string&, const std::string&) { return Status::ok(); };
            ports.run_canary = [canary_ok](const std::string&, const std::string&, std::vector<CanaryAiResult>& res) {
                res.push_back(CanaryAiResult{"emma", canary_ok, canary_ok ? "" : "canary break"});
                return Status::ok();
            };
            const UpdateResult ures = mgr->updater().apply_verified_update(
                "mock", clock * 1000ULL, cand_ver, trusted, UpdatePolicy{}, true, ports);
            if (ures.end == UpdateResult::End::Updated) {
                                record(emit_state("try_cli", false, true, true));
            } else if (ures.end == UpdateResult::End::RolledBack) {
                // Keeps BrokenOnce refused; next_patch tries next version cleanly.
                record(emit_state("try_cli", false, true, false));
            }
        } else if (c >= 97 && faulty.empty() && cfg.harness == Harness::Mock && snap->driver_alive &&
                   [&] {
                       // Row 2.7: the person's stop, the harness's own wake, a sign-out and a sign-in.
                       const std::uint32_t d = next_rand() % 5u;
                       if (d == 0 && snap->open_turn == 0 && snap->queue.empty() && !snap->stopped_by_person) {
                           if (!mgr->blank_slate("s1").is_ok()) return false;
                           children_shadow = 0;     // they went with the driver
                           record(emit_state("person_stop"));
                           return true;
                       }
                       if (d == 1) {
                           host.enqueue_stdout_all(proto::encode_driver_message(proto::Wake{"walk-wake"}));
                           if (!mgr->poll_session("s1", 0, clock * 1000ULL).is_ok()) return false;
                           record(emit_state("driver_wake"));
                           return true;
                       }
                       if (d == 2 && snap->open_turn != 0) {
                           proto::Error e;
                           e.cause = "signed out";
                           e.code = proto::ErrorCode::NoCredential;
                           e.turn = snap->open_turn;
                           host.enqueue_stdout_all(proto::encode_driver_message(e));
                           if (!mgr->poll_session("s1", 0, clock * 1000ULL).is_ok()) return false;
                           record(emit_state("sign_out"));
                           return true;
                       }
                       if (d == 3 && snap->sign_in_held) {
                           if (!mgr->resume_after_sign_in("s1", clock * 1000ULL).is_ok()) return false;
                           record(emit_state("sign_in"));
                           return true;
                       }
                       if (d == 4 && snap->open_turn != 0) {
                           // Another AI's message into the open turn, as the engine's bus delivery steers it: refused
                           // while held.
                           if (!mgr->steer_open_turn("s1", "peer-steer", false, nullptr, clock * 1000ULL).is_ok())
                               return false;
                           record(emit_state("peer_steer"));
                           return true;
                       }
                       return false;
                   }()) {
            // the step is in the trace
        } else {
            ++clock;
            record(emit_state("tick"));
        }
    }

    // A clean walk that never met its failed commit has not shown the fail-stop, unless the AI it drives is stuck: its
    // driver down with no turn and no wake owed, and either out of credits with no reset time or holding a 0% meter
    // reading. No step of the walk wakes it there, nor does the engine's credit-reset tick (no reset time is due); only
    // another AI's reply on the account or the person's /restart would. A liveness hole: the person's prompt is
    // refused there by admin start's gate (credits.cpp can_admin_start), while v1 holds an AI out of credits only for a
    // reset time still to come (src/server/supervisor.cpp:533-547).
    // Such a walk ends in ticks, as it did before row 3.8; it says so, and TLC still checks every record of it.
    if (faulty.empty() && commit_fault.empty()) {
        const SessionSnapshot* last = mgr->session("s1");
        const bool zero_reading =
            last->meter.has_value() && !zero_quota_window(last->config.harness, last->config.account_has_fallback,
                                                          last->meter->quota, last->config.model)
                                            .empty();
        const bool no_reset = last->credits.out() && last->credits.reset_at() == 0 && !has_fallback;
        const bool stuck = last->driver_down && last->open_turn == 0 && !last->wake_pending && last->queue.empty() &&
                           (no_reset || zero_reading);
        std::fprintf(stderr,
                     "app_drivers_walk: no step could take the failed commit in %zu records (open_turn %llu, alive %d, "
                     "down %d, credits out %d, reset at %llu, 0%% reading %d, wake pending %d, queue %zu, last op %s)%s\n",
                     trace.size(), static_cast<unsigned long long>(last->open_turn), last->driver_alive ? 1 : 0,
                     last->driver_down ? 1 : 0, last->credits.out() ? 1 : 0,
                     static_cast<unsigned long long>(last->credits.reset_at()), zero_reading ? 1 : 0,
                     last->wake_pending ? 1 : 0, last->queue.size(), trace.empty() ? "-" : trace.back().op.c_str(),
                     stuck ? ": stuck, nothing wakes this AI again" : "");
        if (!stuck || trace.size() < min_steps) return 1;
    }

    // A faulty walk that never reached its fault proves nothing, whatever TLC then says of its trace.
    if (!faulty.empty() && !fault_fired) {
        std::fprintf(stderr, "app_drivers_walk: --faulty-%s: the fault was never reached in %zu records\n",
                     faulty.c_str(), trace.size());
        return 1;
    }

    std::ofstream out(out_path);
    if (!out) return 1;
    out << "------------------------ MODULE AppDriversTraceData ------------------------\n"
        << "EXTENDS Naturals\n\nTrace == <<\n";
    for (std::size_t i = 0; i < trace.size(); ++i) {
        const auto& r = trace[i];
        out << "  [op |-> \"" << r.op << "\", s |-> \"s1\""
            << ", observed |-> " << tbool(r.observed)
            << ", val |-> " << tbool(r.val)
            << ", verified |-> " << tbool(r.verified)
            << ", canaryOk |-> " << tbool(r.canary_ok)
            << ", clock |-> " << r.clock
            << ", driverAlive |-> " << tbool(r.driver_alive)
            << ", openTurns |-> " << r.open_turns
            << ", children |-> " << r.children
            << ", stoppedChildren |-> " << tbool(r.stopped_children)
            << ", creditsOut |-> " << tbool(r.credits_out)
            << ", quotaZero |-> " << tbool(r.quota_zero)
            << ", hasFallback |-> " << tbool(r.has_fallback)
            << ", resetAt |-> " << r.reset_at
            << ", wakePending |-> " << tbool(r.wake_pending)
            << ", driverDown |-> " << tbool(r.driver_down)
            << ", returnOwed |-> " << r.return_owed
            << ", returnCarried |-> " << tbool(r.return_carried)
            << ", cliActive |-> " << r.cli_active
            << ", mcpWait |-> " << tbool(r.mcp_wait)
            << ", inFlightSteers |-> " << r.in_flight_steers
            << ", signInHeld |-> " << tbool(r.sign_in_held)
            << ", stopped |-> " << tbool(r.stopped)
            << ", wakesQueued |-> " << r.wakes_queued
            << ", openWake |-> " << tbool(r.open_wake)
            << ", via |-> \"" << r.via << "\""
            << ", storeOk |-> " << tbool(r.store_ok)
            << ", storedOpen |-> " << r.stored_open
            << ", storedSeq |-> " << r.stored_seq
            << ", storedOut |-> " << tbool(r.stored_out)
            << ", wrote |-> " << r.wrote
            << ", queueLen |-> " << r.queue_len << "]";
        if (i + 1 < trace.size()) out << ",";
        out << "\n";
    }
    out << ">>\n=============================================================================\n";
    out.close();

    std::printf("AppDriversTraceData: %zu records\n", trace.size());
    std::printf("records %zu\n", trace.size());
    std::printf("reader-limit crash steps %zu\n", reader_cuts);
    if (!commit_fault.empty()) std::printf("failed commit at %s\n", commit_fault.c_str());
    std::filesystem::remove_all(walk_home, home_ec);
    return 0;
}
