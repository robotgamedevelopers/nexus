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
    const bool faulty_pending_grey = faulty == "pendinggrey";
    const bool faulty_stale_primary = faulty == "staleprimary";
    const bool faulty_split_close = faulty == "splitclose";
    const bool faulty_late_reopen = faulty == "latereopen";
    const bool leak_refused = faulty == "leakrefused";
    if (!faulty.empty() && !leak_refused && !faulty_pending_grey && !faulty_stale_primary && !faulty_split_close &&
        !faulty_late_reopen) {
        return 2;
    }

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

    auto s1_clean = [&]() -> bool {
        return !s1.open_turn && !s1.driver_starting && !s1.recovery_owed && !s1.harness_busy &&
               s1.child_agents == 0 && !s1.queued_prompts && !s1.queued_continuations &&
               !s1.queued_wakeable_bus && s1.goal.empty() && !s1.held && !s1.broken_config &&
               !s1.crashed && !s1.turn_errored && !s1.model_limit_pending && !s1.credits_out;
    };

    int self_wake_target = 0;  // 0=none, 1=primary(0), 2=secondary(2)
    bool wake_retry = false;
    int own_target = 0;        // 0=none, 1=primary(0), 2=secondary(2)
    int ssh_stage = 0;         // 0=none, 1=running, 2=uncollected
    bool link_drop = false;
    std::uint64_t restarts = 0;
    bool saw_close_p = false;

    auto sid_label = [](std::uint64_t sid) -> std::string {
        if (sid == 1) return "p";
        if (sid == 2) return "s";
        return "none";
    };

    auto disk_primary_sid = [&]() -> std::uint64_t {
        auto rec = store->get(sync_ns::kKindSessionWaits, "meta/primary/stella");
        if (!rec.has_value()) return 0;
        store_ns::Reader rd(rec->value);
        const std::uint64_t psid = rd.u64();
        return (rd.ok() && rd.done()) ? psid : 0;
    };

    auto wait_target_name = [](int t) -> std::string {
        if (t == 1) return "primary";
        if (t == 2) return "secondary";
        return "none";
    };

    auto ssh_state_name = [](int st) -> std::string {
        if (st == 1) return "running";
        if (st == 2) return "uncollected";
        return "none";
    };

    struct FaultOverride {
        bool grey = false;
        bool stale_primary = false;
        bool split_close_s = false;
        bool late_reopen_s = false;
    };

    std::vector<std::string> records;
    auto emit_cursor = [&](const std::string& op, const std::string& target = "p",
                           FaultOverride ov = {}) -> bool {
        if (!link_drop && !pump()) return false;
        const bool pri_open = engine->is_open(1);
        const bool sec_open = ov.split_close_s ? false : (ov.late_reopen_s ? true : engine->is_open(2));
        const bool pri_disk = store->get(sync_ns::kKindSessionWaits, "sess/1").has_value();
        const bool sec_disk = store->get(sync_ns::kKindSessionWaits, "sess/2").has_value();
        const std::uint64_t mem_pri = ov.stale_primary ? 1u : engine->primary_of("stella");
        const std::uint64_t dsk_pri = disk_primary_sid();
        const std::uint64_t obs_sid = (mem_pri == 2u && sec_open) ? 2u : (pri_open ? 1u : (sec_open ? 2u : 0u));
        sync_ns::Activity act = ov.grey
            ? sync_ns::Activity::Idle
            : (obs_sid != 0 ? engine->activity_for(obs_sid) : sync_ns::Activity::Idle);
        sync_ns::CursorState win_cs = ov.grey
            ? sync_ns::CursorState::Idle
            : (obs_sid != 0
                   ? sync_ns::replicated_cursor_of(*win, obs_sid,
                                                   link_drop ? sync_ns::LinkPhase::Failed
                                                             : sync_ns::LinkPhase::Connected,
                                                   link_drop ? sync_ns::kQuietMs : 50)
                   : sync_ns::cursor_from(link_drop ? sync_ns::LinkPhase::Failed : sync_ns::LinkPhase::Connected,
                                          link_drop ? sync_ns::kQuietMs : 50, nullptr));
        sync_ns::CursorLook win_look = sync_ns::cursor_look(win_cs);
        const auto observed = engine->record_for(obs_sid);
        if (!observed) return false;
        const auto server_look = sync_ns::cursor_look(sync_ns::with_credits(
            sync_ns::cursor_from(sync_ns::LinkPhase::Connected, 0, &act), observed->credits_out));
        auto bstr = [](bool b) { return b ? "TRUE" : "FALSE"; };
        records.push_back(
            "[op |-> \"" + op + "\", target |-> \"" + target +
            "\", eagerLoaded |-> " + bstr(engine->eager_notes_loaded()) +
            ", priOpen |-> " + bstr(pri_open) + ", secOpen |-> " + bstr(sec_open) +
            ", primary |-> \"" + sid_label(mem_pri) +
            "\", priDisk |-> " + bstr(pri_disk) + ", secDisk |-> " + bstr(sec_disk) +
            ", diskPrimary |-> \"" + sid_label(dsk_pri) +
            "\", selfWake |-> \"" + wait_target_name(self_wake_target) +
            "\", wakeRetry |-> " + bstr(wake_retry) +
            ", ownHeld |-> \"" + wait_target_name(own_target) +
            "\", sshState |-> \"" + ssh_state_name(ssh_stage) +
            "\", restarts |-> " + std::to_string(restarts) +
            ", broken |-> " + bstr(s1.broken_config) +
            ", credits |-> " + bstr(observed->credits_out) +
            ", linkLost |-> " + bstr(link_drop) +
            ", srvLook |-> \"" + sync_ns::cursor_look_name(server_look) + "\"" +
            ", act |-> \"" + sync_ns::activity_name(act) +
            "\", winLook |-> \"" + sync_ns::cursor_look_name(win_look) + "\"]");
        return true;
    };

    auto reopen_after_restart = [&]() -> bool {
        srv->stop();
        srv.reset();
        engine.reset();
        store.reset();
        fs.clean_reboot();
        if (!store_ns::Store::open(fs, "cursor-walk", store_ns::OpenOptions{}, store).is_ok()) return false;
        s1.open_turn = false;
        s1.driver_starting = false;
        s1.harness_busy = false;
        s1.child_agents = 0;
        engine = std::make_unique<sync_ns::SessionCursorEngine>(*store);
        if (!engine->open(true).is_ok()) return false;
        srv = std::make_unique<sync_ns::ServerSync>(*store, channels.server_side());
        if (!srv->start().is_ok()) return false;
        win->on_link_reconnected();
        ++restarts;
        return true;
    };

    if (!emit_cursor("start")) return 1;

    // Reject a goal change without failing the Store. An account credits update
    // rewrites the session. Reopening it must still show no goal.
    s1.account = "shared";
    if (!engine->set_session_state(s1).is_ok()) return 1;
    auto proposed = s1;
    proposed.goal = "refused";
    store->set_max_payload_for_test(1);
    if (engine->set_session_state(proposed).is_ok()) return 1;
    store->set_max_payload_for_test(store_ns::Journal::kMaxPayloadBytes);
    // Reversed witness: make the refused change visible to the next commit.
    if (leak_refused && !engine->set_session_state(proposed).is_ok()) return 1;
    if (!engine->set_account_credits_out(s1.account, 100).is_ok()) return 1;
    engine = std::make_unique<sync_ns::SessionCursorEngine>(*store);
    if (!engine->open(true).is_ok()) return 1;
    if (!engine->clear_account_credits_out(s1.account).is_ok()) return 1;
    if (!emit_cursor("after_refusal")) return 1;
    if (leak_refused) return write_trace(out_path, "AppSyncCursorTraceData", records) ? 0 : 1;

    if (faulty_pending_grey) {
        // Keep the deep witness from #1401. Exercise live state changes first,
        // then drop a pending wake from both observed views on the last step.
        for (int i = 2; i < steps; ++i) {
            s1.open_turn = !s1.open_turn;
            if (!engine->set_session_state(s1).is_ok() || !emit_cursor("toggle_open")) return 1;
        }
        self_wake_target = 1;
        if (!engine->schedule_wake({"wk-fault", "stella", "stella", 0, 0, false, false}).is_ok()) return 1;
        FaultOverride ov;
        ov.grey = true;
        if (!emit_cursor("wake", "p", ov)) return 1;
        return write_trace(out_path, "AppSyncCursorTraceData", records) ? 0 : 1;
    }
    if (faulty_stale_primary) {
        if (!engine->declare_ownership({"own-sp", "stella", 0, "bench", false}).is_ok()) return 1;
        own_target = 1;
        if (!emit_cursor("own", "p")) return 1;
        if (!engine->close_session(1).is_ok()) return 1;
        FaultOverride ov;
        ov.stale_primary = true;
        if (!emit_cursor("close", "p", ov)) return 1;
        return write_trace(out_path, "AppSyncCursorTraceData", records) ? 0 : 1;
    }
    if (faulty_split_close) {
        fs.fail_next_write(16);
        if (engine->close_session(2).is_ok()) return 1;
        fs.clear_faults();
        FaultOverride ov;
        ov.split_close_s = true;
        if (!emit_cursor("failed_close", "s", ov)) return 1;
        if (!reopen_after_restart()) return 1;
        if (!emit_cursor("restart")) return 1;
        return write_trace(out_path, "AppSyncCursorTraceData", records) ? 0 : 1;
    }
    if (faulty_late_reopen) {
        if (!engine->close_session(2).is_ok()) return 1;
        if (!emit_cursor("close", "s")) return 1;
        FaultOverride ov;
        ov.late_reopen_s = true;
        if (!emit_cursor("late_update", "s", ov)) return 1;
        return write_trace(out_path, "AppSyncCursorTraceData", records) ? 0 : 1;
    }

    for (int s = 0; s < steps; ++s) {
        if (!saw_close_p && s >= 2 && engine->is_open(1) && engine->is_open(2) && s1_clean() && ssh_stage == 0) {
            saw_close_p = true;
            if (!engine->close_session(1).is_ok()) return 1;
            if (!emit_cursor("close", "p")) return 1;
            sync_ns::SessionActivityInputs late{};
            late.session_id = 1;
            late.ai = "stella";
            late.open_turn = true;
            if (engine->set_session_state(late).is_ok()) return 1;
            if (!emit_cursor("late_update", "p")) return 1;
            continue;
        }
        unsigned act = rng.below(15);
        if (!saw_close_p && s < 2) {
            act = (s == 0) ? 5u : 3u;
        }
        if (act < 3) {
            if (!engine->is_open(1)) {
                sync_ns::SessionActivityInputs late{};
                late.session_id = 1;
                late.ai = "stella";
                late.open_turn = true;
                if (engine->set_session_state(late).is_ok()) return 1;
                if (!emit_cursor("late_update", "p")) return 1;
                continue;
            }
            if (engine->primary_of("stella") != 1u) {
                if (!engine->close_session(2).is_ok()) return 1;
                if (!emit_cursor("close", "s")) return 1;
                continue;
            }
            unsigned field = rng.below(9);
            const char* op_name = "toggle_open";
            if (field == 0) { s1.open_turn = !s1.open_turn; op_name = "toggle_open"; }
            else if (field == 1) { s1.driver_starting = !s1.driver_starting; op_name = "toggle_start"; }
            else if (field == 2) { s1.recovery_owed = !s1.recovery_owed; op_name = "toggle_rec"; }
            else if (field == 3) { s1.harness_busy = !s1.harness_busy; op_name = "toggle_hbusy"; }
            else if (field == 4) { s1.child_agents = s1.child_agents ? 0u : 2u; op_name = "toggle_child"; }
            else if (field == 5) { s1.queued_prompts = !s1.queued_prompts; op_name = "toggle_qprompt"; }
            else if (field == 6) { s1.queued_continuations = !s1.queued_continuations; op_name = "toggle_qcont"; }
            else if (field == 7) { s1.queued_wakeable_bus = !s1.queued_wakeable_bus; op_name = "toggle_qbus"; }
            else { s1.goal = s1.goal.empty() ? "benchmark-run" : ""; op_name = "toggle_goal"; }
            if (!engine->set_session_state(s1).is_ok()) return 1;
            if (!emit_cursor(op_name)) return 1;
        } else if (act == 3) {
            self_wake_target = (self_wake_target + 1) % 3;
            if (self_wake_target == 0) {
                if (!engine->mark_wake_delivered("wk-1").is_ok()) return 1;
            } else {
                std::uint64_t ts = (self_wake_target == 1) ? 0u : 2u;
                if (!engine->schedule_wake({"wk-1", "stella", "stella", ts, 0, false, false}).is_ok()) return 1;
            }
            if (!emit_cursor("wake")) return 1;
        } else if (act == 4) {
            wake_retry = !wake_retry;
            if (wake_retry) {
                if (!engine->schedule_wake({"wk-retry", "emma", "stella", 0, 1000, true, false}).is_ok()) return 1;
            } else {
                if (!engine->mark_wake_delivered("wk-retry").is_ok()) return 1;
            }
            if (!emit_cursor("retry")) return 1;
        } else if (act == 5) {
            own_target = (own_target + 1) % 3;
            if (own_target == 0) {
                if (!engine->release_ownership("own-1").is_ok()) return 1;
            } else {
                std::uint64_t ts = (own_target == 1) ? 0u : 2u;
                if (!engine->declare_ownership({"own-1", "stella", ts, "inky-bench", false}).is_ok()) return 1;
            }
            if (!emit_cursor("own")) return 1;
        } else if (act == 6) {
            if (!engine->is_open(1)) {
                if (!engine->register_session("stella", 1, false).is_ok()) return 1;
                if (!emit_cursor("open", "p")) return 1;
                continue;
            }
            if (engine->primary_of("stella") != 1u) {
                if (!engine->close_session(2).is_ok()) return 1;
                if (!emit_cursor("close", "s")) return 1;
                continue;
            }
            ssh_stage = (ssh_stage + 1) % 3;
            if (ssh_stage == 1) {
                if (!engine->start_ssh_job({"ssh-1", 1, false, false}).is_ok()) return 1;
            } else if (ssh_stage == 2) {
                if (!engine->finish_ssh_job("ssh-1").is_ok()) return 1;
            } else {
                if (!engine->collect_ssh_job("ssh-1").is_ok()) return 1;
            }
            if (!emit_cursor("ssh")) return 1;
        } else if (act == 7) {
            // Exercise CloseSession, LateUpdate, OpenSession on BOTH "p" (1) and "s" (2)!
            const bool p_open = engine->is_open(1);
            const bool s_open = engine->is_open(2);
            if (!p_open) {
                if (!engine->register_session("stella", 1, false).is_ok()) return 1;
                if (!emit_cursor("open", "p")) return 1;
            } else if (!s_open) {
                if (!engine->register_session("stella", 2, false).is_ok()) return 1;
                if (!emit_cursor("open", "s")) return 1;
            } else if (s1_clean() && ssh_stage == 0 && rng.below(2) == 0) {
                saw_close_p = true;
                if (!engine->close_session(1).is_ok()) return 1;
                if (!emit_cursor("close", "p")) return 1;
                sync_ns::SessionActivityInputs late{};
                late.session_id = 1;
                late.ai = "stella";
                late.open_turn = true;
                if (engine->set_session_state(late).is_ok()) return 1;
                if (!emit_cursor("late_update", "p")) return 1;
            } else {
                if (!engine->close_session(2).is_ok()) return 1;
                if (!emit_cursor("close", "s")) return 1;
                sync_ns::SessionActivityInputs late{};
                late.session_id = 2;
                late.ai = "stella";
                late.open_turn = true;
                if (engine->set_session_state(late).is_ok()) return 1;
                if (!emit_cursor("late_update", "s")) return 1;
            }
        } else if (act == 8) {
            if (!engine->is_open(1)) {
                if (!engine->register_session("stella", 1, false).is_ok()) return 1;
                if (!emit_cursor("open", "p")) return 1;
                continue;
            }
            if (engine->primary_of("stella") != 1u) {
                if (!engine->close_session(2).is_ok()) return 1;
                if (!emit_cursor("close", "s")) return 1;
                continue;
            }
            s1.broken_config = !s1.broken_config;
            if (!engine->set_session_state(s1).is_ok()) return 1;
            if (!emit_cursor("fault")) return 1;
        } else if (act == 9) {
            if (!engine->is_open(1)) {
                if (!engine->register_session("stella", 1, false).is_ok()) return 1;
                if (!emit_cursor("open", "p")) return 1;
                continue;
            }
            if (engine->primary_of("stella") != 1u) {
                if (!engine->close_session(2).is_ok()) return 1;
                if (!emit_cursor("close", "s")) return 1;
                continue;
            }
            s1.credits_out = !s1.credits_out;
            if (!engine->set_session_state(s1).is_ok()) return 1;
            if (!emit_cursor("credits")) return 1;
        } else if (act == 10) {
            link_drop = !link_drop;
            channels.set_outage(link_drop);
            if (!emit_cursor("link")) return 1;
        } else if (act == 11) {
            // Restart server & reopen durable engine state eagerly (zeroing transient process fields).
            if (!reopen_after_restart()) return 1;
            if (!emit_cursor("restart")) return 1;
        } else if (act == 12) {
            // Exercise FailedClose on an open session (store write fault -> rollback -> memory == disk -> recover).
            const std::uint64_t fsid = (engine->is_open(1) && (!engine->is_open(2) || rng.below(2) == 0)) ? 1u : 2u;
            fs.fail_next_write(16);
            if (engine->close_session(fsid).is_ok()) return 1;
            fs.clear_faults();
            if (!emit_cursor("failed_close", sid_label(fsid))) return 1;
            if (!reopen_after_restart()) return 1;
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
