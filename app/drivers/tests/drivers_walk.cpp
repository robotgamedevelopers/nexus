// Seeded deterministic trace walk of Engine Layer A8 (DriverSessionManager, Credits, HarnessUpdaterEngine,
// MemoryLoader) over MemFs + MockProcessHost for TLC validation against app/drivers/models/AppDriversTrace.tla.
//
// Usage:
//   app_drivers_walk SEED STEPS OUT.tla [--faulty-KIND]

#include "sessions.h"

#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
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
    bool fault_overlap = false;
    bool fault_wake = false;
    bool fault_admin_zero = false;
    bool fault_cli = false;
    bool fault_lost_return = false;
    bool fault_dirty = false;
    std::uint64_t clock = 0;
    std::uint64_t open_turns = 0;
    std::uint64_t children = 0;
    bool credits_out = false;
    bool quota_zero = false;
    bool has_fallback = false;
    std::uint64_t reset_at = 0;
    bool wake_pending = false;
    bool driver_down = false;
    std::uint64_t return_owed = 0;
    std::uint64_t cli_active = 1;
    bool loaded_from_dirty = false;
    bool fault_cancel_preempt = false;
    bool fault_kill_child = false;
    bool fault_concurrent_steer = false;
    bool mcp_wait = false;
    bool concurrent_steer = false;
};

std::string tbool(bool b) { return b ? "TRUE" : "FALSE"; }

std::string make_usage_limit_json(Harness h, std::uint64_t turn, std::uint64_t reset_at, const char* msg) {
    if (h == Harness::Antigravity) {
        return std::string(R"({"jsonrpc":"2.0","error":{"code":-32029,"message":")") + msg +
               R"(","data":{"resetsAt":)" + std::to_string(reset_at) + "}}}";
    }
    proto::Error e;
    e.cause = msg;
    e.fix = "wait";
    e.turn = turn;
    e.code = proto::ErrorCode::UsageLimit;
    e.resets_at = reset_at;
    return proto::encode_driver_message(e);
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

    MockProcessHost host;
    DriverFaultToggles faults;
    if (faulty == "overlappingturns") faults.allow_overlapping_turns = true;
    if (faulty == "wakewhilethrottled") faults.wake_while_throttled = true;
    if (faulty == "adminstartzero") faults.allow_admin_start_zero_quota = true;
    if (faulty == "lostturnreturn") faults.drop_turn_return_on_crash = true;
    if (faulty == "staleinstructions") faults.allow_dirty_instructions = true;
    if (faulty == "cancelonpreempt") faults.send_cancel_on_person_preempt = true;
    if (faulty == "ignorekillsubagent") faults.ignore_manage_subagents_kill = true;
    if (faulty == "concurrentsteer") faults.unbounded_queue_steers = true;

    std::unique_ptr<DriverSessionManager> mgr;
    if (!DriverSessionManager::open(*store, host, "srv-guid-walk", "/srv", mgr, faults).is_ok()) return 1;

    SessionConfig cfg;
    cfg.session_id = "s1";
    cfg.ai_name = "emma";
    cfg.harness = Harness::Mock;
    cfg.account = "acct-main";
    cfg.binary = "/bin/mock-cli";
    cfg.account_home = "/srv/home";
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
    std::uint64_t cli_active = 1;
    bool dirty_tree = false;
    bool quota_zero = false;
    bool has_fallback = false;
    std::uint64_t open_turns_shadow = 0;
    bool durable_live_shadow = false;
    std::uint32_t children_shadow = 0;

    auto emit_state = [&](std::string op, bool val = false, bool ver = false, bool can = false,
                          bool f_ov = false, bool f_wk = false, bool f_az = false, bool f_cl = false,
                          bool f_lr = false, bool f_di = false, bool f_cp = false,
                          bool f_kc = false, bool f_cs = false) -> TraceStep {
        const SessionSnapshot* snap = mgr->session("s1");
        TraceStep ts;
        ts.op = std::move(op);
        ts.val = val;
        ts.verified = ver;
        ts.canary_ok = can;
        ts.fault_overlap = f_ov;
        ts.fault_wake = f_wk;
        ts.fault_admin_zero = f_az;
        ts.fault_cli = f_cl;
        ts.fault_lost_return = f_lr;
        ts.fault_dirty = f_di;
        ts.fault_cancel_preempt = f_cp;
        ts.fault_kill_child = f_kc;
        ts.fault_concurrent_steer = f_cs;
        ts.mcp_wait = snap->mcp_wait_active;
        ts.concurrent_steer = snap->concurrent_steer_sent;
        ts.clock = clock;
        ts.open_turns = (open_turns_shadow > 1) ? open_turns_shadow : (snap->open_turn != 0 ? 1 : 0);
        ts.children = snap->child_count;
        ts.credits_out = snap->credits.out();
        ts.quota_zero = quota_zero;
        ts.has_fallback = snap->config.account_has_fallback;
        ts.reset_at = snap->credits.reset_at();
        ts.wake_pending = snap->wake_pending;
        ts.driver_down = snap->driver_down;
        ts.return_owed = snap->return_owed;
        ts.cli_active = cli_active;
        ts.loaded_from_dirty = snap->loaded_from_dirty_tree;
        return ts;
    };

    std::vector<TraceStep> trace;
    trace.push_back(emit_state("init"));

    auto drain_and_switch = [&](bool want_fallback, Harness want_harness) -> bool {
        if (cfg.harness == want_harness && has_fallback == want_fallback) return false;
        if (open_turns_shadow == 1) {
            host.enqueue_stdout_all(make_done_ok_json(cfg.harness, mgr->session("s1")->open_turn));
            (void)mgr->poll_session("s1", 0, clock * 1000ULL);
            open_turns_shadow = 0;
            quota_zero = false;
            trace.push_back(emit_state("complete_ok"));
            return true;
        }
        if (children_shadow > 0) {
            const std::uint32_t old_c = children_shadow;
            --children_shadow;
            host.enqueue_stdout_all(
                make_child_msg_json(cfg.harness, children_shadow, old_c == 2 ? "sub-2" : "sub-1", false));
            (void)mgr->poll_session("s1", 0, clock * 1000ULL);
            trace.push_back(emit_state("finish_child"));
            return true;
        }
        if (mgr->session("s1")->driver_alive) {
            (void)mgr->handle_driver_crash("s1", "harness switch");
            durable_live_shadow = false;
            trace.push_back(emit_state("crash"));
            return true;
        }
        has_fallback = want_fallback;
        cfg.account_has_fallback = want_fallback;
        cfg.harness = want_harness;
        (void)mgr->create_or_update_session(cfg);
        trace.push_back(emit_state("fallback", want_fallback));
        return true;
    };

    bool fault_fired = false;
    for (std::uint64_t step = 0; trace.size() < min_steps + 40 && step < 1200; ++step) {
        const SessionSnapshot* snap = mgr->session("s1");
        const bool is_held = snap->credits.out() && snap->credits.reset_at() > clock && !has_fallback;

        // Deterministic fault trigger past halfway point so clean prefix + violation trace are captured cleanly.
        if (!faulty.empty() && !fault_fired && trace.size() >= min_steps) {
            if (faulty == "overlappingturns") {
                if (open_turns_shadow == 0 && !snap->driver_down) {
                    if (mgr->submit_prompt("s1", "t1").is_ok()) {
                        open_turns_shadow = 1;
                        durable_live_shadow = true;
                        trace.push_back(emit_state("open"));
                    }
                    continue;
                }
                if (open_turns_shadow == 1 && !snap->driver_down) {
                    if (mgr->submit_prompt("s1", "overlap").is_ok()) {
                        open_turns_shadow = 2;
                        fault_fired = true;
                        trace.push_back(emit_state("open", false, false, false, true));
                        break;
                    }
                }
            } else if (faulty == "wakewhilethrottled") {
                if (drain_and_switch(false, Harness::Mock)) continue;
                if (snap->driver_down && (!quota_zero || has_fallback) && !snap->credits.out()) {
                    if (mgr->admin_start("s1", true, clock * 1000ULL).is_ok()) {
                        trace.push_back(emit_state("admin_start"));
                        continue;
                    }
                }
                if (!snap->credits.out() && open_turns_shadow == 0 && !snap->driver_down) {
                    if (mgr->submit_prompt("s1", "pre-limit").is_ok()) {
                        open_turns_shadow = 1;
                        durable_live_shadow = true;
                        trace.push_back(emit_state("open"));
                        continue;
                    }
                }
                if (open_turns_shadow == 1 && !has_fallback) {
                    host.enqueue_stdout_all(make_usage_limit_json(cfg.harness, 1, clock + 1, "limit"));
                    (void)mgr->poll_session("s1", 0, clock * 1000ULL);
                    open_turns_shadow = 0;
                    quota_zero = true;
                    trace.push_back(emit_state("quota_limit"));
                    continue;
                }
                if (is_held && snap->wake_pending && open_turns_shadow == 0) {
                    if (mgr->send_automated_wake("s1", "illegal-early-wake", clock * 1000ULL).is_ok()) {
                        open_turns_shadow = 1;
                        fault_fired = true;
                        trace.push_back(emit_state("wake", false, false, false, false, true));
                        break;
                    }
                }
            } else if (faulty == "adminstartzero") {
                if (drain_and_switch(false, Harness::Mock)) continue;
                if (snap->driver_down && !quota_zero && !snap->credits.out()) {
                    if (mgr->admin_start("s1", true, clock * 1000ULL).is_ok()) {
                        trace.push_back(emit_state("admin_start"));
                        continue;
                    }
                }
                if (!snap->driver_down && open_turns_shadow == 0) {
                    if (mgr->submit_prompt("s1", "pre-zero").is_ok()) {
                        open_turns_shadow = 1;
                        durable_live_shadow = true;
                        trace.push_back(emit_state("open"));
                        continue;
                    }
                }
                if (open_turns_shadow == 1 && !has_fallback) {
                    host.enqueue_stdout_all(make_usage_limit_json(cfg.harness, 1, clock + 1, "0% quota"));
                    (void)mgr->poll_session("s1", 0, clock * 1000ULL);
                    open_turns_shadow = 0;
                    quota_zero = true;
                    trace.push_back(emit_state("quota_limit"));
                    continue;
                }
                if (snap->driver_down && quota_zero && !has_fallback) {
                    if (mgr->admin_start("s1", true, clock * 1000ULL).is_ok()) {
                        fault_fired = true;
                        trace.push_back(emit_state("admin_start", false, false, false, false, false, true));
                        break;
                    }
                }
            } else if (faulty == "unverifiedcli") {
                if (open_turns_shadow == 1) {
                    host.enqueue_stdout_all(make_done_ok_json(cfg.harness, 1));
                    (void)mgr->poll_session("s1", 0, clock * 1000ULL);
                    open_turns_shadow = 0;
                    quota_zero = false;
                    trace.push_back(emit_state("complete_ok"));
                    continue;
                }
                if (cli_active == 1 && open_turns_shadow == 0) {
                    // Simulate faulty promotion of unsigned/classic-only binary into slot 2!
                    cli_active = 2;
                    fault_fired = true;
                    trace.push_back(emit_state("try_cli", false, false, true, false, false, false, true));
                    break;
                }
            } else if (faulty == "lostturnreturn") {
                if (open_turns_shadow == 0 && !snap->driver_down) {
                    if (mgr->submit_prompt("s1", "before-crash").is_ok()) {
                        open_turns_shadow = 1;
                        durable_live_shadow = true;
                        trace.push_back(emit_state("open"));
                        continue;
                    }
                }
                if (durable_live_shadow) {
                    (void)mgr->handle_driver_crash("s1", "abrupt crash");
                    durable_live_shadow = false;
                    open_turns_shadow = 0;
                    children_shadow = 0;
                    fault_fired = true;
                    trace.push_back(emit_state("crash", false, false, false, false, false, false, false, true));
                    break;
                }
            } else if (faulty == "staleinstructions") {
                if (!dirty_tree) {
                    dirty_tree = true;
                    (void)mgr->test_load_dirty_instructions("s1", "UNCOMMITTED DIRTY AGENTS.md");
                    fault_fired = true;
                    trace.push_back(emit_state("dirty", false, false, false, false, false, false, false, false, true));
                    break;
                }
            } else if (faulty == "cancelonpreempt") {
                if (drain_and_switch(true, Harness::Antigravity)) continue;
                {
                    if (open_turns_shadow == 0 && !snap->driver_down) {
                        if (mgr->submit_prompt("s1", "peer-turn", nullptr, true).is_ok()) {
                            open_turns_shadow = 1;
                            durable_live_shadow = true;
                            trace.push_back(emit_state("open"));
                            continue;
                        }
                    }
                    if (open_turns_shadow == 1 && !snap->mcp_wait_active) {
                        host.enqueue_stdout_all(make_mcp_call_json("mcp-f", "nexus_bus_status"));
                        (void)mgr->poll_session("s1", 0, clock * 1000ULL);
                        trace.push_back(emit_state("begin_mcp"));
                        continue;
                    }
                    if (open_turns_shadow == 1 && snap->mcp_wait_active) {
                        std::string yield_note;
                        if (mgr->steer_open_turn("s1", "live user steer", true, &yield_note).is_ok()) {
                            children_shadow = 0;
                            fault_fired = true;
                            trace.push_back(emit_state("preempt_mcp", false, false, false, false, false, false, false, false, false, true));
                            break;
                        }
                    }
                }
            } else if (faulty == "ignorekillsubagent") {
                if (drain_and_switch(true, Harness::Antigravity)) continue;
                if (open_turns_shadow == 0 && !snap->driver_down) {
                    if (mgr->submit_prompt("s1", "spawn-worker", nullptr, false).is_ok()) {
                        open_turns_shadow = 1;
                        durable_live_shadow = true;
                        trace.push_back(emit_state("open"));
                        continue;
                    }
                }
                if (open_turns_shadow == 1 && children_shadow == 0) {
                    children_shadow = 1;
                    host.enqueue_stdout_all(make_agy_invoke_subagent_json("inv-f1", "Worker 1"));
                    (void)mgr->poll_session("s1", 0, clock * 1000ULL);
                    trace.push_back(emit_state("spawn_child"));
                    continue;
                }
                if (open_turns_shadow == 1 && children_shadow == 1) {
                    host.enqueue_stdout_all(make_agy_kill_subagent_json("kill-f1", "conv-uuid-f1"));
                    (void)mgr->poll_session("s1", 0, clock * 1000ULL);
                    fault_fired = true;
                    trace.push_back(emit_state("kill_child", false, false, false, false, false, false, false, false, false, false, true, false));
                    break;
                }
            } else if (faulty == "concurrentsteer") {
                if (drain_and_switch(true, Harness::Antigravity)) continue;
                if (open_turns_shadow == 0 && !snap->driver_down) {
                    if (mgr->submit_prompt("s1", "p0-active", nullptr, false).is_ok()) {
                        open_turns_shadow = 1;
                        durable_live_shadow = true;
                        trace.push_back(emit_state("open"));
                        continue;
                    }
                }
                if (open_turns_shadow == 1) {
                    (void)mgr->steer_open_turn("s1", "s1-back-to-back", true, nullptr, clock * 1000ULL);
                    (void)mgr->steer_open_turn("s1", "s2-back-to-back", true, nullptr, clock * 1000ULL);
                    fault_fired = true;
                    trace.push_back(emit_state("steer_fifo", false, false, false, false, false, false, false, false, false, false, false, true));
                    break;
                }
            }
        }

        const std::uint32_t c = next_rand() % 100u;
        if (c < 18 && open_turns_shadow == 0 && !snap->driver_down) {
            if (mgr->submit_prompt("s1", "work-" + std::to_string(trace.size())).is_ok()) {
                open_turns_shadow = 1;
                durable_live_shadow = true;
                trace.push_back(emit_state("open"));
            }
        } else if (c < 36 && open_turns_shadow == 1) {
            host.enqueue_stdout_all(make_done_ok_json(cfg.harness, snap->open_turn));
            (void)mgr->poll_session("s1", 0, clock * 1000ULL);
            open_turns_shadow = 0;
            quota_zero = false;
            trace.push_back(emit_state("complete_ok"));
        } else if (c < 46 && open_turns_shadow == 1 && !snap->credits.out()) {
            host.enqueue_stdout_all(make_usage_limit_json(cfg.harness, snap->open_turn, clock + 1, "usage limit"));
            (void)mgr->poll_session("s1", 0, clock * 1000ULL);
            open_turns_shadow = 0;
            quota_zero = true;
            trace.push_back(emit_state("quota_limit"));
        } else if (c < 58 && snap->wake_pending && open_turns_shadow == 0 && !is_held) {
            if (mgr->send_automated_wake("s1", "wake", clock * 1000ULL).is_ok()) {
                open_turns_shadow = 1;
                durable_live_shadow = true;
                trace.push_back(emit_state("wake"));
            }
        } else if (c < 66 && snap->driver_down && (!quota_zero || has_fallback) && !snap->credits.out()) {
            if (mgr->admin_start("s1", true, clock * 1000ULL).is_ok()) {
                trace.push_back(emit_state("admin_start"));
            }
        } else if (c < 71 && snap->driver_alive && children_shadow < 2) {
            ++children_shadow;
            host.enqueue_stdout_all(
                make_child_msg_json(cfg.harness, children_shadow, children_shadow == 1 ? "sub-1" : "sub-2", true));
            (void)mgr->poll_session("s1", 0, clock * 1000ULL);
            trace.push_back(emit_state("spawn_child"));
        } else if (c < 76 && children_shadow > 0) {
            const std::uint32_t old_children = children_shadow;
            --children_shadow;
            host.enqueue_stdout_all(
                make_child_msg_json(cfg.harness, children_shadow, old_children == 2 ? "sub-2" : "sub-1", false));
            (void)mgr->poll_session("s1", 0, clock * 1000ULL);
            trace.push_back(emit_state("finish_child"));
        } else if (c < 79 && cfg.harness == Harness::Antigravity && open_turns_shadow == 1 && !snap->mcp_wait_active) {
            host.enqueue_stdout_all(make_mcp_call_json("mcp-1", "nexus_bus_status"));
            (void)mgr->poll_session("s1", 0, clock * 1000ULL);
            trace.push_back(emit_state("begin_mcp"));
        } else if (c < 81 && cfg.harness == Harness::Antigravity && open_turns_shadow == 1 && snap->mcp_wait_active && faulty != "cancelonpreempt") {
            std::string yield_note;
            if (mgr->steer_open_turn("s1", "live user check", true, &yield_note, clock * 1000ULL).is_ok()) {
                trace.push_back(emit_state("preempt_mcp"));
            }
        } else if (c < 83 && cfg.harness == Harness::Antigravity && open_turns_shadow == 1 && !snap->mcp_wait_active && faulty != "concurrentsteer") {
            if (mgr->steer_open_turn("s1", "s1-queued", true, nullptr, clock * 1000ULL).is_ok() &&
                mgr->steer_open_turn("s1", "s2-queued", true, nullptr, clock * 1000ULL).is_ok()) {
                trace.push_back(emit_state("steer_fifo"));
            }
        } else if (c < 86 && durable_live_shadow && faulty.empty()) {
            (void)mgr->handle_driver_crash("s1", "simulated crash");
            durable_live_shadow = false;
            open_turns_shadow = 0;
            children_shadow = 0;
            trace.push_back(emit_state("crash"));
        } else if (c < 90 && open_turns_shadow == 0 && children_shadow == 0 && !snap->driver_alive) {
            has_fallback = !has_fallback;
            cfg.account_has_fallback = has_fallback;
            cfg.harness = has_fallback ? Harness::Antigravity : Harness::Mock;
            (void)mgr->create_or_update_session(cfg);
            trace.push_back(emit_state("fallback", has_fallback));
        } else if (c < 94 && !dirty_tree && faulty.empty()) {
            dirty_tree = true;
            trace.push_back(emit_state("dirty"));
        } else if (c < 97 && cli_active == 1 && open_turns_shadow == 0 && faulty != "unverifiedcli") {
            const bool canary_ok = (next_rand() % 2u == 0);
            static int next_patch = 1; const std::string cand_ver = "1." + std::to_string(next_patch++) + ".0";
            Bytes fake_bin{1, 2, 3, 4};
            SignedReleaseManifest mf;
            (void)sign_release_manifest("mock", cand_ver, "linux-x64", ByteSpan(fake_bin), ed_sk, ByteSpan(pq_sk), mf);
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
                cli_active = 2;
                trace.push_back(emit_state("try_cli", false, true, true));
            } else if (ures.end == UpdateResult::End::RolledBack) {
                // Keeps BrokenOnce refused; next_patch tries next version cleanly.
                trace.push_back(emit_state("try_cli", false, true, false));
            }
        } else {
            ++clock;
            trace.push_back(emit_state("tick"));
        }
        if (faulty.empty() && trace.size() >= min_steps) {
            break;
        }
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
            << ", faultOverlap |-> " << tbool(r.fault_overlap)
            << ", faultWake |-> " << tbool(r.fault_wake)
            << ", faultAdminZero |-> " << tbool(r.fault_admin_zero)
            << ", faultCli |-> " << tbool(r.fault_cli)
            << ", faultLostReturn |-> " << tbool(r.fault_lost_return)
            << ", faultDirty |-> " << tbool(r.fault_dirty)
            << ", faultCancelPreempt |-> " << tbool(r.fault_cancel_preempt)
            << ", faultKillChild |-> " << tbool(r.fault_kill_child)
            << ", faultConcurrentSteer |-> " << tbool(r.fault_concurrent_steer)
            << ", clock |-> " << r.clock
            << ", openTurns |-> " << r.open_turns
            << ", children |-> " << r.children
            << ", creditsOut |-> " << tbool(r.credits_out)
            << ", quotaZero |-> " << tbool(r.quota_zero)
            << ", hasFallback |-> " << tbool(r.has_fallback)
            << ", resetAt |-> " << r.reset_at
            << ", wakePending |-> " << tbool(r.wake_pending)
            << ", driverDown |-> " << tbool(r.driver_down)
            << ", returnOwed |-> " << r.return_owed
            << ", cliActive |-> " << r.cli_active
            << ", loadedFromDirty |-> " << tbool(r.loaded_from_dirty)
            << ", mcpWait |-> " << tbool(r.mcp_wait)
            << ", concurrentSteer |-> " << tbool(r.concurrent_steer) << "]";
        if (i + 1 < trace.size()) out << ",";
        out << "\n";
    }
    out << ">>\n=============================================================================\n";
    out.close();

    std::printf("AppDriversTraceData: %zu records\n", trace.size());
    std::printf("records %zu\n", trace.size());
    return 0;
}
