// Deterministic Simulation Testing (DST) for Engine Layer A10 (app/sync/).
// Exercises SimClock + SimRng across 10,000+ (and 100,000+) seeds of out-of-order frames,
// dropped/duplicated deltas, partial byte-stream reads, live Engine swap handovers,
// crash-restart mid-wait (R239), seal-growing-text-before-command (R243), and Knight Rider
// <= 1/2 row width cap metadata (R245).
#include "wire.h"

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

namespace sync_ns = nexus::app::sync;
namespace store_ns = nexus::app::store;

namespace {

std::atomic<int> g_checks{0};

void fail_at(const char* expr, int line) {
    std::fprintf(stderr, "DST CHECK FAILED at line %d: %s\n", line, expr);
    std::abort();
}

#define CHECK(expr)                                        \
    do {                                                   \
        g_checks.fetch_add(1, std::memory_order_relaxed);  \
        if (!(expr)) fail_at(#expr, __LINE__);             \
    } while (false)

struct SimClock {
    std::uint64_t now_ms = 0;
    void advance(std::uint64_t d) noexcept { now_ms += d; }
};

struct SimRng {
    std::uint64_t state;
    explicit SimRng(std::uint64_t seed) noexcept : state(seed ? seed : 0x9e3779b97f4a7c15ULL) {}
    std::uint64_t next_u64() noexcept {
        std::uint64_t z = (state += 0x9e3779b97f4a7c15ULL);
        z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
        z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
        return z ^ (z >> 31);
    }
    std::uint32_t uniform(std::uint32_t bound) noexcept {
        return bound == 0 ? 0 : static_cast<std::uint32_t>(next_u64() % bound);
    }
    bool coin(std::uint32_t pct = 50) noexcept { return uniform(100) < pct; }
};

void converge(sync_ns::ServerSync& srv, sync_ns::WindowSync& win) {
    for (int i = 0; i < 6; ++i) {
        CHECK(win.tick().is_ok());
        CHECK(srv.tick().is_ok());
        CHECK(win.tick().is_ok());
    }
}

// Caught up: anything after applied_seq touches only the dedup kind, which is never streamed
// (a command's drained mark is such a transaction).
bool caught_up(nexus::app::store::Store& store, const sync_ns::WindowSync& win) {
    const std::uint64_t applied = win.applied_seq();
    if (applied == store.seq()) return true;
    if (applied > store.seq()) return false;
    std::vector<nexus::app::store::WatchEvent> evs;
    if (!store.poll_watches(applied, evs).is_ok()) return false;
    for (const auto& ev : evs) {
        if (ev.kind != sync_ns::kSyncDedupKind) return false;
    }
    return true;
}

}  // namespace

static store_ns::Bytes append_crc32c_and_payload(const store_ns::Bytes& base_handover,
                                                  const store_ns::Bytes& extra) {
    store_ns::Bytes out(base_handover.begin(), base_handover.end() - 4);
    out.insert(out.end(), extra.begin(), extra.end());
    const std::uint32_t crc = store_ns::crc32c(store_ns::ByteSpan{out.data(), out.size()});
    store_ns::Writer cw;
    cw.u32(crc);
    const store_ns::Bytes cb = cw.take();
    out.insert(out.end(), cb.begin(), cb.end());
    return out;
}

void test_m26_cursor_handover_forward_compat() {
    store_ns::MemFs fs;
    std::unique_ptr<store_ns::Store> store;
    CHECK(store_ns::Store::open(fs, "m26", store_ns::OpenOptions{}, store).is_ok());

    sync_ns::SessionCursorEngine eng(*store);
    CHECK(eng.open().is_ok());
    CHECK(eng.register_session("emma", 1, true).is_ok());
    sync_ns::SessionActivityInputs in;
    in.session_id = 1;
    in.ai = "emma";
    in.open_turn = true;
    CHECK(eng.set_session_state(in).is_ok());

    store_ns::Bytes ho;
    CHECK(eng.save_handover(ho).is_ok());
    CHECK(ho.size() >= 8u);

    // 1. V1 handover + unknown future v3 extension tag (without V2 block) restores cleanly.
    store_ns::Writer ext_w;
    ext_w.u32(0x43555233u);  // hypothetical future v3 tag
    ext_w.str("future-field");
    ext_w.u64(42u);
    const store_ns::Bytes fwd_v1 = append_crc32c_and_payload(ho, ext_w.take());
    sync_ns::SessionCursorEngine restored_v1(*store);
    CHECK(restored_v1.restore_handover(store_ns::ByteSpan{fwd_v1.data(), fwd_v1.size()}).is_ok());
    CHECK(restored_v1.activity_for(1) == sync_ns::Activity::Busy);

    // 2. V2 handover (kCursorHandoverExtV2 present via credits_book + agents) + trailing v3 bytes
    //    restores both V2 records AND safely ignores trailing v3 bytes.
    in.account = "acct-emma";
    CHECK(eng.set_session_state(in).is_ok());
    CHECK(eng.set_account_credits_out("acct-emma", 999999u).is_ok());
    sync_ns::SessionAgentsRecord ag;
    ag.session_id = 1;
    ag.harness = "antigravity";
    ag.parent_model = "gemini";
    ag.parent_effort = "high";
    ag.total_agents = 3;
    ag.child_count = 2;
    CHECK(eng.set_session_agents(ag).is_ok());

    store_ns::Bytes ho_v2;
    CHECK(eng.save_handover(ho_v2).is_ok());
    store_ns::Writer ext_v3;
    ext_v3.u32(0x43555233u);
    ext_v3.str("v3-after-v2");
    const store_ns::Bytes fwd_v2 = append_crc32c_and_payload(ho_v2, ext_v3.take());
    sync_ns::SessionCursorEngine restored_v2(*store);
    CHECK(restored_v2.restore_handover(store_ns::ByteSpan{fwd_v2.data(), fwd_v2.size()}).is_ok());
    CHECK(restored_v2.activity_for(1) == sync_ns::Activity::Busy);
    CHECK(restored_v2.friend_raw_credits_out("emma"));
    CHECK(restored_v2.account_credits_until("acct-emma") == std::optional<std::uint64_t>{999999u});
    const auto restored_ag = restored_v2.agents_for(1);
    CHECK(restored_ag.has_value() && restored_ag->total_agents == 3u && restored_ag->child_count == 2u);

    // 3. Truncated extension tag (< 4 bytes before valid CRC) still fails closed.
    const store_ns::Bytes trunc_tag = append_crc32c_and_payload(ho, store_ns::Bytes{0x43u, 0x55u});
    sync_ns::SessionCursorEngine bad_trunc(*store);
    CHECK(bad_trunc.restore_handover(store_ns::ByteSpan{trunc_tag.data(), trunc_tag.size()}).code ==
          sync_ns::Code::Failed);

    // 4. Truncated/corrupt V2 extension payload with valid CRC fails closed.
    store_ns::Writer bad_v2_w;
    bad_v2_w.u32(0x56324558u);  // kCursorHandoverExtV2 ("V2EX")
    bad_v2_w.u32(5000u);        // exceeds 4096u cap
    const store_ns::Bytes bad_v2 = append_crc32c_and_payload(ho, bad_v2_w.take());
    sync_ns::SessionCursorEngine bad_v2_eng(*store);
    CHECK(bad_v2_eng.restore_handover(store_ns::ByteSpan{bad_v2.data(), bad_v2.size()}).code ==
          sync_ns::Code::Failed);

    // 5. Bit-flipped CRC still fails closed.
    store_ns::Bytes corrupt = fwd_v2;
    corrupt.back() ^= 0xFFu;
    sync_ns::SessionCursorEngine bad(*store);
    CHECK(bad.restore_handover(store_ns::ByteSpan{corrupt.data(), corrupt.size()}).code == sync_ns::Code::Failed);
}

void test_m11_ssh_job_rollback() {
    store_ns::MemFs fs;
    std::unique_ptr<store_ns::Store> store;
    CHECK(store_ns::Store::open(fs, "m11_ssh", store_ns::OpenOptions{}, store).is_ok());

    sync_ns::SessionCursorEngine eng(*store);
    CHECK(eng.open().is_ok());
    CHECK(eng.register_session("emma", 1, true).is_ok());
    sync_ns::SessionActivityInputs in;
    in.session_id = 1;
    in.ai = "emma";
    in.open_turn = false;
    CHECK(eng.set_session_state(in).is_ok());
    CHECK(eng.activity_for(1) == sync_ns::Activity::Idle);

    CHECK(eng.start_ssh_job(sync_ns::SshJobRecord{"ssh-rb", 1, false, false}).is_ok());
    CHECK(eng.activity_for(1) == sync_ns::Activity::Working);
    store_ns::Bytes ho_before;
    CHECK(eng.save_handover(ho_before).is_ok());

    // Failed finish_ssh_job transact MUST roll back in-memory j.finished.
    fs.fail_next_sync(1);
    CHECK(eng.finish_ssh_job("ssh-rb").code == sync_ns::Code::Failed);
    fs.clear_faults();
    CHECK(eng.activity_for(1) == sync_ns::Activity::Working);
    store_ns::Bytes ho_after_fin_fail;
    CHECK(eng.save_handover(ho_after_fin_fail).is_ok());
    CHECK(ho_after_fin_fail == ho_before);

    // Reopen after the failed sync so collect reaches its own sync failure.
    store->abandon_lock_for_test();
    store.reset();
    fs.clean_reboot();
    CHECK(store_ns::Store::open(fs, "m11_ssh", {}, store).is_ok());
    sync_ns::SessionCursorEngine collector(*store);
    CHECK(collector.open().is_ok());
    CHECK(!store->failed());
    fs.fail_next_sync(1);
    CHECK(collector.collect_ssh_job("ssh-rb").code == sync_ns::Code::Failed);
    CHECK(store->failed());
    fs.clear_faults();
    CHECK(collector.activity_for(1) == sync_ns::Activity::Working);
    store_ns::Bytes ho_after_col_fail;
    CHECK(collector.save_handover(ho_after_col_fail).is_ok());
    CHECK(ho_after_col_fail == ho_before);

    // Reopen Store after sync failure (a failed commit latches Store failed until reopen),
    // verify handover restore still sees the uncollected job, and retry succeeds cleanly.
    store->abandon_lock_for_test();
    store.reset();
    fs.clean_reboot();
    std::unique_ptr<store_ns::Store> store2;
    CHECK(store_ns::Store::open(fs, "m11_ssh", store_ns::OpenOptions{}, store2).is_ok());
    sync_ns::SessionCursorEngine after(*store2);
    CHECK(after.restore_handover(store_ns::ByteSpan{ho_after_col_fail.data(), ho_after_col_fail.size()}).is_ok());
    CHECK(after.activity_for(1) == sync_ns::Activity::Working);
    CHECK(after.collect_ssh_job("ssh-rb").is_ok());
    CHECK(after.activity_for(1) == sync_ns::Activity::Idle);
}

int main(int argc, char** argv) {
    std::uint64_t seeds = 10000;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--seeds") == 0 && i + 1 < argc) {
            seeds = static_cast<std::uint64_t>(std::strtoull(argv[++i], nullptr, 10));
        }
    }

    std::uint64_t passed_seeds = 0;
    for (std::uint64_t seed = 1; seed <= seeds; ++seed) {
        SimRng rng(seed);
        SimClock clk;

        store_ns::MemFs fs;
        std::unique_ptr<store_ns::Store> store;
        CHECK(store_ns::Store::open(fs, "dst", store_ns::OpenOptions{}, store).is_ok());

        sync_ns::MemoryChannelPair channels;
        if (rng.coin(40)) {
            channels.set_max_read_chunk(static_cast<std::size_t>(5u + rng.uniform(48)));
        }

        sync_ns::ServerOptions sopt;
        sopt.max_chunk_bytes = static_cast<std::size_t>(64u + rng.uniform(128));
        auto srv = std::make_unique<sync_ns::ServerSync>(*store, channels.server_side(), sopt);

        std::uint64_t cmd_execs = 0;
        srv->set_command_handler([&](const sync_ns::SyncCommand& cmd, store_ns::Transaction& tx, sync_ns::CommandResult& r) {
            ++cmd_execs;
            auto pst = tx.put("cmd_log", std::to_string(cmd.cmd_seq), cmd.payload);
            if (!pst.is_ok()) return pst;
            r = sync_ns::CommandResult{cmd.cmd_seq, true, 0, cmd.payload};
            return store_ns::Status::ok();
        });
        CHECK(srv->start().is_ok());

        auto cursor = std::make_unique<sync_ns::SessionCursorEngine>(*store);
        CHECK(cursor->open(false).is_ok());
        CHECK(cursor->register_session("emma", 1, true).is_ok());

        sync_ns::SessionTranscriptSequencer transcript(*store);

        sync_ns::WindowOptions wopt;
        wopt.client_id = "win-dst";
        auto win = std::make_unique<sync_ns::WindowSync>(channels.window_side(), wopt);

        converge(*srv, *win);

        sync_ns::SessionActivityInputs in;
        in.session_id = 1;
        in.ai = "emma";
        bool has_own = false;
        bool has_ssh = false;
        bool has_wake = false;
        std::uint64_t expected_unique_cmds = 0;
        std::uint64_t cur_turn = 1;

        for (int step = 0; step < 6; ++step) {
            clk.advance(50u + rng.uniform(500));
            const std::uint32_t op = rng.uniform(7);

            if (op == 0) {
                // Streaming AI text + mid-turn command notice (R243)
                in.open_turn = true;
                in.child_agents = rng.uniform(18);
                CHECK(cursor->set_session_state(in).is_ok());
                CHECK(transcript.append_streaming_ai(1, cur_turn, "chunk-a ").is_ok());
                if (rng.coin(60)) {
                    // R243: Seal growing text BEFORE command execution!
                    CHECK(transcript.seal_growing_text_before_command(1, "/usage ok").is_ok());
                    if (rng.coin(70)) {
                        CHECK(transcript.append_streaming_ai(1, cur_turn, "chunk-after-cmd").is_ok());
                    }
                }
                if (rng.coin(40)) {
                    CHECK(transcript.finish_turn(1, cur_turn).is_ok());
                    in.open_turn = false;
                    ++cur_turn;
                    CHECK(cursor->set_session_state(in).is_ok());
                }
            } else if (op == 1) {
                // Durable pending waits (R239): own, ssh, wake, /goal
                const std::uint32_t wkind = rng.uniform(4);
                if (wkind == 0 && !has_own) {
                    CHECK(cursor->declare_ownership({"own-1", "emma", 1, "bench", false}).is_ok());
                    has_own = true;
                } else if (wkind == 1 && !has_ssh) {
                    CHECK(cursor->start_ssh_job({"ssh-1", 1, false, false}).is_ok());
                    has_ssh = true;
                } else if (wkind == 2 && !has_wake) {
                    CHECK(cursor->schedule_wake({"wk-1", "emma", "emma", 1, 0, false, false}).is_ok());
                    has_wake = true;
                } else {
                    in.goal = rng.coin(60) ? "finish-sprint" : "";
                    CHECK(cursor->set_session_state(in).is_ok());
                }
            } else if (op == 2) {
                // Out-of-order DeltaBatch frame injection or dropped delta outage!
                if (rng.coin(50)) {
                    store_ns::Writer bad;
                    bad.u64(win->applied_seq() + 5u);
                    bad.u64(win->applied_seq() + 6u);
                    bad.u32(0);
                    store_ns::Bytes frame =
                        sync_ns::wire::encode_frame(sync_ns::SyncVersion{}, sync_ns::wire::MsgType::DeltaBatch, bad.out());
                    channels.inject_server_to_window(sync_ns::kChannelState, frame);
                    (void)win->tick();
                    CHECK(srv->tick().is_ok());
                } else {
                    channels.set_outage(true);
                    CHECK(transcript.append_streaming_ai(1, cur_turn, "during-outage ").is_ok());
                    (void)srv->tick();
                    channels.drop_channel_queues(sync_ns::kChannelState);
                    channels.set_outage(false);
                    win->on_link_reconnected();
                }
            } else if (op == 3) {
                // Client command + duplicate replay injection (dedup by (client_id, cmd_seq))
                const std::string payload_s = "p-" + std::to_string(step);
                store_ns::ByteSpan sp(reinterpret_cast<const std::uint8_t*>(payload_s.data()), payload_s.size());
                std::uint64_t cseq = 0;
                CHECK(win->send_command("op", sp, &cseq).is_ok());
                ++expected_unique_cmds;
                CHECK(srv->tick().is_ok());
                if (rng.coin(50)) {
                    // Inject duplicate command frame with identical (client_id, cmd_seq)!
                    store_ns::Writer dup;
                    dup.str("win-dst");
                    dup.u64(cseq);
                    dup.str("op");
                    dup.bytes(sp);
                    store_ns::Bytes frame =
                        sync_ns::wire::encode_frame(sync_ns::SyncVersion{}, sync_ns::wire::MsgType::Command, dup.out());
                    channels.inject_window_to_server(sync_ns::kChannelCmd, frame);
                    CHECK(srv->tick().is_ok());
                }
                CHECK(win->tick().is_ok());
                (void)win->take_command_results();
            } else if (op == 4) {
                // Crash-restart mid-wait on Server (reset_ephemeral=true) + live Window handover!
                srv->stop();
                store_ns::Bytes win_ho;
                CHECK(win->save_handover(win_ho).is_ok());

                cursor = std::make_unique<sync_ns::SessionCursorEngine>(*store);
                CHECK(cursor->open(/*reset_ephemeral=*/true).is_ok());
                CHECK(cursor->eager_notes_loaded());
                in.open_turn = false;
                in.driver_starting = false;
                in.harness_busy = false;
                in.child_agents = 0;

                srv = std::make_unique<sync_ns::ServerSync>(*store, channels.server_side(), sopt);
                srv->set_command_handler([&](const sync_ns::SyncCommand& cmd, store_ns::Transaction& tx, sync_ns::CommandResult& r) {
                    ++cmd_execs;
                    auto pst = tx.put("cmd_log", std::to_string(cmd.cmd_seq), cmd.payload);
                    if (!pst.is_ok()) return pst;
                    r = sync_ns::CommandResult{cmd.cmd_seq, true, 0, cmd.payload};
                    return store_ns::Status::ok();
                });
                CHECK(srv->start().is_ok());

                win = std::make_unique<sync_ns::WindowSync>(channels.window_side(), wopt);
                CHECK(win->restore_handover(win_ho).is_ok());
            } else if (op == 5) {
                // Live ServerSync + SessionCursorEngine handover without dropping state
                store_ns::Bytes srv_ho;
                store_ns::Bytes cur_ho;
                CHECK(srv->save_handover(srv_ho).is_ok());
                CHECK(cursor->save_handover(cur_ho).is_ok());
                srv->stop();

                srv = std::make_unique<sync_ns::ServerSync>(*store, channels.server_side(), sopt);
                srv->set_command_handler([&](const sync_ns::SyncCommand& cmd, store_ns::Transaction& tx, sync_ns::CommandResult& r) {
                    ++cmd_execs;
                    auto pst = tx.put("cmd_log", std::to_string(cmd.cmd_seq), cmd.payload);
                    if (!pst.is_ok()) return pst;
                    r = sync_ns::CommandResult{cmd.cmd_seq, true, 0, cmd.payload};
                    return store_ns::Status::ok();
                });
                CHECK(srv->restore_handover(srv_ho).is_ok());
                CHECK(srv->start().is_ok());

                cursor = std::make_unique<sync_ns::SessionCursorEngine>(*store);
                CHECK(cursor->restore_handover(cur_ho).is_ok());
            } else {
                // Clear one pending wait if present
                if (has_own) {
                    CHECK(cursor->release_ownership("own-1").is_ok());
                    has_own = false;
                } else if (has_ssh) {
                    CHECK(cursor->finish_ssh_job("ssh-1").is_ok());
                    CHECK(cursor->collect_ssh_job("ssh-1").is_ok());
                    has_ssh = false;
                } else if (has_wake) {
                    CHECK(cursor->mark_wake_delivered("wk-1").is_ok());
                    has_wake = false;
                }
            }

            converge(*srv, *win);

            // Invariant 1: Replica sequence converges to store sequence (dedup-only tail excepted).
            CHECK(caught_up(*store, *win));

            // Invariant 2 (R239): Whenever any pending wait is active, cursor look MUST be Pulse (never Grey!).
            const bool any_wait = in.open_turn || in.child_agents > 0 || has_own || has_ssh || has_wake || !in.goal.empty();
            sync_ns::CursorState cstate = sync_ns::CursorState::None;
            const float row_w = 180.0f + static_cast<float>(rng.uniform(400));
            const sync_ns::KnightRiderCapMetadata cap =
                sync_ns::replicated_knight_rider_cap(*win, 1, sync_ns::LinkPhase::Connected, 0, row_w, &cstate);
            if (any_wait) {
                CHECK(sync_ns::cursor_look(cstate) == sync_ns::CursorLook::Pulse);
            } else {
                CHECK(sync_ns::cursor_look(cstate) == sync_ns::CursorLook::Grey);
            }

            // Invariant 3 (R245): Knight Rider width <= 1/2 row width + exact lamp + overflow accounting!
            if (cap.requested_agents > 0) {
                CHECK(cap.rendered_lamps >= 1);
                CHECK(cap.rendered_lamps + cap.overflow_agents == cap.requested_agents);
                CHECK(cap.clipped == (cap.overflow_agents > 0));
                CHECK(cap.bar_width_pt <= cap.max_bar_width_pt + 0.01f);
            } else {
                CHECK(cap.rendered_lamps == 0 && !cap.clipped);
            }

            // Invariant 4 (R243): Replicated transcript never leaves unsealed text before a command notice!
            CHECK(sync_ns::verify_replicated_r243_sealed(*win, 1));
        }

        // Command deduplication invariant: exact once-only execution on monotonically issued commands!
        CHECK(cmd_execs <= expected_unique_cmds);

        srv->stop();
        CHECK(store->close().is_ok());
        ++passed_seeds;
    }

    CHECK(passed_seeds == seeds);
    test_m26_cursor_handover_forward_compat();
    test_m11_ssh_job_rollback();
    std::printf("sync_dst_test: %llu seeds (%d checks) passed\n",
                static_cast<unsigned long long>(passed_seeds), g_checks.load());
    return 0;
}
