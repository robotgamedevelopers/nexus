#include "fs.h"
#include "prompt_outbox.h"
#include "sync.h"

#include <cstdio>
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

std::string from_bytes(const store_ns::Bytes& b) {
    return std::string(b.begin(), b.end());
}

void pump(ServerSync& srv, WindowSync& win, int rounds = 10) {
    for (int i = 0; i < rounds; ++i) {
        (void)win.tick();
        (void)srv.tick();
    }
}

// 1. Multi-client concurrent sessions on one A2 Store: independent cmd_seq & epochs,
//    one client disconnects while another submits commands, then reconnects and catches up.
void test_multi_client_concurrent_and_disconnect() {
    store_ns::MemFs fs;
    std::unique_ptr<store_ns::Store> st;
    CHECK(store_ns::Store::open(fs, "srv_edge_multi", store_ns::OpenOptions{}, st).is_ok());

    MemoryChannelPair pair_a, pair_b;
    ServerSync srv_a(*st, pair_a.server_side());
    ServerSync srv_b(*st, pair_b.server_side());

    auto make_handler = []() {
        return [](const SyncCommand& cmd, store_ns::Transaction& tx, CommandResult& res) -> store_ns::Status {
            if (cmd.name != "kv.put") {
                res.accepted = false;
                res.code = static_cast<std::uint32_t>(Code::Refused);
                return store_ns::Status::ok();
            }
            const std::string key = cmd.client_id + ":" + std::to_string(cmd.cmd_seq);
            store_ns::Status ps = tx.put("kv", key, cmd.payload);
            if (!ps.is_ok()) return ps;
            res.accepted = true;
            res.code = static_cast<std::uint32_t>(Code::Ok);
            res.payload = to_bytes(key);
            return store_ns::Status::ok();
        };
    };
    srv_a.set_command_handler(make_handler());
    srv_b.set_command_handler(make_handler());
    CHECK(srv_a.start().is_ok());
    CHECK(srv_b.start().is_ok());

    WindowSync win_a(pair_a.window_side(), WindowOptions{"client-A", 101u});
    WindowSync win_b(pair_b.window_side(), WindowOptions{"client-B", 202u});
    CHECK(win_a.send_hello().is_ok());
    CHECK(win_b.send_hello().is_ok());
    pump(srv_a, win_a);
    pump(srv_b, win_b);
    CHECK(win_a.ready() && win_b.ready());

    // Both clients submit independently.
    CHECK(win_a.send_command("kv.put", to_bytes("a1")).is_ok());
    CHECK(win_b.send_command("kv.put", to_bytes("b1")).is_ok());
    pump(srv_a, win_a);
    pump(srv_b, win_b);
    pump(srv_a, win_a);

    auto res_a = win_a.take_command_results();
    auto res_b = win_b.take_command_results();
    CHECK(res_a.size() == 1u && res_a[0].accepted);
    CHECK(res_b.size() == 1u && res_b[0].accepted);
    CHECK(win_a.get("kv", "client-B:1").has_value());
    CHECK(win_b.get("kv", "client-A:1").has_value());

    // Client A goes into outage while Client B submits 5 commands.
    pair_a.set_outage(true);
    for (int i = 2; i <= 6; ++i) {
        CHECK(win_b.send_command("kv.put", to_bytes("b" + std::to_string(i))).is_ok());
    }
    pump(srv_b, win_b, 12);
    CHECK(win_b.take_command_results().size() == 5u);

    // Client A reconnects and submits its own cmd_seq=2; must catch up all 5 B writes + its own.
    pair_a.set_outage(false);
    win_a.on_link_reconnected();
    CHECK(win_a.send_command("kv.put", to_bytes("a2")).is_ok());
    pump(srv_a, win_a, 14);
    pump(srv_b, win_b, 14);

    auto res_a2 = win_a.take_command_results();
    CHECK(res_a2.size() == 1u && res_a2[0].accepted && res_a2[0].cmd_seq == 2u);
    CHECK(win_a.get("kv", "client-B:6").has_value());
    CHECK(from_bytes(win_a.get("kv", "client-B:6")->value) == "b6");
    CHECK(win_b.get("kv", "client-A:2").has_value());
    CHECK(from_bytes(win_b.get("kv", "client-A:2")->value) == "a2");
}

// 2. Connection binding conflict + rapid epoch takeover (higher, equal, lower epochs).
void test_connection_binding_and_epoch_takeover() {
    store_ns::MemFs fs;
    std::unique_ptr<store_ns::Store> st;
    CHECK(store_ns::Store::open(fs, "srv_edge_epoch", store_ns::OpenOptions{}, st).is_ok());

    MemoryChannelPair pair;
    ServerSync srv(*st, pair.server_side());
    int exec_count = 0;
    srv.set_command_handler([&](const SyncCommand& cmd, store_ns::Transaction& tx, CommandResult& res) -> store_ns::Status {
        ++exec_count;
        store_ns::Status ps = tx.put("ep", cmd.client_id + ":" + std::to_string(cmd.client_epoch) + ":" + std::to_string(cmd.cmd_seq), cmd.payload);
        if (!ps.is_ok()) return ps;
        res.accepted = true;
        res.code = static_cast<std::uint32_t>(Code::Ok);
        res.payload = to_bytes(std::to_string(exec_count));
        return store_ns::Status::ok();
    });
    srv.set_active_connection(1u);
    CHECK(srv.start().is_ok());

    // Epoch 10 connects on conn 1 and executes cmd_seq 1, 2.
    {
        WindowSync w1(pair.window_side(), WindowOptions{"same-win", 10u});
        CHECK(w1.send_hello().is_ok());
        pump(srv, w1);
        CHECK(w1.ready());
        CHECK(w1.send_command("op", to_bytes("e10-1")).is_ok());
        CHECK(w1.send_command("op", to_bytes("e10-2")).is_ok());
        pump(srv, w1);
        CHECK(w1.take_command_results().size() == 2u);
        CHECK(exec_count == 2);
    }

    // Attempt to bind same client_id on conn 2 while conn 1 is still bound -> REFUSED.
    CHECK(!srv.bind_connection(2u, "same-win").is_ok());
    // Attempt to bind a different client_id on conn 1 -> REFUSED.
    CHECK(!srv.bind_connection(1u, "impostor").is_ok());

    // Legitimate unbind of conn 1 -> takeover on conn 2 with higher epoch 20.
    srv.unbind_connection(1u);
    srv.set_active_connection(2u);
    {
        WindowSync w2(pair.window_side(), WindowOptions{"same-win", 20u});
        CHECK(w2.send_hello().is_ok());
        pump(srv, w2);
        CHECK(w2.ready());
        CHECK(w2.send_command("op", to_bytes("e20-1")).is_ok());
        pump(srv, w2);
        auto r = w2.take_command_results();
        CHECK(r.size() == 1u && r[0].accepted && exec_count == 3);
    }

    // Reconnect with EQUAL epoch 20 on conn 3 after restart -> durable dedup hydrates last_cmd_seq=1!
    srv.stop();
    ServerSync srv2(*st, pair.server_side());
    srv2.set_command_handler([&](const SyncCommand&, store_ns::Transaction&, CommandResult& res) -> store_ns::Status {
        ++exec_count;
        res.accepted = true;
        return store_ns::Status::ok();
    });
    srv2.set_active_connection(3u);
    CHECK(srv2.start().is_ok());
    {
        WindowSync w2_again(pair.window_side(), WindowOptions{"same-win", 20u});
        CHECK(w2_again.send_hello().is_ok());
        pump(srv2, w2_again);
        CHECK(w2_again.ready());
        // cmd_seq=1 was already watermark-drained by w2, so a duplicate incarnation resending
        // cmd_seq=1 under same epoch 20 hits durable dedup with AckEvicted (exec_count stays 3)!
        CHECK(w2_again.send_command("op", to_bytes("e20-1-dup")).is_ok());
        pump(srv2, w2_again);
        auto r = w2_again.take_command_results();
        CHECK(r.size() == 1u && !r[0].accepted && r[0].code == static_cast<std::uint32_t>(Code::AckEvicted));
        CHECK(exec_count == 3);
        CHECK(srv2.deduped_cmds() >= 1u);
    }
}

// 3. Large snapshot & delta bursts + rapid put/erase churn + partial-frame reads across reconnects.
void test_large_snapshot_delta_churn_and_partial_reads() {
    store_ns::MemFs fs;
    std::unique_ptr<store_ns::Store> st;
    CHECK(store_ns::Store::open(fs, "srv_edge_churn", store_ns::OpenOptions{}, st).is_ok());

    // Pre-populate 120 records with 2 KiB values.
    const std::string big_val(2048u, 'X');
    CHECK(st->transact([&](store_ns::Transaction& tx) -> store_ns::Status {
        for (int i = 0; i < 120; ++i) {
            store_ns::Status ps = tx.put("bulk", "k" + std::to_string(i), to_bytes(big_val + std::to_string(i)));
            if (!ps.is_ok()) return ps;
        }
        return store_ns::Status::ok();
    }).is_ok());

    MemoryChannelPair pair;
    pair.set_max_read_chunk(127u);  // Force partial-frame reads!
    ServerOptions sopts;
    sopts.max_chunk_bytes = 512u;   // Force many snapshot chunks!
    ServerSync srv(*st, pair.server_side(), sopts);
    CHECK(srv.start().is_ok());

    WindowSync win(pair.window_side(), WindowOptions{"win-churn", 1u});
    CHECK(win.send_hello().is_ok());
    for (int i = 0; i < 600 && !win.ready(); ++i) {
        (void)srv.tick();
        (void)win.tick();
    }
    CHECK(win.ready());
    CHECK(srv.snapshots_sent() >= 1u);
    CHECK(win.list("bulk").size() == 120u);

    // Rapid put/erase churn: erase 0..49, overwrite 50..89, add 120..149.
    for (int i = 0; i < 50; ++i) {
        CHECK(st->transact([&](store_ns::Transaction& tx) -> store_ns::Status {
            return tx.erase("bulk", "k" + std::to_string(i));
        }).is_ok());
    }
    for (int i = 50; i < 90; ++i) {
        CHECK(st->transact([&](store_ns::Transaction& tx) -> store_ns::Status {
            return tx.put("bulk", "k" + std::to_string(i), to_bytes("updated-" + std::to_string(i)));
        }).is_ok());
    }
    for (int i = 120; i < 150; ++i) {
        CHECK(st->transact([&](store_ns::Transaction& tx) -> store_ns::Status {
            return tx.put("bulk", "k" + std::to_string(i), to_bytes("added-" + std::to_string(i)));
        }).is_ok());
    }

    // Reconnect mid-churn and pump until converged.
    win.on_link_reconnected();
    for (int i = 0; i < 1200 && win.applied_seq() < st->seq(); ++i) {
        (void)win.tick();
        (void)srv.tick();
    }
    CHECK(win.applied_seq() == st->seq());
    CHECK(win.list("bulk").size() == 100u);  // 120 - 50 + 30
    CHECK(!win.get("bulk", "k0").has_value());
    CHECK(!win.get("bulk", "k49").has_value());
    CHECK(win.get("bulk", "k50").has_value() && from_bytes(win.get("bulk", "k50")->value) == "updated-50");
    CHECK(win.get("bulk", "k149").has_value() && from_bytes(win.get("bulk", "k149")->value) == "added-149");
}

// 4. Transactional rollback on failed handler + parked commands before hello.
void test_tx_rollback_and_parked_commands_before_hello() {
    store_ns::MemFs fs;
    std::unique_ptr<store_ns::Store> st;
    CHECK(store_ns::Store::open(fs, "srv_edge_rollback", store_ns::OpenOptions{}, st).is_ok());

    MemoryChannelPair pair;
    ServerSync srv(*st, pair.server_side());
    int fail_handler_calls = 0;
    srv.set_command_handler([&](const SyncCommand& cmd, store_ns::Transaction& tx, CommandResult& res) -> store_ns::Status {
        if (cmd.name == "tx.fail") {
            ++fail_handler_calls;
            // Write into store AND prompt outbox inside tx, then fail -> BOTH must roll back!
            CHECK(tx.put("dirty", "must_not_exist", to_bytes("partial")).is_ok());
            std::string req_id;
            CHECK(enqueue_prompt_in_tx(tx, cmd, {"1", "should rollback"}, req_id).is_ok());
            return store_ns::Status::failed("forced handler failure");
        }
        if (cmd.name == "tx.refuse") {
            res.accepted = false;
            res.code = static_cast<std::uint32_t>(Code::NotFound);
            res.payload = to_bytes("missing");
            return store_ns::Status::ok();
        }
        CHECK(tx.put("clean", std::to_string(cmd.cmd_seq), cmd.payload).is_ok());
        res.accepted = true;
        res.code = static_cast<std::uint32_t>(Code::Ok);
        return store_ns::Status::ok();
    });
    CHECK(srv.start().is_ok());

    WindowSync win(pair.window_side(), WindowOptions{"win-rb", 33u});
    CHECK(win.send_hello().is_ok());
    pump(srv, win);
    CHECK(win.ready());

    // 1) Failing tx command -> rolls back all writes, records durable Failed ack!
    CHECK(win.send_command("tx.fail", to_bytes("x")).is_ok());
    (void)srv.tick();
    pair.drop_channel_queues(kChannelCmd);  // Drop Failed ack so window resends!
    win.on_link_reconnected();
    pump(srv, win);

    auto r1 = win.take_command_results();
    CHECK(r1.size() == 1u && !r1[0].accepted && r1[0].code == static_cast<std::uint32_t>(Code::Failed));
    CHECK(fail_handler_calls == 1);  // Durable Failed ack prevented re-execution!
    CHECK(!st->get("dirty", "must_not_exist").has_value());
    CHECK(st->list(kKindPromptOutbox, "p/").empty());
    CHECK(!win.get("dirty", "must_not_exist").has_value());

    // 2) Refused command (NotFound) + subsequent accepted command stay strictly in-order.
    CHECK(win.send_command("tx.refuse", to_bytes("y")).is_ok());
    CHECK(win.send_command("tx.ok", to_bytes("z")).is_ok());
    pump(srv, win);
    auto r2 = win.take_command_results();
    CHECK(r2.size() == 2u);
    CHECK(!r2[0].accepted && r2[0].code == static_cast<std::uint32_t>(Code::NotFound));
    CHECK(r2[1].accepted && r2[1].cmd_seq == 3u);
    CHECK(win.get("clean", "3").has_value() && from_bytes(win.get("clean", "3")->value) == "z");

    // 3) Out-of-order channel delivery (sync.cmd arrives BEFORE sync.state hello) parks & replays cleanly.
    pair.hold_window_to_server(kChannelState, true);
    win.on_link_reconnected();
    CHECK(win.send_command("tx.ok", to_bytes("after-hello")).is_ok());
    // Tick server while sync.state is held (only sync.cmd readable).
    (void)win.tick();
    (void)srv.tick();
    // Release sync.state so hello arrives and parked command replays.
    pair.hold_window_to_server(kChannelState, false);
    pump(srv, win, 12);
    auto r3 = win.take_command_results();
    CHECK(r3.size() == 1u && r3[0].accepted && r3[0].cmd_seq == 4u);
    CHECK(win.get("clean", "4").has_value() && from_bytes(win.get("clean", "4")->value) == "after-hello");
}

}  // namespace

int main() {
    test_multi_client_concurrent_and_disconnect();
    test_connection_binding_and_epoch_takeover();
    test_large_snapshot_delta_churn_and_partial_reads();
    test_tx_rollback_and_parked_commands_before_hello();
    if (g_failed != 0) {
        std::fprintf(stderr, "app_sync_server_edge_test: %d/%d FAILED\n", g_failed, g_checks);
        return 1;
    }
    std::printf("app_sync_server_edge_test: %d/%d passed\n", g_checks, g_checks);
    return 0;
}
