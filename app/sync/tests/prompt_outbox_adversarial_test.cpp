// Standalone adversarial & stress tests for A10 prompt_outbox (L3a):
//   - Callback failure durability (on_outcome / on_uncertain non-OK status preserves row)
//   - Mixed Dispatching + Queued rows on recovery
//   - Epoch rollover vs (client_id, client_epoch, cmd_seq) dedup & colon-containing client_ids
//   - High-volume FIFO ordering (>100 queued prompts)
#include "prompt_outbox.h"
#include "store.h"
#include "sync.h"

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace {

namespace store_ns = nexus::app::store;
namespace sync_ns = nexus::app::sync;

int g_checks = 0;

void fail_check(const char* expr, int line) {
    std::fprintf(stderr, "FAIL (%s:%d): %s\n", __FILE__, line, expr);
    std::exit(1);
}

#define CHECK(expr)                      \
    do {                                 \
        ++g_checks;                      \
        if (!(expr)) {                   \
            fail_check(#expr, __LINE__); \
        }                                \
    } while (0)

void pump(sync_ns::ServerSync& srv, sync_ns::WindowSync& win, int rounds = 8) {
    for (int i = 0; i < rounds; ++i) {
        CHECK(win.tick().is_ok());
        CHECK(srv.tick().is_ok());
        CHECK(win.tick().is_ok());
    }
}

std::size_t count_outbox_rows(store_ns::Store& store) {
    return store.list(sync_ns::kKindPromptOutbox, "p/").size();
}

// 1. Callback failure durability: non-OK status from on_outcome or on_uncertain MUST NOT erase row.
void test_callback_failure_durability() {
    store_ns::MemFs fs;
    std::unique_ptr<store_ns::Store> store;
    CHECK(store_ns::Store::open(fs, "cb_durability", store_ns::OpenOptions{}, store).is_ok());

    // Enqueue 1 prompt directly inside a store transaction.
    sync_ns::SyncCommand cmd{};
    cmd.client_id = "win-cb";
    cmd.client_epoch = 1u;
    cmd.cmd_seq = 1u;
    cmd.name = sync_ns::kCmdSessionSubmitPrompt;
    sync_ns::SubmitPromptRequest req{"11", "check durability"};
    std::string req_id;
    CHECK(store->transact([&](store_ns::Transaction& tx) -> store_ns::Status {
        return sync_ns::enqueue_prompt_in_tx(tx, cmd, req, req_id);
    }).is_ok());
    CHECK(!req_id.empty());
    CHECK(count_outbox_rows(*store) == 1u);

    // Drain with on_outcome returning non-OK -> row must NOT be erased, error must propagate.
    int dispatch_calls = 0;
    std::size_t dispatched = 99u;
    const store_ns::Status drain_st = sync_ns::drain_prompt_outbox(
        *store,
        [&](const sync_ns::PromptOutboxRecord& rec) -> sync_ns::PromptDispatchOutcome {
            ++dispatch_calls;
            CHECK(rec.request_id == req_id);
            CHECK(rec.state == sync_ns::PromptOutboxState::Dispatching);
            return sync_ns::PromptDispatchOutcome{true, {}, {}, {}};
        },
        [](const sync_ns::PromptOutboxRecord&, const sync_ns::PromptDispatchOutcome&) -> store_ns::Status {
            return store_ns::Status::failed("simulated on_outcome failure");
        },
        &dispatched);
    CHECK(!drain_st.is_ok());
    CHECK(dispatch_calls == 1);
    CHECK(dispatched == 0u);
    CHECK(count_outbox_rows(*store) == 1u);

    // Row is now Dispatching, so another drain MUST NOT auto-replay it.
    std::size_t replay_count = 99u;
    CHECK(sync_ns::drain_prompt_outbox(
        *store,
        [&](const sync_ns::PromptOutboxRecord&) -> sync_ns::PromptDispatchOutcome {
            ++dispatch_calls;
            return sync_ns::PromptDispatchOutcome{true, {}, {}, {}};
        },
        {},
        &replay_count).is_ok());
    CHECK(dispatch_calls == 1);
    CHECK(replay_count == 0u);
    CHECK(count_outbox_rows(*store) == 1u);

    // Recovery with on_uncertain returning non-OK -> row must still NOT be erased.
    int uncertain_calls = 0;
    std::size_t uncertain_handled = 99u;
    const store_ns::Status rec_fail = sync_ns::recover_prompt_outbox(
        *store,
        [&](const sync_ns::PromptOutboxRecord& rec) -> store_ns::Status {
            ++uncertain_calls;
            CHECK(rec.request_id == req_id);
            return store_ns::Status::failed("simulated on_uncertain failure");
        },
        &uncertain_handled);
    CHECK(!rec_fail.is_ok());
    CHECK(uncertain_calls == 1);
    CHECK(uncertain_handled == 0u);
    CHECK(count_outbox_rows(*store) == 1u);

    // Subsequent retry of recover_prompt_outbox with OK callback succeeds and erases the row.
    const store_ns::Status rec_ok = sync_ns::recover_prompt_outbox(
        *store,
        [&](const sync_ns::PromptOutboxRecord& rec) -> store_ns::Status {
            ++uncertain_calls;
            CHECK(rec.request_id == req_id);
            CHECK(rec.session_id == "11");
            CHECK(rec.prompt == "check durability");
            return store_ns::Status::ok();
        },
        &uncertain_handled);
    CHECK(rec_ok.is_ok());
    CHECK(uncertain_calls == 2);
    CHECK(uncertain_handled == 1u);
    CHECK(count_outbox_rows(*store) == 0u);
}

// 2. Mixed Dispatching + Queued rows on recovery: Dispatching -> uncertain & erased; Queued -> drained in FIFO order.
void test_mixed_dispatching_and_queued_recovery() {
    store_ns::MemFs fs;
    std::unique_ptr<store_ns::Store> store;
    CHECK(store_ns::Store::open(fs, "mixed_recovery", store_ns::OpenOptions{}, store).is_ok());

    std::vector<std::string> req_ids;
    for (std::uint64_t seq = 1u; seq <= 3u; ++seq) {
        sync_ns::SyncCommand cmd{};
        cmd.client_id = "win-mix";
        cmd.client_epoch = 1u;
        cmd.cmd_seq = seq;
        cmd.name = sync_ns::kCmdSessionSubmitPrompt;
        sync_ns::SubmitPromptRequest req{"22", "prompt-" + std::to_string(seq)};
        std::string rid;
        CHECK(store->transact([&](store_ns::Transaction& tx) -> store_ns::Status {
            return sync_ns::enqueue_prompt_in_tx(tx, cmd, req, rid);
        }).is_ok());
        req_ids.push_back(rid);
    }
    CHECK(count_outbox_rows(*store) == 3u);

    // Transition row 1 to Dispatching (simulating crash mid-dispatch), leaving rows 2 & 3 Queued.
    std::optional<sync_ns::PromptOutboxRecord> claimed;
    CHECK(sync_ns::claim_next_queued_prompt(*store, claimed).is_ok());
    CHECK(claimed.has_value());
    CHECK(claimed->request_id == req_ids[0]);
    CHECK(claimed->state == sync_ns::PromptOutboxState::Dispatching);

    // Recover: row 1 becomes uncertain and is erased; rows 2 & 3 stay Queued.
    std::vector<std::string> uncertain_ids;
    std::size_t uncertain_count = 0u;
    CHECK(sync_ns::recover_prompt_outbox(
        *store,
        [&](const sync_ns::PromptOutboxRecord& rec) -> store_ns::Status {
            uncertain_ids.push_back(rec.request_id);
            return store_ns::Status::ok();
        },
        &uncertain_count).is_ok());
    CHECK(uncertain_count == 1u);
    CHECK(uncertain_ids.size() == 1u);
    CHECK(uncertain_ids[0] == req_ids[0]);
    CHECK(count_outbox_rows(*store) == 2u);

    // Drain: rows 2 & 3 dispatch cleanly in strict FIFO order.
    std::vector<std::string> dispatched_prompts;
    std::size_t drained = 0u;
    CHECK(sync_ns::drain_prompt_outbox(
        *store,
        [&](const sync_ns::PromptOutboxRecord& rec) -> sync_ns::PromptDispatchOutcome {
            dispatched_prompts.push_back(rec.prompt);
            return sync_ns::PromptDispatchOutcome{true, {}, {}, {}};
        },
        {},
        &drained).is_ok());
    CHECK(drained == 2u);
    CHECK(dispatched_prompts.size() == 2u);
    CHECK(dispatched_prompts[0] == "prompt-2");
    CHECK(dispatched_prompts[1] == "prompt-3");
    CHECK(count_outbox_rows(*store) == 0u);
}

// 3. Epoch rollover vs dedup, plus colon-containing client_ids proving zero request_id collisions.
void test_epoch_rollover_dedup_and_colon_client_ids() {
    // Colon-containing client_ids must never collide due to length-prefixing.
    const std::vector<std::string> client_ids = {
        "win:1",
        "win:1:2",
        "win:1:2:0000000000000001",
        "5:win:1",
        "",
        ":",
        "::",
    };
    std::set<std::string> seen_ids;
    for (const auto& cid : client_ids) {
        for (std::uint64_t epoch : {std::uint64_t{1u}, std::uint64_t{2u}}) {
            for (std::uint64_t seq : {std::uint64_t{1u}, std::uint64_t{2u}}) {
                const std::string rid = sync_ns::make_prompt_request_id(cid, epoch, seq);
                CHECK(seen_ids.insert(rid).second);
            }
        }
    }

    // End-to-end via ServerSync + WindowSync: same (client_id, epoch, seq) dedups;
    // epoch rollover (1 -> 2 with cmd_seq=1) produces a distinct request_id & new outbox row.
    store_ns::MemFs fs;
    std::unique_ptr<store_ns::Store> store;
    CHECK(store_ns::Store::open(fs, "epoch_dedup", store_ns::OpenOptions{}, store).is_ok());

    auto make_handler = []() {
        return sync_ns::make_submit_prompt_command_handler(
            [](const sync_ns::SyncCommand&, const sync_ns::SubmitPromptRequest&, store_ns::Transaction&) {
                return sync_ns::Status::ok();
            });
    };

    // Epoch 1: send cmd_seq=1, then reconnect with SAME client_id & SAME epoch=1 & resend cmd_seq=1 -> dedup.
    sync_ns::MemoryChannelPair ch1;
    sync_ns::ServerSync srv1(*store, ch1.server_side());
    srv1.set_command_handler(make_handler());
    CHECK(srv1.start().is_ok());

    sync_ns::WindowOptions opts1{}; opts1.client_id = "win:1:2"; opts1.client_epoch = 1u;
    sync_ns::WindowSync win1(ch1.window_side(), opts1);
    CHECK(win1.send_hello().is_ok());
    pump(srv1, win1);

    const store_ns::Bytes payload1 =
        sync_ns::encode_submit_prompt_payload(sync_ns::SubmitPromptRequest{"33", "epoch1-hello"});
    std::uint64_t seq1 = 0u;
    CHECK(win1.send_command(sync_ns::kCmdSessionSubmitPrompt, payload1, &seq1).is_ok());
    CHECK(seq1 == 1u);
    // Execute on server, drop CommandAck in flight, reconnect so WindowSync resends (client_id, epoch=1, seq=1).
    CHECK(srv1.tick().is_ok());
    ch1.drop_channel_queues(sync_ns::kChannelCmd);
    win1.on_link_reconnected();
    pump(srv1, win1);

    const auto res1 = win1.take_command_results();
    CHECK(res1.size() == 1u);
    CHECK(res1[0].accepted);
    CHECK(srv1.deduped_cmds() >= 1u);
    sync_ns::SubmitPromptAck ack1{};
    CHECK(sync_ns::decode_submit_prompt_ack(res1[0].payload, ack1));
    CHECK(ack1.request_id == sync_ns::make_prompt_request_id("win:1:2", 1u, 1u));
    CHECK(count_outbox_rows(*store) == 1u);  // deduplicated!

    // Duplicate (cold restart without handover): durable dedup still prevents double-enqueue (AckEvicted).
    sync_ns::MemoryChannelPair ch1_cold;
    sync_ns::ServerSync srv1_cold(*store, ch1_cold.server_side());
    srv1_cold.set_command_handler(make_handler());
    CHECK(srv1_cold.start().is_ok());

    sync_ns::WindowOptions opts1_cold{}; opts1_cold.client_id = "win:1:2"; opts1_cold.client_epoch = 1u;
    sync_ns::WindowSync win1_cold(ch1_cold.window_side(), opts1_cold);
    CHECK(win1_cold.send_hello().is_ok());
    pump(srv1_cold, win1_cold);

    std::uint64_t seq1_cold = 0u;
    CHECK(win1_cold.send_command(sync_ns::kCmdSessionSubmitPrompt, payload1, &seq1_cold).is_ok());
    CHECK(seq1_cold == 1u);
    pump(srv1_cold, win1_cold);
    const auto res1_cold = win1_cold.take_command_results();
    CHECK(res1_cold.size() == 1u);
    CHECK(!res1_cold[0].accepted);
    CHECK(res1_cold[0].code == static_cast<std::uint32_t>(sync_ns::Code::AckEvicted));
    CHECK(count_outbox_rows(*store) == 1u);  // still deduplicated!

    // Epoch rollover: SAME client_id ("win:1:2"), epoch=2, cmd_seq=1 -> distinct request_id & 2nd row!
    sync_ns::MemoryChannelPair ch2;
    sync_ns::ServerSync srv2(*store, ch2.server_side());
    srv2.set_command_handler(make_handler());
    CHECK(srv2.start().is_ok());

    sync_ns::WindowOptions opts2{}; opts2.client_id = "win:1:2"; opts2.client_epoch = 2u;
    sync_ns::WindowSync win2(ch2.window_side(), opts2);
    CHECK(win2.send_hello().is_ok());
    pump(srv2, win2);

    const store_ns::Bytes payload2 =
        sync_ns::encode_submit_prompt_payload(sync_ns::SubmitPromptRequest{"33", "epoch2-hello"});
    std::uint64_t seq2 = 0u;
    CHECK(win2.send_command(sync_ns::kCmdSessionSubmitPrompt, payload2, &seq2).is_ok());
    CHECK(seq2 == 1u);
    pump(srv2, win2);
    const auto res2 = win2.take_command_results();
    CHECK(res2.size() == 1u);
    CHECK(res2[0].accepted);
    sync_ns::SubmitPromptAck ack2{};
    CHECK(sync_ns::decode_submit_prompt_ack(res2[0].payload, ack2));
    CHECK(ack2.request_id != ack1.request_id);
    CHECK(count_outbox_rows(*store) == 2u);
}

// 4. High-volume FIFO ordering (>100 queued prompts).
void test_high_volume_fifo_ordering() {
    store_ns::MemFs fs;
    std::unique_ptr<store_ns::Store> store;
    CHECK(store_ns::Store::open(fs, "high_vol_fifo", store_ns::OpenOptions{}, store).is_ok());

    constexpr std::uint64_t kCount = 128u;
    for (std::uint64_t i = 1u; i <= kCount; ++i) {
        sync_ns::SyncCommand cmd{};
        cmd.client_id = "win-fifo";
        cmd.client_epoch = 1u;
        cmd.cmd_seq = i;
        cmd.name = sync_ns::kCmdSessionSubmitPrompt;
        sync_ns::SubmitPromptRequest req{"44", "msg-" + std::to_string(i)};
        std::string rid;
        CHECK(store->transact([&](store_ns::Transaction& tx) -> store_ns::Status {
            return sync_ns::enqueue_prompt_in_tx(tx, cmd, req, rid);
        }).is_ok());
    }
    CHECK(count_outbox_rows(*store) == static_cast<std::size_t>(kCount));

    std::uint64_t expected_seq = 1u;
    std::size_t drained = 0u;
    CHECK(sync_ns::drain_prompt_outbox(
        *store,
        [&](const sync_ns::PromptOutboxRecord& rec) -> sync_ns::PromptDispatchOutcome {
            CHECK(rec.enqueue_seq == expected_seq);
            CHECK(rec.prompt == "msg-" + std::to_string(expected_seq));
            ++expected_seq;
            return sync_ns::PromptDispatchOutcome{true, {}, {}, {}};
        },
        {},
        &drained).is_ok());
    CHECK(drained == static_cast<std::size_t>(kCount));
    CHECK(expected_seq == kCount + 1u);
    CHECK(count_outbox_rows(*store) == 0u);
}

}  // namespace

int main() {
    test_callback_failure_durability();
    test_mixed_dispatching_and_queued_recovery();
    test_epoch_rollover_dedup_and_colon_client_ids();
    test_high_volume_fifo_ordering();
    std::printf("app_sync_outbox_adversarial_test: PASS (%d checks)\n", g_checks);
    return 0;
}
