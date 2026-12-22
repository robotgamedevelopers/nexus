#include "journal.h"
#include "wire.h"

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
    // phantom: the walk expects a refused edit to have applied (apply-first), which the trace must refuse.
    bool faulty_phantom = faulty == "phantom";
    if (!faulty.empty() && !faulty_pending_grey && !faulty_phantom) return 2;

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

    // Row 3.8 (commit first): memory is what the store holds. A fresh engine opened on the same store must read
    // back what this engine serves: open sessions, primary, stop, and each session's activity and cursor record
    // (activity covers the wakes, declarations and ssh jobs that the ledger holds).
    auto memory_matches_store = [&]() -> bool {
        sync_ns::SessionCursorEngine fresh(*store);
        if (!fresh.open(false).is_ok()) return false;
        if (fresh.primary_of("stella") != engine->primary_of("stella")) return false;
        if (fresh.stopped("stella") != engine->stopped("stella")) return false;
        for (std::uint64_t sid : {std::uint64_t{1}, std::uint64_t{2}}) {
            if (fresh.is_open(sid) != engine->is_open(sid)) return false;
            if (fresh.activity_for(sid) != engine->activity_for(sid)) return false;
            const auto a = fresh.record_for(sid);
            const auto b = engine->record_for(sid);
            if (a.has_value() != b.has_value()) return false;
            if (a && (a->active_agents != b->active_agents || a->credits_out != b->credits_out)) return false;
        }
        return true;
    };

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
            ", memDisk |-> " + bstr(memory_matches_store()) +
            ", act |-> \"" + sync_ns::activity_name(act) + "\", srvLook |-> \"" +
            sync_ns::cursor_look_name(srv_look) + "\", winLook |-> \"" + sync_ns::cursor_look_name(win_look) + "\"]");
        return true;
    };

    if (!emit_cursor("start")) return 1;

    // A refused commit (the store's payload cap, not sticky) for one of the cursor's edits. Commit first: the edit
    // is told failed and memory, and so the walk's expectations, stay as they were.
    auto refuse = [&](unsigned which, std::string& op) -> int {
        store->set_max_payload_for_test(1);
        bool ok = true;
        if (which == 0 || faulty_phantom) {
            sync_ns::SessionActivityInputs in = s1;
            in.open_turn = !in.open_turn;
            ok = engine->set_session_state(in).is_ok();
            op = "refused_state";
            if (faulty_phantom) s1 = in;
        } else if (which == 1) {
            ok = engine->schedule_wake({"wk-refused", "stella", "stella", 0, 0, false, false}).is_ok();
            op = "refused_wake";
        } else if (which == 2) {
            ok = engine->blank_slate("stella").is_ok();
            op = "refused_stop";
        } else if (which == 3 && !sec_open) {
            ok = engine->register_session("stella", 2, false).is_ok();
            op = "refused_open";
        } else {
            ok = engine->declare_ownership({"own-refused", "stella", 0, "inky-bench", false}).is_ok();
            op = "refused_own";
        }
        store->set_max_payload_for_test(store_ns::Journal::kMaxPayloadBytes);
        return ok ? 1 : 0;  // the injected refusal must fire
    };

    for (int s = 0; s < steps; ++s) {
        if (faulty_phantom && s == 0) {
            std::string op;
            if (refuse(0, op) != 0) return 1;
            if (!emit_cursor(op)) return 1;
            break;
        }
        if (!faulty_pending_grey && rng.below(5) == 0) {
            const unsigned which = rng.below(6);
            if (which == 5) {
                // A failed I/O write: the store refuses every later write until it is reopened, so the engine fails
                // stop (row 3.8 decision A) and comes back from the store, as a restart.
                fs.fail_next_write(16);
                sync_ns::SessionActivityInputs in = s1;
                in.goal = in.goal.empty() ? "benchmark-run" : "";
                const bool ok = engine->set_session_state(in).is_ok();
                fs.clear_faults();
                if (ok || !store->failed()) return 1;
                srv->stop();
                srv.reset();
                engine.reset();
                (void)store->close();
                store.reset();
                fs.clean_reboot();
                if (!store_ns::Store::open(fs, "cursor-walk", store_ns::OpenOptions{}, store).is_ok()) return 1;
                engine = std::make_unique<sync_ns::SessionCursorEngine>(*store);
                if (!engine->open(true).is_ok()) return 1;
                srv = std::make_unique<sync_ns::ServerSync>(*store, channels.server_side());
                if (!srv->start().is_ok()) return 1;
                win->on_link_reconnected();
                s1.open_turn = false;
                s1.driver_starting = false;
                s1.harness_busy = false;
                s1.child_agents = 0;
                s1.turn_errored = false;
                s1.crashed = false;
                if (!emit_cursor("failstop")) return 1;
                continue;
            }
            std::string op;
            if (refuse(which, op) != 0) return 1;
            if (!emit_cursor(op)) return 1;
            continue;
        }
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

    bool faulty_dup = faulty == "dupcmd";
    bool faulty_wedge = faulty == "wedge";
    if (!faulty.empty() && !faulty_dup && !faulty_wedge) return 2;

    Rng rng(seed);
    store_ns::MemFs fs;
    store_ns::OpenOptions s_opt;
    s_opt.max_history_entries = 6;
    std::unique_ptr<store_ns::Store> store;
    if (!store_ns::Store::open(fs, "walk", s_opt, store).is_ok()) return 1;

    sync_ns::MemoryChannelPair channels;
    sync_ns::ServerOptions srv_opt;
    srv_opt.max_chunk_bytes = 256;
    std::uint64_t real_handler_execs = 0;
    std::uint64_t exec_fault_offset = 0;
    std::uint64_t dedup_prior = 0;
    std::uint64_t snaps_prior = 0;
    std::uint64_t deltas_prior = 0;
    bool fail_next = false;  // the next command's transaction fails after a partial write
    auto make_tx_handler = [&]() {
        return [&](const sync_ns::SyncCommand& cmd, store_ns::Transaction& tx, sync_ns::CommandResult& res) {
            res.cmd_seq = cmd.cmd_seq;
            auto status = tx.put("cmds", "k-" + std::to_string(cmd.cmd_seq), cmd.payload);
            if (!status.is_ok()) return status;
            if (fail_next) {
                fail_next = false;
                return store_ns::Status::failed("walk: injected handler failure");
            }
            ++real_handler_execs;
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
    auto win_opt_other = [&](int s) {
        sync_ns::WindowOptions o;
        o.client_id = win_opt.client_id;
        o.client_epoch = 0x5000u + static_cast<std::uint64_t>(s);
        return o;
    };
    auto win = std::make_unique<sync_ns::WindowSync>(channels.window_side(), win_opt);

    std::uint64_t ver_refused = 0;
    std::uint64_t oo_prior = 0;
    // Acks the window received, by outcome. OutOfOrder is the wedge; AckEvicted here is an answer
    // for a command that never ran (history is never evicted at this walk's sizes).
    std::uint64_t failed_acks = 0, oo_acks = 0, phantom_acks = 0;
    std::uint64_t fake_oo = 0;  // --faulty-wedge: a fabricated OutOfOrder the trace check must refuse
    auto collect_acks = [&]() {
        for (const auto& r : win->take_command_results()) {
            if (r.code == static_cast<std::uint32_t>(sync_ns::Code::Failed)) ++failed_acks;
            else if (r.code == static_cast<std::uint32_t>(sync_ns::Code::OutOfOrder)) ++oo_acks;
            else if (r.code == static_cast<std::uint32_t>(sync_ns::Code::AckEvicted)) ++phantom_acks;
        }
    };
    std::vector<std::string> records;
    auto emit = [&](const std::string& op) {
        records.push_back("[op |-> \"" + op +
                          "\", srvSeq |-> " + std::to_string(store->seq()) +
                          ", winApplied |-> " + std::to_string(win->applied_seq()) +
                          ", execCmds |-> " + std::to_string(real_handler_execs + exec_fault_offset) +
                          ", dedupCmds |-> " + std::to_string(dedup_prior + server->deduped_cmds()) +
                          ", snapshots |-> " + std::to_string(snaps_prior + server->snapshots_sent()) +
                          ", deltas |-> " + std::to_string(deltas_prior + server->deltas_sent()) +
                          ", ooRefused |-> " + std::to_string(oo_prior + win->out_of_order_refusals()) +
                          ", verRefused |-> " + std::to_string(ver_refused) +
                          ", failedCmds |-> " + std::to_string(failed_acks) +
                          ", ooAcks |-> " + std::to_string(oo_acks + fake_oo) +
                          ", phantomAcks |-> " + std::to_string(phantom_acks) +
                          // The model's command state, read off the code: srvLastCmd, the window's
                          // watermark (Min(winPendingCmds) - 1, or winNextCmd) and |winPendingCmds|.
                          ", srvLastCmd |-> " + std::to_string(server->client_last_cmd_seq(win_opt.client_id)) +
                          ", wm |-> " + std::to_string(win->acked_command_watermark()) +
                          ", pending |-> " + std::to_string(win->pending_command_count()) +
                          ", clientEpoch |-> \"" + std::to_string(win->client_epoch()) + "\"]");
    };

    auto pump_sync = [&]() -> bool {
        for (int i = 0; i < 6; ++i) {
            if (!win->tick().is_ok()) return false;
            if (!server->tick().is_ok()) return false;
            if (!win->tick().is_ok()) return false;
        }
        collect_acks();
        return true;
    };

    auto restart_server = [&]() -> bool {
        dedup_prior += server->deduped_cmds();
        snaps_prior += server->snapshots_sent();
        deltas_prior += server->deltas_sent();
        server->stop();
        server = std::make_unique<sync_ns::ServerSync>(*store, channels.server_side(), srv_opt);
        server->set_command_handler(make_tx_handler());
        if (!server->start().is_ok()) return false;
        win->on_link_reconnected();
        return pump_sync();
    };

    // A command whose transaction fails gets a definite Failed, nothing runs, and the next runs.
    auto fail_then_next = [&](int s) -> bool {
        fail_next = true;
        if (!win->send_command("cmd", bytes_of("fail-" + std::to_string(s)), nullptr).is_ok()) return false;
        if (!pump_sync()) return false;
        if (faulty_wedge) fake_oo = 1;
        emit("failcmd");
        if (!win->send_command("cmd", bytes_of("after-" + std::to_string(s)), nullptr).is_ok()) return false;
        if (!pump_sync()) return false;
        emit("cmd");
        return true;
    };

    // Another window takes this client_id with a new epoch (a relaunch while this one reconnects):
    // its command supersedes this window's drained record. This window then reconnects and its
    // next command reaches the server before its hello (sync.state held), with no record to judge
    // it by: the server holds it until the hello's watermark, then runs it.
    auto takeover_then_cmd_first = [&](int s) -> bool {
        if (!pump_sync()) return false;
        {
            sync_ns::WindowSync other(channels.window_side(), win_opt_other(s));
            for (int i = 0; i < 6; ++i) {
                if (!other.tick().is_ok() || !server->tick().is_ok() || !other.tick().is_ok()) return false;
            }
            if (!other.send_command("cmd", bytes_of("other-" + std::to_string(s)), nullptr).is_ok()) return false;
            for (int i = 0; i < 6; ++i) {
                if (!other.tick().is_ok() || !server->tick().is_ok() || !other.tick().is_ok()) return false;
            }
        }
        win->on_link_reconnected();
        if (!win->send_command("cmd", bytes_of("first-" + std::to_string(s)), nullptr).is_ok()) return false;
        channels.hold_window_to_server(sync_ns::kChannelState, true);
        if (!win->tick().is_ok()) return false;
        if (!server->tick().is_ok()) return false;
        if (!win->tick().is_ok()) return false;
        channels.hold_window_to_server(sync_ns::kChannelState, false);
        return pump_sync();
    };

    emit("start");
    if (!pump_sync()) return 1;
    emit("sync");

    std::uint64_t val_counter = 1;
    for (int s = 0; s < steps; ++s) {
        if (faulty_dup && s == 0) {
            (void)win->send_command("bump", bytes_of("first"), nullptr);
            pump_sync();
            ++exec_fault_offset;  // faulty server fails to dedup retried cmd!
            emit("dedup");
            continue;
        }

        if (faulty_wedge && s == 0) {
            if (!fail_then_next(s)) return 1;
            continue;
        }

        if (!faulty_dup && s > 0 && s % 35 == 0) {
            // Restart ServerSync WITHOUT handover over the same durable Store!
            if (!pump_sync()) return 1;
            if (!restart_server()) return 1;
            emit("restart");
            continue;
        }
        if (!faulty_dup && s % 35 == 26) {
            if (!takeover_then_cmd_first(s)) return 1;
            emit("takeover");
            continue;
        }
        if (!faulty_dup && s % 35 == 17) {
            // A command lost in an outage before the server read it, then a restart without
            // handover: the reconnect hello's watermark and epoch let it run exactly once.
            if (!pump_sync()) return 1;
            channels.set_outage(true);
            if (!win->send_command("cmd", bytes_of("lost-" + std::to_string(s)), nullptr).is_ok()) return 1;
            channels.set_outage(false);
            if (!restart_server()) return 1;
            emit("lostcmd");
            continue;
        }
        unsigned act = rng.below(11);
        if (act < 3) {
            std::string key = "k" + std::to_string(rng.below(4));
            if (!store->transact([&](store_ns::Transaction& tx) {
                    if (rng.below(5) == 0) return tx.erase("cards", key);
                    return tx.put("cards", key, bytes_of("v-" + std::to_string(val_counter++)));
                }).is_ok()) return 1;
            emit("commit");
        } else if (act < 5) {
            if (!pump_sync()) return 1;
            if (!verify_replica_matches(*store, *win)) return 1;
            emit("sync");
        } else if (act == 5) {
            if (!store->compact().is_ok()) return 1;
            emit("compact");
        } else if (act == 6) {
            std::uint64_t cmd_seq = 0;
            if (!win->send_command("cmd", bytes_of("arg-" + std::to_string(s)), &cmd_seq).is_ok()) return 1;
            if (!pump_sync()) return 1;
            emit("cmd");

            // Replay exact same cmd_seq frame over sync.cmd -> server must dedup!
            store_ns::Writer wr;
            wr.str(win_opt.client_id);
            wr.u64(cmd_seq);
            wr.str("cmd");
            wr.bytes(bytes_of("arg-" + std::to_string(s)));
            wr.u64(win->client_epoch());
            store_ns::Bytes frame = sync_ns::wire::encode_frame(sync_ns::SyncVersion{}, sync_ns::wire::MsgType::Command, wr.out());
            channels.inject_window_to_server(sync_ns::kChannelCmd, frame);
            if (!pump_sync()) return 1;
            emit("dedup");
        } else if (act == 7) {
            // Inject stale/gapped DeltaBatch -> window must refuse OutOfOrder
            store_ns::Writer wd;
            wd.u64(win->applied_seq() + 2);
            wd.u64(win->applied_seq() + 3);
            wd.u32(0);
            store_ns::Bytes frame = sync_ns::wire::encode_frame(sync_ns::SyncVersion{}, sync_ns::wire::MsgType::DeltaBatch, wd.out());
            channels.inject_server_to_window(sync_ns::kChannelState, frame);
            if (!win->tick().is_ok()) return 1;
            emit("oo");
            if (!pump_sync()) return 1;
            emit("sync");
        } else if (act == 8) {
            store_ns::Bytes ho;
            if (!win->save_handover(ho).is_ok()) return 1;
            oo_prior += win->out_of_order_refusals();
            win = std::make_unique<sync_ns::WindowSync>(channels.window_side(), win_opt);
            if (!win->restore_handover(ho).is_ok()) return 1;
            emit("handover");
            if (!pump_sync()) return 1;
            emit("sync");
        } else if (act == 10) {
            if (!fail_then_next(s)) return 1;
        } else {
            sync_ns::SyncVersion bad_ver;
            bad_ver.wire_major = 1;  // a wire-1 window cannot read this window's handover
            bad_ver.min_reader_major = 1;
            sync_ns::WindowOptions bad_opt;
            bad_opt.version = bad_ver;
            sync_ns::MemoryChannelPair tmp_pair;
            sync_ns::WindowSync tmp_win(tmp_pair.window_side(), bad_opt);
            store_ns::Bytes ho;
            if (!win->save_handover(ho).is_ok()) return 1;
            if (tmp_win.restore_handover(ho).code != sync_ns::Code::VersionMismatch) return 1;
            ++ver_refused;
            emit("verfail");
        }
    }

    if (!pump_sync()) return 1;
    if (!verify_replica_matches(*store, *win)) return 1;
    emit("sync");

    return write_trace(out_path, "AppSyncTraceData", records) ? 0 : 1;
}
