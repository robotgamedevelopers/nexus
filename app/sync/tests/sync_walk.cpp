#include "wire.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <random>
#include <string>
#include <vector>

namespace sync_ns = nexus::app::sync;
namespace store_ns = nexus::app::store;

namespace {

class Rng {
public:
    explicit Rng(std::uint32_t seed) : eng_(seed) {}
    unsigned below(unsigned n) { return static_cast<unsigned>(eng_() % n); }
private:
    std::mt19937 eng_;
};

store_ns::Bytes bytes_of(const std::string& s) { return store_ns::Bytes(s.begin(), s.end()); }

bool verify_replica_matches(store_ns::Store& store, const sync_ns::WindowSync& win) {
    // Caught up: anything after applied_seq touches only the dedup kind, which is never streamed.
    if (win.applied_seq() > store.seq()) return false;
    if (win.applied_seq() < store.seq()) {
        std::vector<store_ns::WatchEvent> evs;
        if (store.poll_watches(win.applied_seq(), evs).is_ok()) {
            for (const auto& ev : evs) {
                if (ev.kind != sync_ns::kSyncDedupKind) return false;
            }
        }
    }
    // Assert internal dedup state NEVER leaks into the window's replica or advertised kinds.
    if (!win.list(sync_ns::kSyncDedupKind).empty()) return false;
    if (win.kinds().count(sync_ns::kSyncDedupKind) > 0) return false;
    for (const auto& [kind, sv] : store.disk_kinds()) {
        (void)sv;
        if (kind == sync_ns::kSyncDedupKind) {
            if (!win.list(kind).empty() || win.kinds().count(kind) > 0) return false;
            continue;
        }
        auto expected = store.list(kind);
        auto got = win.list(kind);
        if (expected.size() != got.size()) return false;
        for (std::size_t i = 0; i < expected.size(); ++i) {
            if (expected[i].kind != got[i].kind || expected[i].key != got[i].key ||
                expected[i].version != got[i].version || expected[i].value != got[i].value) {
                return false;
            }
        }
    }
    return true;
}

bool write_trace(const std::string& path, const std::string& mod_name, const std::vector<std::string>& records) {
    std::FILE* f = std::fopen(path.c_str(), "wb");
    if (!f) return false;
    std::fprintf(f, "---- MODULE %s ----\nEXTENDS Sequences, Integers\nTrace == <<\n", mod_name.c_str());
    for (std::size_t i = 0; i < records.size(); ++i) {
        std::fprintf(f, "  %s%s\n", records[i].c_str(), (i + 1 < records.size()) ? "," : "");
    }
    std::fprintf(f, ">>\n====\n");
    bool ok = std::fclose(f) == 0;
    std::printf("records %zu\n", records.empty() ? 0 : records.size() - 1);
    return ok;
}

int run_cursor_walk(std::uint32_t seed, int steps, const std::string& out_path, const std::string& faulty) {
    bool faulty_pending_grey = faulty == "pendinggrey";
    if (!faulty.empty() && !faulty_pending_grey) return 2;

    Rng rng(seed);
    store_ns::MemFs fs;
    std::unique_ptr<store_ns::Store> store;
    if (!store_ns::Store::open(fs, "cursor-walk", store_ns::OpenOptions{}, store).is_ok()) return 1;

    auto engine = std::make_unique<sync_ns::SessionCursorEngine>(*store);
    if (!engine->open(false).is_ok()) return 1;
    if (!engine->register_session("stella", 1, true).is_ok()) return 1;
    if (!engine->register_session("stella", 2, false).is_ok()) return 1;

    sync_ns::MemoryChannelPair channels;
    auto srv = std::make_unique<sync_ns::ServerSync>(*store, channels.server_side());
    if (!srv->start().is_ok()) return 1;
    auto win = std::make_unique<sync_ns::WindowSync>(channels.window_side());

    auto pump = [&]() -> bool {
        for (int i = 0; i < 6; ++i) {
            if (!win->tick().is_ok()) return false;
            if (!srv->tick().is_ok()) return false;
            if (!win->tick().is_ok()) return false;
        }
        return true;
    };

    sync_ns::SessionActivityInputs s1{};
    s1.session_id = 1;
    s1.ai = "stella";

    bool sec_open = true;
    int self_wake_target = 0;  // 0=none, 1=primary(0), 2=secondary(2)
    bool wake_retry = false;
    int own_target = 0;        // 0=none, 1=primary(0), 2=secondary(2)
    int ssh_stage = 0;         // 0=none, 1=running, 2=uncollected
    bool link_drop = false;

    std::vector<std::string> records;
    auto emit_cursor = [&](const std::string& op, bool force_fault_grey = false) -> bool {
        if (!link_drop && !pump()) return false;
        const bool broken = s1.held || s1.broken_config || s1.crashed || s1.turn_errored || s1.model_limit_pending;
        const bool live_work = s1.open_turn || s1.harness_busy || s1.child_agents > 0;
        const bool trying = live_work || (!broken && (s1.driver_starting || (s1.recovery_owed && !s1.credits_out) ||
                             s1.queued_prompts || s1.queued_continuations || s1.queued_wakeable_bus));
        const bool pending = trying || s1.driver_starting || (s1.recovery_owed && !s1.credits_out) ||
                             s1.queued_prompts || s1.queued_continuations || s1.queued_wakeable_bus ||
                             (self_wake_target == 1 || (self_wake_target == 2 && !sec_open)) || wake_retry ||
                             (own_target == 1 || (own_target == 2 && !sec_open)) || ssh_stage != 0 ||
                             !s1.goal.empty();
        sync_ns::Activity act = force_fault_grey ? sync_ns::Activity::Idle : engine->activity_for(1);
        sync_ns::CursorLook srv_look = sync_ns::cursor_look(
            sync_ns::with_credits(sync_ns::cursor_from(sync_ns::LinkPhase::Connected, 0, &act), s1.credits_out));
        sync_ns::CursorState win_cs = force_fault_grey
            ? sync_ns::CursorState::Idle
            : sync_ns::replicated_cursor_of(*win, 1, link_drop ? sync_ns::LinkPhase::Failed : sync_ns::LinkPhase::Connected,
                                            link_drop ? sync_ns::kQuietMs : 50);
        sync_ns::CursorLook win_look = sync_ns::cursor_look(win_cs);
        auto bstr = [](bool b) { return b ? "TRUE" : "FALSE"; };
        records.push_back(
            "[op |-> \"" + op + "\", pending |-> " + bstr(pending) + ", trying |-> " + bstr(trying) +
            ", broken |-> " + bstr(broken) +
            ", liveWork |-> " + bstr(live_work) + ", credits |-> " + bstr(s1.credits_out) +
            ", linkLost |-> " + bstr(link_drop) + ", eagerLoaded |-> " + bstr(engine->eager_notes_loaded()) +
            ", closedOpen |-> " + bstr(!sec_open && engine->is_open(2)) +
            ", primaryOpen |-> " + bstr(engine->is_open(engine->primary_of("stella"))) +
            ", act |-> \"" + sync_ns::activity_name(act) + "\", srvLook |-> \"" +
            sync_ns::cursor_look_name(srv_look) + "\", winLook |-> \"" + sync_ns::cursor_look_name(win_look) + "\"]");
        return true;
    };

    if (!emit_cursor("start")) return 1;

    for (int s = 0; s < steps; ++s) {
        if (faulty_pending_grey && s == 0) {
            self_wake_target = 1;
            if (!engine->schedule_wake({"wk-fault", "stella", "stella", 0, 0, false, false}).is_ok()) return 1;
            if (!emit_cursor("wake", true)) return 1;
            break;
        }
        unsigned act = rng.below(13);
        if (act < 3) {
            unsigned field = rng.below(9);
            if (field == 0) s1.open_turn = !s1.open_turn;
            else if (field == 1) s1.driver_starting = !s1.driver_starting;
            else if (field == 2) s1.recovery_owed = !s1.recovery_owed;
            else if (field == 3) s1.harness_busy = !s1.harness_busy;
            else if (field == 4) s1.child_agents = s1.child_agents ? 0u : 2u;
            else if (field == 5) s1.queued_prompts = !s1.queued_prompts;
            else if (field == 6) s1.queued_continuations = !s1.queued_continuations;
            else if (field == 7) s1.queued_wakeable_bus = !s1.queued_wakeable_bus;
            else s1.goal = s1.goal.empty() ? "benchmark-run" : "";
            if (!engine->set_session_state(s1).is_ok()) return 1;
            if (!emit_cursor("state")) return 1;
        } else if (act == 3) {
            self_wake_target = (self_wake_target + 1) % 3;
            if (self_wake_target == 0) {
                if (!engine->mark_wake_delivered("wk-1").is_ok()) return 1;
                wake_retry = false;
            } else {
                std::uint64_t ts = (self_wake_target == 1) ? 0u : 2u;
                if (!engine->schedule_wake({"wk-1", "stella", "stella", ts, 0, wake_retry, false}).is_ok()) return 1;
            }
            if (!emit_cursor("wake")) return 1;
        } else if (act == 4) {
            if (self_wake_target == 0) {
                if (!engine->schedule_wake({"wk-retry", "emma", "stella", 0, 1000, !wake_retry, wake_retry}).is_ok()) return 1;
                wake_retry = !wake_retry;
            } else {
                wake_retry = !wake_retry;
                if (!engine->set_wake_retry("wk-1", wake_retry).is_ok()) return 1;
            }
            if (!emit_cursor("retry")) return 1;
        } else if (act == 5) {
            own_target = (own_target + 1) % 3;
            if (own_target == 0) {
                if (!engine->release_ownership("own-1").is_ok()) return 1;
                if (!emit_cursor("own_release")) return 1;
            } else {
                std::uint64_t ts = (own_target == 1) ? 0u : 2u;
                if (!engine->declare_ownership({"own-1", "stella", ts, "inky-bench", false}).is_ok()) return 1;
                if (!emit_cursor("own_declare")) return 1;
            }
        } else if (act == 6) {
            ssh_stage = (ssh_stage + 1) % 3;
            if (ssh_stage == 1) {
                if (!engine->start_ssh_job({"ssh-1", 1, false, false}).is_ok()) return 1;
                if (!emit_cursor("ssh_start")) return 1;
            } else if (ssh_stage == 2) {
                if (!engine->finish_ssh_job("ssh-1").is_ok()) return 1;
                if (!emit_cursor("ssh_finish")) return 1;
            } else {
                if (!engine->collect_ssh_job("ssh-1").is_ok()) return 1;
                if (!emit_cursor("ssh_collect")) return 1;
            }
        } else if (act == 7 && sec_open) {
            sec_open = false;
            if (!engine->close_session(2).is_ok()) return 1;
            if (!emit_cursor("close_sec")) return 1;
            // A driver report for session 2 that arrives after the close: refused, never a reopen.
            sync_ns::SessionActivityInputs late{};
            late.session_id = 2;
            late.ai = "stella";
            late.open_turn = true;
            if (engine->set_session_state(late).is_ok()) return 1;
            if (!emit_cursor("late_update")) return 1;
        } else if (act == 7) {
            // The explicit open (register_session) is the only way back.
            sec_open = true;
            if (!engine->register_session("stella", 2, false).is_ok()) return 1;
            if (!emit_cursor("open_sec")) return 1;
        } else if (act == 8) {
            s1.crashed = !s1.crashed;
            if (!engine->set_session_state(s1).is_ok()) return 1;
            if (!emit_cursor("fault")) return 1;
        } else if (act == 9) {
            s1.credits_out = !s1.credits_out;
            if (!engine->set_session_state(s1).is_ok()) return 1;
            if (!emit_cursor("credits")) return 1;
        } else if (act == 10) {
            link_drop = !link_drop;
            channels.set_outage(link_drop);
            if (!emit_cursor("link")) return 1;
        } else if (act == 11) {
            // Restart server & reopen durable engine state eagerly (zeroing transient process fields).
            s1.open_turn = false;
            s1.driver_starting = false;
            s1.harness_busy = false;
            s1.child_agents = 0;
            s1.turn_errored = false;
            s1.crashed = false;
            srv->stop();
            engine = std::make_unique<sync_ns::SessionCursorEngine>(*store);
            if (!engine->open(true).is_ok()) return 1;
            srv = std::make_unique<sync_ns::ServerSync>(*store, channels.server_side());
            if (!srv->start().is_ok()) return 1;
            win->on_link_reconnected();
            if (!emit_cursor("restart")) return 1;
        } else {
            store_ns::Bytes eng_ho, srv_ho, win_ho;
            if (!engine->save_handover(eng_ho).is_ok() || !srv->save_handover(srv_ho).is_ok() ||
                !win->save_handover(win_ho).is_ok()) return 1;
            srv->stop();
            engine = std::make_unique<sync_ns::SessionCursorEngine>(*store);
            if (!engine->restore_handover(eng_ho).is_ok()) return 1;
            srv = std::make_unique<sync_ns::ServerSync>(*store, channels.server_side());
            if (!srv->restore_handover(srv_ho).is_ok() || !srv->start().is_ok()) return 1;
            win = std::make_unique<sync_ns::WindowSync>(channels.window_side());
            if (!win->restore_handover(win_ho).is_ok()) return 1;
            if (!emit_cursor("handover")) return 1;
        }
    }

    return write_trace(out_path, "AppSyncCursorTraceData", records) ? 0 : 1;
}

}  // namespace

struct WalkEvents {
    std::uint64_t send_hello = 0;
    std::uint64_t apply_snap = 0;
    std::uint64_t apply_delta = 0;
    std::uint64_t refuse_oo = 0;
    std::vector<std::uint64_t> exec_cmds;
    std::vector<std::uint64_t> dedup_cmds;
    std::vector<std::uint64_t> failed_cmds;
    bool record_cmds = true;
};

class WalkObserver final : public sync_ns::SyncObserver {
public:
    explicit WalkObserver(WalkEvents& ev) : ev_(ev) {}
    void on_step(const sync_ns::SyncEvent& e) override {
        switch (e.step) {
            case sync_ns::SyncStep::SendHello: ++ev_.send_hello; break;
            case sync_ns::SyncStep::ApplySnapshot: ++ev_.apply_snap; break;
            case sync_ns::SyncStep::ApplyDelta: ++ev_.apply_delta; break;
            case sync_ns::SyncStep::RefuseOutOfOrder: ++ev_.refuse_oo; break;
            case sync_ns::SyncStep::ExecCmd:
                if (ev_.record_cmds) ev_.exec_cmds.push_back(e.cmd_seq);
                break;
            case sync_ns::SyncStep::DedupCmd:
                if (ev_.record_cmds) ev_.dedup_cmds.push_back(e.cmd_seq);
                break;
            case sync_ns::SyncStep::SendCmd:
            case sync_ns::SyncStep::SaveHandover:
            case sync_ns::SyncStep::RestoreHandover:
            case sync_ns::SyncStep::VersionRefused:
            case sync_ns::SyncStep::SyncBlob:
                break;
        }
    }
private:
    WalkEvents& ev_;
};

int main(int argc, char** argv) {
    if (argc < 4) return 2;
    std::uint32_t seed = static_cast<std::uint32_t>(std::strtoul(argv[1], nullptr, 10));
    int steps = std::atoi(argv[2]);
    std::string out_path = argv[3];
    bool cursor_mode = false;
    std::string faulty;
    for (int i = 4; i < argc; ++i) {
        if (std::strcmp(argv[i], "--cursor") == 0) cursor_mode = true;
        else if (std::strncmp(argv[i], "--faulty-", 9) == 0) faulty = argv[i] + 9;
        else return 2;
    }
    if (cursor_mode) return run_cursor_walk(seed, steps, out_path, faulty);

    const bool faulty_dup = faulty == "dupcmd";
    const bool faulty_wedge = faulty == "wedge";
    const bool faulty_oo = faulty == "outoforder";
    const bool faulty_lostho = faulty == "losthandover";
    if (!faulty.empty() && !faulty_dup && !faulty_wedge && !faulty_oo && !faulty_lostho) return 2;

    Rng rng(seed);
    store_ns::MemFs fs;
    store_ns::OpenOptions s_opt;
    s_opt.max_history_entries = 6;
    std::unique_ptr<store_ns::Store> store;
    if (!store_ns::Store::open(fs, "walk", s_opt, store).is_ok()) return 1;

    WalkEvents ev;
    WalkObserver obs(ev);
    sync_ns::MemoryChannelPair channels;
    sync_ns::ServerOptions srv_opt;
    srv_opt.max_chunk_bytes = 256;
    srv_opt.observer = &obs;

    bool fail_next = false;
    auto make_tx_handler = [&]() {
        return [&](const sync_ns::SyncCommand& cmd, store_ns::Transaction& tx, sync_ns::CommandResult& res) {
            res.cmd_seq = cmd.cmd_seq;
            auto status = tx.put("cmds", "cmd", cmd.payload);
            if (!status.is_ok()) return status;
            if (fail_next) {
                fail_next = false;
                if (ev.record_cmds) ev.failed_cmds.push_back(cmd.cmd_seq);
                return store_ns::Status::failed("walk: injected handler failure");
            }
            res.accepted = true;
            res.code = 0u;
            return store_ns::Status::ok();
        };
    };
    auto server = std::make_unique<sync_ns::ServerSync>(*store, channels.server_side(), srv_opt);
    server->set_command_handler(make_tx_handler());
    if (!server->start().is_ok()) return 1;

    sync_ns::WindowOptions win_opt;
    win_opt.client_id = "w-walk";
    win_opt.observer = &obs;
    auto win_opt_other = [&](int s) {
        sync_ns::WindowOptions o;
        o.client_id = win_opt.client_id;
        o.client_epoch = 0x5000u + static_cast<std::uint64_t>(s);
        return o;
    };
    auto win = std::make_unique<sync_ns::WindowSync>(channels.window_side(), win_opt);

    std::uint64_t ver_refused = 0;
    std::uint64_t oo_prior = 0;
    std::uint64_t failed_acks = 0, oo_acks = 0, phantom_acks = 0;
    std::uint64_t fake_oo = 0;
    std::vector<std::uint64_t> exec_per_cmd;

    std::vector<std::pair<std::uint64_t, std::string>> committed_vis_log;
    std::vector<std::uint64_t> local_delta_wire;
    std::uint64_t prev_store_seq = 0;
    std::uint64_t prev_floor = 1;
    std::uint64_t prev_win_applied = 0;
    bool did_snap_catchup = false;
    bool local_win_needs_hello = true;
    std::size_t local_win_unsent = 0;
    bool hello_on_wire = false;
    bool state_held = false;
    bool local_srv_known_hello = false;
    bool server_on_other_epoch = false;
    std::uint64_t local_srv_drained = 0;
    std::uint64_t local_srv_durable_last = 0;

    auto key_ver = [](const std::optional<store_ns::Record>& r) -> std::uint64_t {
        return r.has_value() ? r->version : 0u;
    };
    auto store_map_str = [&]() -> std::string {
        return "[k0 |-> " + std::to_string(key_ver(store->get("cards", "k0"))) +
               ", k1 |-> " + std::to_string(key_ver(store->get("cards", "k1"))) +
               ", k2 |-> " + std::to_string(key_ver(store->get("cards", "k2"))) +
               ", k3 |-> " + std::to_string(key_ver(store->get("cards", "k3"))) +
               ", cmd |-> " + std::to_string(key_ver(store->get("cmds", "cmd"))) + "]";
    };
    auto win_map_str = [&](bool force_zero = false) -> std::string {
        if (force_zero) return "[k0 |-> 0, k1 |-> 0, k2 |-> 0, k3 |-> 0, cmd |-> 0]";
        return "[k0 |-> " + std::to_string(key_ver(win->get("cards", "k0"))) +
               ", k1 |-> " + std::to_string(key_ver(win->get("cards", "k1"))) +
               ", k2 |-> " + std::to_string(key_ver(win->get("cards", "k2"))) +
               ", k3 |-> " + std::to_string(key_ver(win->get("cards", "k3"))) +
               ", cmd |-> " + std::to_string(key_ver(win->get("cmds", "cmd"))) + "]";
    };
    auto exec_seq_str = [&]() -> std::string {
        std::string s = "<<";
        for (std::size_t i = 0; i < exec_per_cmd.size(); ++i) {
            if (i > 0) s += ", ";
            s += std::to_string(exec_per_cmd[i]);
        }
        s += ">>";
        return s;
    };

    std::vector<std::string> records;
    auto emit = [&](const std::string& op, bool observed = true, const std::string& k = "k0",
                    std::uint64_t seq = 0, std::uint64_t c = 0, std::uint64_t wm_override = 0,
                    bool use_wm_override = false, std::uint64_t force_win_applied = 0,
                    bool use_force_win_applied = false, bool force_zero_win = false,
                    std::size_t force_pending = 0, bool use_force_pending = false) {
        const std::uint64_t wm = use_wm_override ? wm_override : win->acked_command_watermark();
        const std::size_t pend = use_force_pending ? force_pending : win->pending_command_count();
        const std::uint64_t wnext = wm + pend;
        const std::uint64_t wapp = use_force_win_applied ? force_win_applied : win->applied_seq();
        records.push_back(
            "[op |-> \"" + op + "\", observed |-> " + (observed ? "TRUE" : "FALSE") +
            ", k |-> \"" + k + "\", seq |-> " + std::to_string(seq) + ", c |-> " + std::to_string(c) +
            ", wm |-> " + std::to_string(wm) +
            ", srvSeq |-> " + std::to_string(store->seq()) +
            ", srvFloor |-> " + std::to_string(store->history_floor_seq()) +
            ", srvStore |-> " + store_map_str() +
            ", winApplied |-> " + std::to_string(wapp) +
            ", winReplica |-> " + win_map_str(force_zero_win) +
            ", winNextCmd |-> " + std::to_string(wnext) +
            ", pending |-> " + std::to_string(pend) +
            ", srvLastCmd |-> " + std::to_string(server->client_last_cmd_seq(win_opt.client_id)) +
            ", clientEpoch |-> 1" +
            ", cmdExecs |-> " + exec_seq_str() +
            ", ooRefused |-> " + std::to_string(oo_prior + win->out_of_order_refusals()) +
            ", verRefused |-> " + std::to_string(ver_refused) +
            ", failedCmds |-> " + std::to_string(failed_acks) +
            ", ooAcks |-> " + std::to_string(oo_acks + fake_oo) +
            ", phantomAcks |-> " + std::to_string(phantom_acks) + "]");
    };

    auto remove_delta_wire = [&](std::uint64_t tx) {
        for (auto it = local_delta_wire.begin(); it != local_delta_wire.end(); ++it) {
            if (*it == tx) {
                local_delta_wire.erase(it);
                return true;
            }
        }
        return false;
    };

    auto check_floor_advance = [&](bool observed = true) {
        const std::uint64_t cur_floor = store->history_floor_seq();
        if (cur_floor > prev_floor) {
            prev_floor = cur_floor;
            emit("compact", observed, "k0", cur_floor);
        }
    };

    auto process_win_events = [&](std::uint64_t prev_hello, std::uint64_t prev_snap, std::uint64_t prev_delta) {
        const auto acks = win->take_command_results();
        const bool no_acks = acks.empty();
        if (ev.send_hello > prev_hello) {
            local_win_needs_hello = false;
            hello_on_wire = true;
            const bool need_flush = local_win_unsent > 0;
            emit("win_send_hello", !server_on_other_epoch && no_acks && !need_flush && ev.apply_snap == prev_snap && ev.apply_delta == prev_delta);
            if (need_flush) {
                local_win_unsent = 0;
                emit("win_flush", !server_on_other_epoch && no_acks && ev.apply_snap == prev_snap && ev.apply_delta == prev_delta);
            }
        }
        if (ev.apply_snap > prev_snap) {
            emit("srv_catchup", false);
            emit("win_apply_snap", no_acks);
            prev_win_applied = win->applied_seq();
            local_delta_wire.erase(
                std::remove_if(local_delta_wire.begin(), local_delta_wire.end(),
                               [&](std::uint64_t tx) { return tx <= prev_win_applied; }),
                local_delta_wire.end());
        }
        if (ev.apply_delta > prev_delta || win->applied_seq() > prev_win_applied) {
            const std::uint64_t cur_app = win->applied_seq();
            for (const auto& entry : committed_vis_log) {
                if (entry.first > prev_win_applied && entry.first <= cur_app) {
                    if (!remove_delta_wire(entry.first)) {
                        emit("srv_catchup", false);
                    }
                    emit("win_apply_delta", no_acks && (entry.first == cur_app), entry.second, entry.first);
                }
            }
            prev_win_applied = cur_app;
        }
        for (std::size_t ai = 0; ai < acks.size(); ++ai) {
            const auto& r = acks[ai];
            if (r.code == static_cast<std::uint32_t>(sync_ns::Code::Failed)) ++failed_acks;
            else if (r.code == static_cast<std::uint32_t>(sync_ns::Code::OutOfOrder)) ++oo_acks;
            else if (r.code == static_cast<std::uint32_t>(sync_ns::Code::AckEvicted)) ++phantom_acks;
            if (faulty_wedge && r.code == static_cast<std::uint32_t>(sync_ns::Code::Failed)) {
                fake_oo = 1;
            }
            emit("win_recv_ack", ai + 1 == acks.size(), "k0", 0, r.cmd_seq);
        }
    };

    auto process_srv_events = [&](std::size_t exec0, std::size_t dedup0, std::size_t fail0) {
        if (hello_on_wire && !state_held) {
            hello_on_wire = false;
            local_srv_known_hello = true;
            const std::uint64_t cur_wm = win->acked_command_watermark();
            if (cur_wm > local_srv_drained) local_srv_drained = cur_wm;
            const bool more_execs = (exec0 < ev.exec_cmds.size()) || (fail0 < ev.failed_cmds.size()) ||
                                    (dedup0 < ev.dedup_cmds.size());
            const bool extra_dedup = !more_execs && (store->seq() > prev_store_seq);
            emit("srv_recv_hello", !more_execs && !extra_dedup);
            if (extra_dedup) {
                ++prev_store_seq;
                emit("commit_dedup", store->history_floor_seq() <= prev_floor);
                check_floor_advance(true);
            }
        }
        for (std::size_t i = exec0; i < ev.exec_cmds.size(); ++i) {
            const std::uint64_t cs = ev.exec_cmds[i];
            if (exec_per_cmd.size() < cs) exec_per_cmd.resize(cs, 0);
            ++exec_per_cmd[cs - 1];
            local_srv_durable_last = std::max(local_srv_durable_last, cs);
            emit("srv_exec_ok", false, "cmd", 0, cs);
            emit("stage", false);
            ++prev_store_seq;
            committed_vis_log.push_back({prev_store_seq, "cmd"});
            if (local_delta_wire.size() < 3) local_delta_wire.push_back(prev_store_seq);
            emit("commit", store->history_floor_seq() <= prev_floor, "cmd");
            check_floor_advance(true);
        }
        for (std::size_t i = fail0; i < ev.failed_cmds.size(); ++i) {
            const std::uint64_t cs = ev.failed_cmds[i];
            local_srv_durable_last = std::max(local_srv_durable_last, cs);
            emit("srv_exec_fail", false, "k0", 0, cs);
            ++prev_store_seq;
            emit("commit_dedup", store->history_floor_seq() <= prev_floor);
            check_floor_advance(true);
        }
        for (std::size_t i = dedup0; i < ev.dedup_cmds.size(); ++i) {
            const std::uint64_t cs = ev.dedup_cmds[i];
            if (faulty_dup) {
                if (exec_per_cmd.size() < cs) exec_per_cmd.resize(cs, 0);
                ++exec_per_cmd[cs - 1];
                emit("srv_exec_dedup", true, "k0", 0, cs);
            } else {
                emit("srv_exec_dedup", false, "k0", 0, cs);
                emit("win_recv_ack", true, "k0", 0, cs);
            }
        }
        if (local_srv_known_hello && win->acked_command_watermark() > local_srv_drained &&
            store->seq() > prev_store_seq) {
            local_srv_drained = win->acked_command_watermark();
            emit("srv_watermark", false, "k0", 0, 0, local_srv_drained, true);
            ++prev_store_seq;
            emit("commit_dedup", store->history_floor_seq() <= prev_floor);
            check_floor_advance(true);
        } else if (local_srv_known_hello && win->acked_command_watermark() > local_srv_drained) {
            local_srv_drained = win->acked_command_watermark();
            emit("srv_watermark", true, "k0", 0, 0, local_srv_drained, true);
        }
    };

    auto pump_sync = [&]() -> bool {
        for (int i = 0; i < 6; ++i) {
            const std::uint64_t h0 = ev.send_hello, s0 = ev.apply_snap, d0 = ev.apply_delta;
            if (!win->tick().is_ok()) return false;
            process_win_events(h0, s0, d0);

            const std::size_t ex0 = ev.exec_cmds.size(), dd0 = ev.dedup_cmds.size(), fl0 = ev.failed_cmds.size();
            if (!server->tick().is_ok()) return false;
            process_srv_events(ex0, dd0, fl0);

            const std::uint64_t h1 = ev.send_hello, s1 = ev.apply_snap, d1 = ev.apply_delta;
            if (!win->tick().is_ok()) return false;
            process_win_events(h1, s1, d1);
        }
        return true;
    };

    auto restart_server = [&]() -> bool {
        server->stop();
        server = std::make_unique<sync_ns::ServerSync>(*store, channels.server_side(), srv_opt);
        server->set_command_handler(make_tx_handler());
        if (!server->start().is_ok()) return false;
        win->on_link_reconnected();
        local_delta_wire.clear();
        local_win_needs_hello = true;
        local_win_unsent = win->pending_command_count();
        hello_on_wire = false;
        local_srv_known_hello = false;
        emit("srv_restart", true);
        return pump_sync();
    };

    auto issue_cmd = [&](const std::string& tag, std::uint64_t* out_seq = nullptr) -> bool {
        std::uint64_t cseq = 0;
        if (!win->send_command("cmd", bytes_of(tag), &cseq).is_ok()) return false;
        if (exec_per_cmd.size() < cseq) exec_per_cmd.resize(cseq, 0);
        if (local_win_needs_hello) ++local_win_unsent;
        emit("win_send_cmd", !server_on_other_epoch, "k0", 0, cseq);
        if (out_seq) *out_seq = cseq;
        return true;
    };

    auto fail_then_next = [&](int s) -> bool {
        fail_next = true;
        if (!issue_cmd("fail-" + std::to_string(s))) return false;
        if (!pump_sync()) return false;
        if (faulty_wedge) return true;
        if (!issue_cmd("after-" + std::to_string(s))) return false;
        return pump_sync();
    };

    auto takeover_then_cmd_first = [&](int s) -> bool {
        if (!pump_sync()) return false;
        if (local_srv_known_hello && local_srv_durable_last > local_srv_drained) {
            local_srv_drained = win->acked_command_watermark();
            emit("srv_watermark", true, "k0", 0, 0, local_srv_drained, true);
        }
        {
            ev.record_cmds = false;
            sync_ns::WindowSync other(channels.window_side(), win_opt_other(s));
            for (int i = 0; i < 6; ++i) {
                if (!other.tick().is_ok() || !server->tick().is_ok() || !other.tick().is_ok()) return false;
            }
            if (!other.send_command("cmd", bytes_of("other-" + std::to_string(s)), nullptr).is_ok()) return false;
            for (int i = 0; i < 6; ++i) {
                if (!other.tick().is_ok() || !server->tick().is_ok() || !other.tick().is_ok()) return false;
            }
            ev.record_cmds = true;
        }
        emit("takeover", false);
        server_on_other_epoch = true;
        local_delta_wire.clear();
        local_win_needs_hello = true;
        local_win_unsent = win->pending_command_count();
        hello_on_wire = false;
        local_srv_known_hello = false;
        local_srv_durable_last = 0;
        local_srv_drained = 0;
        // Record the visible "cmds"/"cmd" tx committed by other (plus any trailing dedup tx).
        if (store->seq() > prev_store_seq) {
            emit("stage", false);
            ++prev_store_seq;
            committed_vis_log.push_back({prev_store_seq, "cmd"});
            if (local_delta_wire.size() < 3) local_delta_wire.push_back(prev_store_seq);
            emit("commit", false, "cmd");
            check_floor_advance(false);
            while (store->seq() > prev_store_seq) {
                ++prev_store_seq;
                emit("commit_dedup", false);
                check_floor_advance(false);
            }
        }
        win->on_link_reconnected();
        std::uint64_t parked_c = 0;
        if (!issue_cmd("first-" + std::to_string(s), &parked_c)) return false;
        state_held = true;
        channels.hold_window_to_server(sync_ns::kChannelState, true);
        {
            const std::uint64_t h0 = ev.send_hello, s0 = ev.apply_snap, d0 = ev.apply_delta;
            if (!win->tick().is_ok()) return false;
            process_win_events(h0, s0, d0);
        }
        if (!server->tick().is_ok()) return false;
        server_on_other_epoch = false;
        emit("srv_park_cmd", true, "k0", 0, parked_c);
        {
            const std::uint64_t h1 = ev.send_hello, s1 = ev.apply_snap, d1 = ev.apply_delta;
            if (!win->tick().is_ok()) return false;
            process_win_events(h1, s1, d1);
        }
        state_held = false;
        channels.hold_window_to_server(sync_ns::kChannelState, false);
        return pump_sync();
    };

    emit("start", true);
    if (!pump_sync()) return 1;

    std::uint64_t val_counter = 1;
    for (int s = 0; s < steps; ++s) {
        if (faulty_dup && s == 0) {
            std::uint64_t cseq = 0;
            if (!issue_cmd("first", &cseq) || !pump_sync()) return 1;
            store_ns::Writer wr;
            wr.str(win_opt.client_id);
            wr.u64(cseq);
            wr.str("cmd");
            wr.bytes(bytes_of("first"));
            wr.u64(win->client_epoch());
            store_ns::Bytes frame = sync_ns::wire::encode_frame(sync_ns::SyncVersion{}, sync_ns::wire::MsgType::Command, wr.out());
            channels.inject_window_to_server(sync_ns::kChannelCmd, frame);
            emit("wire_inject_cmd", false, "k0", 0, cseq);
            if (!pump_sync()) return 1;
            break;
        }
        if (faulty_wedge && s == 0) {
            if (!fail_then_next(s)) return 1;
            break;
        }
        if (faulty_oo && s == 0) {
            if (!pump_sync()) return 1;
            store_ns::Writer wd;
            wd.u64(win->applied_seq() + 2);
            wd.u64(win->applied_seq() + 3);
            wd.u32(0);
            store_ns::Bytes frame = sync_ns::wire::encode_frame(sync_ns::SyncVersion{}, sync_ns::wire::MsgType::DeltaBatch, wd.out());
            channels.inject_server_to_window(sync_ns::kChannelState, frame);
            if (!win->tick().is_ok()) return 1;
            // Faulty window pretends the gapped batch jumped applied_seq forward!
            emit("oo", true, "k0", 0, 0, 0, false, win->applied_seq() + 2, true);
            break;
        }
        if (faulty_lostho && s == 0) {
            const std::string key = "k0";
            emit("stage", false);
            if (!store->transact([&](store_ns::Transaction& tx) {
                    return tx.put("cards", key, bytes_of("v-ho"));
                }).is_ok()) return 1;
            ++prev_store_seq;
            committed_vis_log.push_back({prev_store_seq, key});
            if (local_delta_wire.size() < 3) local_delta_wire.push_back(prev_store_seq);
            emit("commit", store->history_floor_seq() <= prev_floor, key);
            if (!pump_sync()) return 1;
            store_ns::Bytes ho;
            if (!win->save_handover(ho).is_ok()) return 1;
            win = std::make_unique<sync_ns::WindowSync>(channels.window_side(), win_opt);
            if (!win->restore_handover(ho).is_ok()) return 1;
            // Faulty handover drops applied_seq and replica to zero!
            emit("handover", true, "k0", 0, 0, 0, false, 0, true, true);
            break;
        }

        if (s > 0 && s % 35 == 0) {
            if (!pump_sync() || !restart_server()) return 1;
            continue;
        }
        if (s % 35 == 26 && !exec_per_cmd.empty()) {
            if (!takeover_then_cmd_first(s)) return 1;
            continue;
        }
        if (s % 35 == 17) {
            if (!pump_sync()) return 1;
            channels.set_outage(true);
            local_delta_wire.clear();
            local_win_needs_hello = true;
            local_win_unsent = win->pending_command_count();
            hello_on_wire = false;
            emit("link_drop", true);
            if (!issue_cmd("lost-" + std::to_string(s))) return 1;
            channels.set_outage(false);
            if (!restart_server()) return 1;
            continue;
        }

        unsigned act = rng.below(11);
        if (act < 3) {
            if (local_delta_wire.size() >= 2 && !pump_sync()) return 1;
            const std::string key = "k" + std::to_string(rng.below(4));
            emit("stage", false);
            if (!store->transact([&](store_ns::Transaction& tx) {
                    return tx.put("cards", key, bytes_of("v-" + std::to_string(val_counter++)));
                }).is_ok()) return 1;
            ++prev_store_seq;
            committed_vis_log.push_back({prev_store_seq, key});
            if (local_delta_wire.size() < 3) local_delta_wire.push_back(prev_store_seq);
            emit("commit", store->history_floor_seq() <= prev_floor, key);
            check_floor_advance(true);
        } else if (act < 5) {
            if (!pump_sync()) return 1;
            if (!verify_replica_matches(*store, *win)) return 1;
        } else if (act == 5) {
            if (!store->compact().is_ok()) return 1;
            if (!did_snap_catchup) {
                did_snap_catchup = true;
                // Commit 7 entries without pumping so bounded history trims past winApplied -> real snapshot catchup!
                for (int c = 0; c < 7; ++c) {
                    const std::string key = "k" + std::to_string(c % 4);
                    emit("stage", false);
                    if (!store->transact([&](store_ns::Transaction& tx) {
                            return tx.put("cards", key, bytes_of("v-" + std::to_string(val_counter++)));
                        }).is_ok()) return 1;
                    ++prev_store_seq;
                    committed_vis_log.push_back({prev_store_seq, key});
                    if (local_delta_wire.size() < 3) local_delta_wire.push_back(prev_store_seq);
                    emit("commit", store->history_floor_seq() <= prev_floor, key);
                    check_floor_advance(true);
                }
                if (!pump_sync()) return 1;
            }
        } else if (act == 6) {
            std::uint64_t cmd_seq = 0;
            if (!issue_cmd("arg-" + std::to_string(s), &cmd_seq)) return 1;
            if (!pump_sync()) return 1;

            store_ns::Writer wr;
            wr.str(win_opt.client_id);
            wr.u64(cmd_seq);
            wr.str("cmd");
            wr.bytes(bytes_of("arg-" + std::to_string(s)));
            wr.u64(win->client_epoch());
            store_ns::Bytes frame = sync_ns::wire::encode_frame(sync_ns::SyncVersion{}, sync_ns::wire::MsgType::Command, wr.out());
            channels.inject_window_to_server(sync_ns::kChannelCmd, frame);
            emit("wire_inject_cmd", false, "k0", 0, cmd_seq);
            if (!pump_sync()) return 1;
        } else if (act == 7) {
            if (!pump_sync()) return 1;
            store_ns::Writer wd;
            wd.u64(win->applied_seq() + 2);
            wd.u64(win->applied_seq() + 3);
            wd.u32(0);
            store_ns::Bytes frame = sync_ns::wire::encode_frame(sync_ns::SyncVersion{}, sync_ns::wire::MsgType::DeltaBatch, wd.out());
            channels.inject_server_to_window(sync_ns::kChannelState, frame);
            if (!win->tick().is_ok()) return 1;
            emit("oo", true);
            if (!pump_sync()) return 1;
        } else if (act == 8) {
            if (!pump_sync()) return 1;
            store_ns::Bytes ho;
            if (!win->save_handover(ho).is_ok()) return 1;
            oo_prior += win->out_of_order_refusals();
            win = std::make_unique<sync_ns::WindowSync>(channels.window_side(), win_opt);
            if (!win->restore_handover(ho).is_ok()) return 1;
            emit("handover", true);
            local_delta_wire.clear();
            local_win_needs_hello = true;
            local_win_unsent = win->pending_command_count();
            hello_on_wire = false;
            emit("link_drop", true);
            if (!pump_sync()) return 1;
        } else if (act == 10) {
            if (!fail_then_next(s)) return 1;
        } else {
            sync_ns::SyncVersion bad_ver;
            bad_ver.wire_major = 1;
            bad_ver.min_reader_major = 1;
            sync_ns::WindowOptions bad_opt;
            bad_opt.version = bad_ver;
            sync_ns::MemoryChannelPair tmp_pair;
            sync_ns::WindowSync tmp_win(tmp_pair.window_side(), bad_opt);
            store_ns::Bytes ho;
            if (!win->save_handover(ho).is_ok()) return 1;
            if (tmp_win.restore_handover(ho).code != sync_ns::Code::VersionMismatch) return 1;
            ++ver_refused;
            emit("verfail", true);
        }
    }

    if (!faulty_oo && !faulty_lostho && !faulty_wedge && !faulty_dup) {
        if (!pump_sync()) return 1;
        if (!verify_replica_matches(*store, *win)) return 1;
    }

    return write_trace(out_path, "AppSyncTraceData", records) ? 0 : 1;
}
