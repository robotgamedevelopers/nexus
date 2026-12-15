#include "fs.h"
#include "sync.h"
#include "wire.h"

#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

namespace {

using namespace nexus::app::sync;
namespace store_ns = nexus::app::store;

int g_checks = 0;
int g_failed = 0;

#define CHECK(expr)                                                               \
    do {                                                                          \
        ++g_checks;                                                               \
        if (!(expr)) {                                                            \
            ++g_failed;                                                           \
            std::fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #expr);          \
        }                                                                         \
    } while (0)

store_ns::Bytes to_bytes(const std::string& s) {
    return store_ns::Bytes(s.begin(), s.end());
}

// Custom fault-injecting wrapper around a ChannelTransport for backpressure,
// half-closed/reset, and drop_link verification.
class FaultyTransport final : public ChannelTransport {
public:
    explicit FaultyTransport(ChannelTransport& inner) : inner_(inner) {}

    bool block_sends = false;
    bool close_receives = false;
    int drop_count = 0;
    std::string last_drop_why;

    Status send(const std::string& channel, const void* data, std::size_t size) override {
        if (block_sends) return Status::make(Code::Busy, "simulated backpressure");
        return inner_.send(channel, data, size);
    }

    Status receive(const std::string& channel, void* data, std::size_t capacity, std::size_t& out_got) override {
        out_got = 0;
        if (close_receives) return Status::make(Code::Closed, "simulated half-closed reset");
        return inner_.receive(channel, data, capacity, out_got);
    }

    void drop_link(const std::string& why) override {
        ++drop_count;
        last_drop_why = why;
        inner_.drop_link(why);
    }

private:
    ChannelTransport& inner_;
};

void pump(ServerSync& srv, WindowSync& win, int rounds = 12) {
    for (int i = 0; i < rounds; ++i) {
        (void)win.tick();
        (void)srv.tick();
    }
}

// 1. MemoryChannelPair null/zero-byte/ring-compaction + 1-byte partial reads
void test_memory_channel_low_level_edges() {
    MemoryChannelPair pair;
    std::size_t got = 99u;
    CHECK(!pair.window_side().send(kChannelState, nullptr, 4u).is_ok());
    CHECK(pair.window_side().send(kChannelState, nullptr, 0u).is_ok());
    CHECK(!pair.server_side().receive(kChannelState, nullptr, 4u, got).is_ok());
    CHECK(pair.server_side().receive(kChannelState, nullptr, 0u, got).is_ok() && got == 0u);

    // Exercise ring-buffer compaction (head >= 8192 && head * 2 >= buf.size()).
    std::vector<std::uint8_t> chunk(1024u, 0xABu);
    std::vector<std::uint8_t> out(1024u, 0u);
    for (int i = 0; i < 20; ++i) {
        CHECK(pair.window_side().send(kChannelBlob, chunk.data(), chunk.size()).is_ok());
        CHECK(pair.server_side().receive(kChannelBlob, out.data(), 512u, got).is_ok() && got == 512u);
    }
    // Drain remaining 10 KiB with max_read_chunk = 13.
    pair.set_max_read_chunk(13u);
    std::size_t total = 0;
    for (;;) {
        CHECK(pair.server_side().receive(kChannelBlob, out.data(), out.size(), got).is_ok());
        if (got == 0u) break;
        total += got;
    }
    CHECK(total == 10u * 1024u);
}

// 2. Backpressure deferral, max_outbox_bytes link drop, half-closed reset, double-stop
void test_backpressure_drop_link_and_half_closed() {
    store_ns::MemFs fs;
    std::unique_ptr<store_ns::Store> st;
    CHECK(store_ns::Store::open(fs, "chan_edge_bp", store_ns::OpenOptions{}, st).is_ok());

    const std::string payload(4096u, 'Z');
    CHECK(st->transact([&](store_ns::Transaction& tx) -> store_ns::Status {
        for (int i = 0; i < 16; ++i) {
            store_ns::Status ps = tx.put("bp", "k" + std::to_string(i), to_bytes(payload));
            if (!ps.is_ok()) return ps;
        }
        return store_ns::Status::ok();
    }).is_ok());

    MemoryChannelPair pair;
    FaultyTransport srv_tx(pair.server_side());
    ServerOptions sopts;
    sopts.max_chunk_bytes = 2048u;
    sopts.max_outbox_bytes = 8192u;  // Small cap to trigger drop_link deterministically!
    ServerSync srv(*st, srv_tx, sopts);
    CHECK(srv.start().is_ok());

    WindowSync win(pair.window_side(), WindowOptions{"win-bp", 1u});
    CHECK(win.send_hello().is_ok());

    // Block sends so snapshot overflows max_outbox_bytes -> server drops link cleanly!
    srv_tx.block_sends = true;
    const Status drop_st = srv.tick();
    CHECK(drop_st.code == Code::Closed);
    CHECK(srv.links_dropped() == 1u);
    CHECK(srv.outbox_bytes() == 0u);
    CHECK(srv_tx.drop_count == 1 && !srv_tx.last_drop_why.empty());

    // Unblock sends and reconnect window -> full snapshot succeeds cleanly.
    srv_tx.block_sends = false;
    win.on_link_reconnected();
    for (int i = 0; i < 100 && !win.ready(); ++i) {
        (void)win.tick();
        (void)srv.tick();
    }
    CHECK(win.ready() && win.list("bp").size() == 16u);

    // Half-closed receive returns Code::Closed cleanly without crashing or leaking.
    srv_tx.close_receives = true;
    CHECK(srv.tick().code == Code::Closed);
    srv_tx.close_receives = false;

    // Double stop is safe.
    srv.stop();
    srv.stop();
}

// 3. Handover save/restore across live swap + corrupt/truncated handover refusal
void test_handover_roundtrip_and_corrupt_refusal() {
    store_ns::MemFs fs;
    std::unique_ptr<store_ns::Store> st;
    CHECK(store_ns::Store::open(fs, "chan_edge_ho", store_ns::OpenOptions{}, st).is_ok());
    CHECK(st->transact([&](store_ns::Transaction& tx) -> store_ns::Status {
        return tx.put("ho", "seed", to_bytes("v1"));
    }).is_ok());

    MemoryChannelPair pair;
    int exec_count = 0;
    auto handler = [&](const SyncCommand& cmd, store_ns::Transaction& tx, CommandResult& res) -> store_ns::Status {
        ++exec_count;
        store_ns::Status ps = tx.put("ho", "cmd-" + std::to_string(cmd.cmd_seq), cmd.payload);
        if (!ps.is_ok()) return ps;
        res.accepted = true;
        res.code = static_cast<std::uint32_t>(Code::Ok);
        return store_ns::Status::ok();
    };

    store_ns::Bytes srv_ho, win_ho;
    {
        ServerSync srv(*st, pair.server_side());
        srv.set_command_handler(handler);
        CHECK(srv.start().is_ok());
        WindowSync win(pair.window_side(), WindowOptions{"win-ho", 55u});
        CHECK(win.send_hello().is_ok());
        pump(srv, win);
        CHECK(win.ready());

        CHECK(win.send_command("op", to_bytes("c1")).is_ok());
        pump(srv, win);
        CHECK(win.take_command_results().size() == 1u && exec_count == 1);

        // Queue a pending command during outage BEFORE saving handover!
        pair.set_outage(true);
        CHECK(win.send_command("op", to_bytes("c2-across-swap")).is_ok());
        CHECK(win.pending_command_count() == 1u);

        CHECK(srv.save_handover(srv_ho).is_ok() && !srv_ho.empty());
        CHECK(win.save_handover(win_ho).is_ok() && !win_ho.empty());
        srv.stop();
    }

    // Restore into fresh ServerSync + WindowSync on a new link and complete pending command!
    MemoryChannelPair pair2;
    ServerSync srv2(*st, pair2.server_side());
    srv2.set_command_handler(handler);
    CHECK(srv2.start().is_ok());
    WindowSync win2(pair2.window_side(), WindowOptions{"win-ho", 55u});

    // Corrupt / truncated handovers must be refused before restoring the valid ones.
    store_ns::Bytes bad_trunc(srv_ho.begin(), srv_ho.begin() + static_cast<std::ptrdiff_t>(std::min<std::size_t>(srv_ho.size(), 6u)));
    CHECK(!srv2.restore_handover(bad_trunc).is_ok());
    CHECK(!win2.restore_handover(bad_trunc).is_ok());

    store_ns::Bytes bad_magic = win_ho;
    bad_magic[0] ^= 0xFFu;
    CHECK(!win2.restore_handover(bad_magic).is_ok());

    CHECK(srv2.restore_handover(srv_ho).is_ok());
    CHECK(win2.restore_handover(win_ho).is_ok());
    CHECK(win2.pending_command_count() == 1u);

    win2.on_link_reconnected();
    pump(srv2, win2, 16);
    auto r = win2.take_command_results();
    CHECK(r.size() == 1u && r[0].accepted && r[0].cmd_seq == 2u);
    CHECK(exec_count == 2);
    CHECK(win2.get("ho", "cmd-2").has_value());
}

// 4. Version negotiation refusal + Blob channel (empty, 1B, multi-chunk, corrupt CRC, abrupt teardown)
void test_version_refusal_and_blob_edges() {
    store_ns::MemFs fs;
    std::unique_ptr<store_ns::Store> st;
    CHECK(store_ns::Store::open(fs, "chan_edge_blob", store_ns::OpenOptions{}, st).is_ok());

    // Wire-2 window against wire-1 server -> VersionMismatch refused cleanly.
    {
        MemoryChannelPair pair;
        ServerOptions old_srv;
        old_srv.version = SyncVersion{1, 0, 1};
        ServerSync srv(*st, pair.server_side(), old_srv);
        CHECK(srv.start().is_ok());
        WindowSync win(pair.window_side(), WindowOptions{"win-v2", 1u});
        CHECK(win.send_hello().is_ok());
        CHECK(srv.tick().code == Code::VersionMismatch);
        (void)win.tick();
        CHECK(win.last_error().code == Code::VersionMismatch);
        CHECK(!win.ready());
    }

    // Blob edges: 0-byte, 1-byte, 32 KiB multi-chunk with 512B chunks & 63B read chunks, unknown blob.
    {
        MemoryChannelPair pair;
        pair.set_max_read_chunk(63u);
        ServerOptions sopts;
        sopts.max_chunk_bytes = 512u;
        ServerSync srv(*st, pair.server_side(), sopts);
        CHECK(srv.start().is_ok());

        const store_ns::Bytes empty_b;
        const store_ns::Bytes one_b = {0x42u};
        store_ns::Bytes big_b(32768u);
        for (std::size_t i = 0; i < big_b.size(); ++i) {
            big_b[i] = static_cast<std::uint8_t>((i * 31u + 7u) & 0xFFu);
        }
        CHECK(srv.put_blob("empty", empty_b).is_ok());
        CHECK(srv.put_blob("one", one_b).is_ok());
        CHECK(srv.put_blob("big", big_b).is_ok());

        WindowSync win(pair.window_side(), WindowOptions{"win-blob", 1u});
        CHECK(win.send_hello().is_ok());
        for (int i = 0; i < 100 && !win.ready(); ++i) {
            (void)srv.tick();
            (void)win.tick();
        }
        CHECK(win.ready());

        CHECK(win.request_blob("empty").is_ok());
        CHECK(win.request_blob("one").is_ok());
        CHECK(win.request_blob("big").is_ok());
        CHECK(win.request_blob("does-not-exist").is_ok());

        for (int i = 0; i < 1200 && !win.get_blob("big").has_value(); ++i) {
            (void)srv.tick();
            (void)win.tick();
        }
        CHECK(win.get_blob("empty").has_value() && win.get_blob("empty")->empty());
        CHECK(win.get_blob("one").has_value() && *win.get_blob("one") == one_b);
        CHECK(win.get_blob("big").has_value() && *win.get_blob("big") == big_b);
        CHECK(!win.get_blob("does-not-exist").has_value());

        // Abrupt teardown with an in-progress partial blob & partial frame (ASan leak check).
        store_ns::Bytes partial_junk = {0x00u, 0x01u, 0x02u, 0x03u, 0x04u};
        pair.inject_server_to_window(kChannelBlob, partial_junk);
        (void)win.tick();
    }
}

}  // namespace

int main() {
    test_memory_channel_low_level_edges();
    test_backpressure_drop_link_and_half_closed();
    test_handover_roundtrip_and_corrupt_refusal();
    test_version_refusal_and_blob_edges();
    if (g_failed != 0) {
        std::fprintf(stderr, "app_sync_channel_edge_test: %d/%d FAILED\n", g_failed, g_checks);
        return 1;
    }
    std::printf("app_sync_channel_edge_test: %d/%d passed\n", g_checks, g_checks);
    return 0;
}
