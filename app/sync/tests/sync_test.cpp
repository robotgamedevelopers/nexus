#include "wire.h"

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace sync_ns = nexus::app::sync;
namespace store_ns = nexus::app::store;

namespace {

std::atomic<int> g_checks{0};

void fail_at(const char* expr, int line) {
    std::fprintf(stderr, "CHECK FAILED at line %d: %s\n", line, expr);
    std::abort();
}

#define CHECK(expr)                                        \
    do {                                                   \
        g_checks.fetch_add(1, std::memory_order_relaxed);  \
        if (!(expr)) fail_at(#expr, __LINE__);             \
    } while (false)

store_ns::Bytes bytes_of(const std::string& s) { return store_ns::Bytes(s.begin(), s.end()); }
std::string str_of(const store_ns::Bytes& b) { return std::string(b.begin(), b.end()); }

void pump(sync_ns::ServerSync& srv, sync_ns::WindowSync& win, int rounds = 6) {
    for (int i = 0; i < rounds; ++i) {
        CHECK(win.tick().is_ok());
        CHECK(srv.tick().is_ok());
        CHECK(win.tick().is_ok());
    }
}

void test_initial_snapshot_chunking_and_live_deltas() {
    store_ns::MemFs fs;
    std::unique_ptr<store_ns::Store> store;
    CHECK(store_ns::Store::open(fs, "s1", store_ns::OpenOptions{}, store).is_ok());

    for (int i = 0; i < 12; ++i) {
        CHECK(store->transact([&](store_ns::Transaction& tx) {
            return tx.put("cards", "c" + std::to_string(i), bytes_of("payload-" + std::to_string(i)));
        }).is_ok());
    }
    CHECK(store->transact([&](store_ns::Transaction& tx) {
        return tx.put("config", "mode", bytes_of("max-width"));
    }).is_ok());

    sync_ns::MemoryChannelPair channels;
    channels.set_max_read_chunk(17);  // Arbitrary tiny partial reads across frame boundaries!

    sync_ns::ServerOptions sopt;
    sopt.max_chunk_bytes = 64;  // Forces multiple SnapshotChunk messages
    sync_ns::ServerSync srv(*store, channels.server_side(), sopt);
    CHECK(srv.start().is_ok());

    sync_ns::WindowOptions wopt;
    wopt.client_id = "win-a";
    sync_ns::WindowSync win(channels.window_side(), wopt);

    std::uint64_t watch_last_seq = 0;
    std::vector<std::string> watched_keys;
    auto wid = win.watch(store_ns::WatchFilter{"cards", ""}, [&](const store_ns::WatchBatch& b) {
        watch_last_seq = b.tx_seq;
        // Verify watch callback can safely query WindowSync without deadlocking mu_!
        CHECK(win.applied_seq() == b.tx_seq);
        for (const auto& ev : b.events) watched_keys.push_back(ev.key);
    });

    pump(srv, win, 20);
    CHECK(win.ready());
    CHECK(win.applied_seq() == store->seq());
    CHECK(srv.snapshots_sent() == 1);
    CHECK(win.snapshots_applied() == 1);
    CHECK(win.list("cards").size() == 12);
    CHECK(str_of(win.get("config", "mode")->value) == "max-width");
    CHECK(watch_last_seq == 13);

    // Live multi-record atomic transaction delta
    watched_keys.clear();
    CHECK(store->transact([&](store_ns::Transaction& tx) {
        CHECK(tx.put("cards", "c100", bytes_of("new-card")).is_ok());
        CHECK(tx.erase("cards", "c0").is_ok());
        return tx.put("runs", "r1", bytes_of("running"));
    }).is_ok());

    pump(srv, win, 10);
    CHECK(win.applied_seq() == 14);
    CHECK(srv.snapshots_sent() == 1);
    CHECK(srv.deltas_sent() == 1);
    CHECK(win.deltas_applied() == 1);
    CHECK(!win.get("cards", "c0").has_value());
    CHECK(str_of(win.get("cards", "c100")->value) == "new-card");
    CHECK(str_of(win.get("runs", "r1")->value) == "running");
    CHECK(watched_keys.size() == 2);

    win.unwatch(wid);
}

void test_outage_catchup_and_compaction_snapshot_fallback() {
    store_ns::MemFs fs;
    store_ns::OpenOptions sopt;
    sopt.max_history_entries = 4;
    std::unique_ptr<store_ns::Store> store;
    CHECK(store_ns::Store::open(fs, "s2", sopt, store).is_ok());

    sync_ns::MemoryChannelPair channels;
    sync_ns::ServerSync srv(*store, channels.server_side());
    CHECK(srv.start().is_ok());

    sync_ns::WindowSync win(channels.window_side());
    pump(srv, win);
    CHECK(win.ready() && win.applied_seq() == 0);

    // Outage while 2 transactions commit (within history retention)
    channels.set_outage(true);
    CHECK(store->transact([&](store_ns::Transaction& tx) { return tx.put("cards", "a", bytes_of("1")); }).is_ok());
    CHECK(store->transact([&](store_ns::Transaction& tx) { return tx.put("cards", "b", bytes_of("2")); }).is_ok());
    channels.drop_channel_queues(sync_ns::kChannelState);
    channels.set_outage(false);
    win.on_link_reconnected();

    pump(srv, win);
    CHECK(win.applied_seq() == 2);
    CHECK(srv.snapshots_sent() == 0);  // Caught up strictly incrementally!
    CHECK(srv.deltas_sent() == 2);

    // Outage while history trims past applied_seq -> must fall back to atomic snapshot
    channels.set_outage(true);
    for (int i = 0; i < 8; ++i) {
        CHECK(store->transact([&](store_ns::Transaction& tx) {
            return tx.put("cards", "x" + std::to_string(i), bytes_of(std::to_string(i)));
        }).is_ok());
    }
    CHECK(store->compact().is_ok());
    CHECK(store->history_floor_seq() > win.applied_seq() + 1);
    channels.drop_channel_queues(sync_ns::kChannelState);
    channels.set_outage(false);
    win.on_link_reconnected();

    pump(srv, win);
    CHECK(win.applied_seq() == store->seq());
    CHECK(srv.snapshots_sent() == 1);
    CHECK(win.get("cards", "x7").has_value());

    // Corrupt / gapped DeltaBatch injection must refuse OutOfOrder without altering replica!
    store_ns::Writer wg;
    wg.u64(win.applied_seq() + 5);
    wg.u64(win.applied_seq() + 6);
    wg.u32(1);
    wg.u8(static_cast<std::uint8_t>(store_ns::HistoryOp::Put));
    wg.str("cards");
    wg.str("evil");
    wg.u64(999);
    wg.u16(1); wg.u16(0); wg.u16(1);
    wg.bytes(bytes_of("bad"));
    channels.inject_server_to_window(
        sync_ns::kChannelState,
        sync_ns::wire::encode_frame(sync_ns::SyncVersion{}, sync_ns::wire::MsgType::DeltaBatch, wg.out()));
    CHECK(win.tick().is_ok());  // Returns ok while absorbing ResyncRequest path; refusal tracked!
    CHECK(win.out_of_order_refusals() == 1);
    CHECK(!win.get("cards", "evil").has_value());
}

void test_handover_zero_resync_and_idempotent_commands() {
    store_ns::MemFs fs;
    std::unique_ptr<store_ns::Store> store;
    CHECK(store_ns::Store::open(fs, "s3", store_ns::OpenOptions{}, store).is_ok());

    sync_ns::MemoryChannelPair channels;
    auto srv = std::make_unique<sync_ns::ServerSync>(*store, channels.server_side());
    int real_executions = 0;
    auto handler = [&](const sync_ns::SyncCommand& cmd, store_ns::Store& st) {
        ++real_executions;
        sync_ns::CommandResult res;
        res.cmd_seq = cmd.cmd_seq;
        res.accepted = st.transact([&](store_ns::Transaction& tx) {
            return tx.put("cmds", cmd.name + ":" + std::to_string(cmd.cmd_seq), cmd.payload);
        }).is_ok();
        res.code = res.accepted ? 0u : 1u;
        res.payload = bytes_of("ack-" + std::to_string(cmd.cmd_seq));
        return res;
    };
    srv->set_command_handler(handler);
    CHECK(srv->start().is_ok());

    sync_ns::WindowOptions win_opts;
    win_opts.client_id = "w-swap";
    auto win = std::make_unique<sync_ns::WindowSync>(channels.window_side(), win_opts);
    pump(*srv, *win);

    // Send command 1 & verify execution
    std::uint64_t seq1 = 0;
    CHECK(win->send_command("prompt", bytes_of("hello"), &seq1).is_ok());
    pump(*srv, *win);
    CHECK(real_executions == 1 && srv->executed_cmds() == 1);
    auto acks = win->take_command_results();
    CHECK(acks.size() == 1 && acks[0].cmd_seq == 1 && str_of(acks[0].payload) == "ack-1");

    // Queue command 2 BEFORE outage so it stays pending, then snapshot WindowSync handover!
    channels.set_outage(true);
    std::uint64_t seq2 = 0;
    CHECK(win->send_command("prompt", bytes_of("during-swap"), &seq2).is_ok());
    CHECK(seq2 == 2 && win->pending_command_count() == 1);

    store_ns::Bytes win_ho, srv_ho;
    CHECK(win->save_handover(win_ho).is_ok());
    CHECK(srv->save_handover(srv_ho).is_ok());
    std::uint64_t pre_swap_snaps = srv->snapshots_sent();

    // Commit another server record while BOTH application sides hot-swap!
    CHECK(store->transact([&](store_ns::Transaction& tx) {
        return tx.put("cards", "mid-swap", bytes_of("ok"));
    }).is_ok());

    srv->stop();
    srv = std::make_unique<sync_ns::ServerSync>(*store, channels.server_side());
    srv->set_command_handler(handler);
    CHECK(srv->restore_handover(srv_ho).is_ok());
    CHECK(srv->start().is_ok());

    win = std::make_unique<sync_ns::WindowSync>(channels.window_side());
    CHECK(win->restore_handover(win_ho).is_ok());
    CHECK(win->pending_command_count() == 1);
    channels.set_outage(false);

    pump(*srv, *win);
    CHECK(win->applied_seq() == store->seq());
    CHECK(srv->snapshots_sent() == pre_swap_snaps);  // Zero full snapshot resync across Engine swap!
    CHECK(real_executions == 2);
    CHECK(win->pending_command_count() == 0);
    auto acks2 = win->take_command_results();
    CHECK(acks2.size() == 1 && acks2[0].cmd_seq == 2 && str_of(acks2[0].payload) == "ack-2");

    // Duplicate retry of cmd_seq 1 & 2 MUST dedup without re-running handler!
    for (std::uint64_t dup = 1; dup <= 2; ++dup) {
        store_ns::Writer wc;
        wc.str("w-swap");
        wc.u64(dup);
        wc.str("prompt");
        wc.bytes(bytes_of("retry"));
        channels.inject_window_to_server(
            sync_ns::kChannelCmd,
            sync_ns::wire::encode_frame(sync_ns::SyncVersion{}, sync_ns::wire::MsgType::Command, wc.out()));
    }
    pump(*srv, *win);
    CHECK(real_executions == 2);
    CHECK(srv->deduped_cmds() == 2);
}

void test_blobs_and_version_mismatch_refusals() {
    store_ns::MemFs fs;
    std::unique_ptr<store_ns::Store> store;
    CHECK(store_ns::Store::open(fs, "s4", store_ns::OpenOptions{}, store).is_ok());

    sync_ns::MemoryChannelPair channels;
    sync_ns::ServerOptions sopt;
    sopt.max_chunk_bytes = 50;
    sync_ns::ServerSync srv(*store, channels.server_side(), sopt);
    CHECK(srv.start().is_ok());

    std::string big_blob(230, 'B');
    CHECK(srv.put_blob("logo.png", bytes_of(big_blob)).is_ok());

    sync_ns::WindowSync win(channels.window_side());
    pump(srv, win);
    CHECK(win.request_blob("logo.png").is_ok());
    pump(srv, win);
    auto got_blob = win.get_blob("logo.png");
    CHECK(got_blob.has_value() && str_of(*got_blob) == big_blob);

    // Tampered handover CRC fails
    store_ns::Bytes ho;
    CHECK(win.save_handover(ho).is_ok());
    ho[ho.size() / 2] ^= 0x42u;
    sync_ns::WindowSync win_bad(channels.window_side());
    CHECK(win_bad.restore_handover(ho).code == sync_ns::Code::Failed);

    // Incompatible major wire version refused cleanly on BOTH handover & live wire
    sync_ns::WindowOptions old_opt;
    old_opt.version.wire_major = 1;
    old_opt.version.min_reader_major = 1;
    sync_ns::WindowSync win_v1(channels.window_side(), old_opt);
    CHECK(win_v1.save_handover(ho).is_ok());

    sync_ns::WindowOptions new_opt;
    new_opt.version.wire_major = 2;
    new_opt.version.min_reader_major = 2;
    sync_ns::MemoryChannelPair pair2;
    sync_ns::WindowSync win_v2(pair2.window_side(), new_opt);
    CHECK(win_v2.restore_handover(ho).code == sync_ns::Code::VersionMismatch);

    sync_ns::ServerSync srv_v1(*store, pair2.server_side());
    CHECK(srv_v1.start().is_ok());
    CHECK(win_v2.tick().is_ok());
    CHECK(srv_v1.tick().code == sync_ns::Code::VersionMismatch);
    CHECK(win_v2.tick().code == sync_ns::Code::VersionMismatch);
}

void test_functional_posix_or_win32_store_sync() {
    auto dir = std::filesystem::current_path() / "a10_sync_func_store";
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);

    auto fs = store_ns::make_os_fs();
    std::unique_ptr<store_ns::Store> store;
    CHECK(store_ns::Store::open(*fs, dir.string(), store_ns::OpenOptions{}, store).is_ok());

    sync_ns::MemoryChannelPair channels;
    sync_ns::ServerSync srv(*store, channels.server_side());
    CHECK(srv.start().is_ok());
    sync_ns::WindowSync win(channels.window_side());

    CHECK(store->transact([&](store_ns::Transaction& tx) {
        return tx.put("sessions", "s1", bytes_of("active"));
    }).is_ok());
    pump(srv, win);
    CHECK(win.applied_seq() == 1 && str_of(win.get("sessions", "s1")->value) == "active");

    srv.stop();
    CHECK(store->close().is_ok());
    std::filesystem::remove_all(dir);
}

}  // namespace

int main(int argc, char** argv) {
    bool do_unit = true, do_func = true;
    if (argc > 1) {
        std::string a = argv[1];
        if (a == "--unit") do_func = false;
        else if (a == "--functional") do_unit = false;
    }
    if (do_unit) {
        test_initial_snapshot_chunking_and_live_deltas();
        test_outage_catchup_and_compaction_snapshot_fallback();
        test_handover_zero_resync_and_idempotent_commands();
        test_blobs_and_version_mismatch_refusals();
    }
    if (do_func) {
        test_functional_posix_or_win32_store_sync();
    }
    if (g_checks.load() == 0) return 1;
    std::printf("sync: %d checks, 0 failed\n", g_checks.load());
    return 0;
}
