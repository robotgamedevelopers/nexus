#include "fs.h"
#include "prompt_outbox.h"
#include "session_info.h"

#include <cstdio>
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

void pump_pair(ServerSync& srv, WindowSync& win, int rounds = 8) {
    for (int i = 0; i < rounds; ++i) {
        (void)win.tick();
        (void)srv.tick();
    }
}

void deliver_ack_prefix_then_disconnect(MemoryChannelPair& pair, WindowSync& win) {
    // Deliver the frame header without the body, then lose the rest of the stream.
    std::uint8_t prefix[8];
    std::size_t received = 0;
    CHECK(pair.window_side().receive(kChannelCmd, prefix, sizeof(prefix), received).is_ok());
    CHECK(received == sizeof(prefix));
    pair.drop_channel_queues(kChannelCmd);
    pair.inject_server_to_window(kChannelCmd, store_ns::ByteSpan(prefix, received));
    CHECK(win.tick().is_ok());
    CHECK(win.pending_command_count() == 1u);
}

void test_canonical_sid_and_collision_free_request_id() {
    std::uint64_t sid = 0;
    CHECK(parse_canonical_session_id("1", sid) && sid == 1u);
    CHECK(parse_canonical_session_id("42", sid) && sid == 42u);
    CHECK(parse_canonical_session_id("18446744073709551615", sid) && sid == UINT64_MAX);

    CHECK(!parse_canonical_session_id("", sid));
    CHECK(!parse_canonical_session_id("0", sid));
    CHECK(!parse_canonical_session_id("01", sid));
    CHECK(!parse_canonical_session_id("+1", sid));
    CHECK(!parse_canonical_session_id("-1", sid));
    CHECK(!parse_canonical_session_id(" 1", sid));
    CHECK(!parse_canonical_session_id("1 ", sid));
    CHECK(!parse_canonical_session_id("1a", sid));
    CHECK(!parse_canonical_session_id("18446744073709551616", sid));

    // Collision-free request_id even when client_id contains ':' or '#'
    const std::string r1 = make_prompt_request_id("a:0000000000000001", 2u, 3u);
    const std::string r2 = make_prompt_request_id("a", 1u, 2u);
    const std::string r3 = make_prompt_request_id("win#1:2", 10u, 1u);
    const std::string r4 = make_prompt_request_id("win#1:2", 10u, 2u);
    const std::string r5 = make_prompt_request_id("win#1:2", 11u, 1u);
    CHECK(r1 != r2);
    CHECK(r3 != r4);
    CHECK(r3 != r5);
}

void test_codecs_bounds_and_full_consumption() {
    SubmitPromptRequest req{"1", "hello world"};
    store_ns::Bytes raw = encode_submit_prompt_payload(req);
    SubmitPromptRequest dec;
    CHECK(decode_submit_prompt_payload(raw, dec));
    CHECK(dec.session_id == "1" && dec.prompt == "hello world");

    // Trailing byte must be rejected (full consumption).
    store_ns::Bytes trailing = raw;
    trailing.push_back(0x00u);
    CHECK(!decode_submit_prompt_payload(trailing, dec));

    // Non-canonical sid rejected.
    CHECK(!decode_submit_prompt_payload(encode_submit_prompt_payload({"01", "hi"}), dec));
    CHECK(!decode_submit_prompt_payload(encode_submit_prompt_payload({"0", "hi"}), dec));
    CHECK(!decode_submit_prompt_payload(encode_submit_prompt_payload({"+1", "hi"}), dec));
    CHECK(!decode_submit_prompt_payload(encode_submit_prompt_payload({"1", ""}), dec));

    // Prompt size bound enforced.
    PromptValidationLimits small_limits;
    small_limits.max_prompt_bytes = 5u;
    CHECK(!decode_submit_prompt_payload(encode_submit_prompt_payload({"1", "123456"}), dec, small_limits));
    CHECK(decode_submit_prompt_payload(encode_submit_prompt_payload({"1", "12345"}), dec, small_limits));

    // Ack full consumption.
    store_ns::Bytes ack_raw = encode_submit_prompt_ack({"4:win1:0000000000000001:0000000000000001"});
    SubmitPromptAck ack_dec;
    CHECK(decode_submit_prompt_ack(ack_raw, ack_dec));
    ack_raw.push_back(0x7fu);
    CHECK(!decode_submit_prompt_ack(ack_raw, ack_dec));

    // SessionStatusRecord roundtrip + full consumption.
    SessionStatusRecord st;
    st.session_id = "7";
    st.open_turn_id = 0;
    st.driver_alive = false;
    st.driver_down = true;
    st.has_terminal_error = true;
    st.uncertain_dispatch = true;
    st.last_exit_status = 137;
    st.error_code = "driver_exit";
    st.error_message = "driver exited with status 137";
    st.uncertain_request_id = "4:win1:0000000000000001:0000000000000005";
    store_ns::Bytes st_raw = encode_session_status_record(st);
    SessionStatusRecord st_dec;
    CHECK(decode_session_status_record(st_raw, st_dec));
    CHECK(st_dec == st);
    st_raw.push_back(0x01u);
    CHECK(!decode_session_status_record(st_raw, st_dec));
}

void test_crash_before_and_after_external_call() {
    store_ns::MemFs fs;
    std::unique_ptr<store_ns::Store> st;
    CHECK(store_ns::Store::open(fs, "outbox_crash", store_ns::OpenOptions{}, st).is_ok());

    MemoryChannelPair pair;
    ServerSync srv(*st, pair.server_side());
    srv.set_command_handler(make_submit_prompt_command_handler(
        [](const SyncCommand& cmd, const SubmitPromptRequest& req, store_ns::Transaction&) -> Status {
            if (cmd.client_id != "owner-win") return Status::make(Code::Refused, "not session owner");
            if (req.session_id != "1") return Status::make(Code::NotFound, "unknown session");
            return Status::ok();
        }));
    CHECK(srv.start().is_ok());

    WindowOptions wopts;
    wopts.client_id = "owner-win";
    wopts.client_epoch = 77u;
    WindowSync win(pair.window_side(), wopts);
    CHECK(win.send_hello().is_ok());
    pump_pair(srv, win);
    CHECK(win.ready());

    // Enqueue two prompts: prompt 1 will simulate crash AFTER Dispatching, prompt 2 crash BEFORE external call.
    std::uint64_t seq1 = 0, seq2 = 0;
    CHECK(win.send_command(kCmdSessionSubmitPrompt, encode_submit_prompt_payload({"1", "p1"}), &seq1).is_ok());
    CHECK(win.send_command(kCmdSessionSubmitPrompt, encode_submit_prompt_payload({"1", "p2"}), &seq2).is_ok());
    pump_pair(srv, win);
    const auto acks = win.take_command_results();
    CHECK(acks.size() == 2u && acks[0].accepted && acks[1].accepted);

    // Internal outbox kind must NEVER be replicated to WindowSync.
    CHECK(win.list(kKindPromptOutbox).empty());

    // Claim p1 (Queued -> Dispatching) and simulate external call + CRASH before complete_dispatching_prompt!
    std::optional<PromptOutboxRecord> claimed1;
    CHECK(claim_next_queued_prompt(*st, claimed1).is_ok());
    CHECK(claimed1.has_value() && claimed1->prompt == "p1" && claimed1->state == PromptOutboxState::Dispatching);
    CHECK(claimed1->client_epoch == 77u && claimed1->cmd_seq == seq1);

    // Simulate process restart by closing and reopening A2 Store on the same MemFs.
    srv.stop();
    st.reset();
    CHECK(store_ns::Store::open(fs, "outbox_crash", store_ns::OpenOptions{}, st).is_ok());

    // First, verify callback failure keeps the Dispatching row in place (not erased!).
    std::size_t uncertain_cnt = 0;
    CHECK(!recover_prompt_outbox(
               *st,
               [](const PromptOutboxRecord&) -> store_ns::Status {
                   return store_ns::Status::failed("simulated status write failure");
               },
               &uncertain_cnt)
               .is_ok());
    CHECK(uncertain_cnt == 0u);

    // Now succeed in recording uncertain status BEFORE outbox erase.
    std::vector<std::string> uncertain_prompts;
    CHECK(recover_prompt_outbox(
              *st,
              [&](const PromptOutboxRecord& rec) -> store_ns::Status {
                  uncertain_prompts.push_back(rec.prompt);
                  SessionStatusRecord srec;
                  srec.session_id = rec.session_id;
                  srec.has_terminal_error = true;
                  srec.uncertain_dispatch = true;
                  srec.error_code = "dispatch_uncertain";
                  srec.error_message = "prompt dispatch interrupted by restart; not replayed";
                  srec.uncertain_request_id = rec.request_id;
                  return write_session_status_record(*st, srec);
              },
              &uncertain_cnt)
              .is_ok());
    CHECK(uncertain_cnt == 1u);
    CHECK(uncertain_prompts.size() == 1u && uncertain_prompts[0] == "p1");

    // Verify drain dispatches ONLY p2 (crash-before-call), NEVER p1 (crash-after-call)!
    std::vector<std::string> dispatched;
    std::size_t drain_cnt = 0;
    // Also verify on_outcome failure keeps the Dispatching row until callback succeeds.
    bool fail_once = true;
    CHECK(!drain_prompt_outbox(
               *st,
               [&](const PromptOutboxRecord& rec) -> PromptDispatchOutcome {
                   dispatched.push_back(rec.prompt);
                   return PromptDispatchOutcome{true, 1u, "", ""};
               },
               [&](const PromptOutboxRecord&, const PromptDispatchOutcome&) -> store_ns::Status {
                   if (fail_once) {
                       fail_once = false;
                       return store_ns::Status::failed("simulated outcome persist failure");
                   }
                   return store_ns::Status::ok();
               },
               &drain_cnt)
               .is_ok());
    CHECK(drain_cnt == 0u);
    CHECK(dispatched.size() == 1u && dispatched[0] == "p2");

    // Because on_outcome failed AFTER external call, p2 is still Dispatching (never auto-replayed on next recover!).
    std::size_t uncertain_after_outcome_fail = 0;
    CHECK(recover_prompt_outbox(
              *st,
              [&](const PromptOutboxRecord& rec) -> store_ns::Status {
                  CHECK(rec.prompt == "p2");
                  return store_ns::Status::ok();
              },
              &uncertain_after_outcome_fail)
              .is_ok());
    CHECK(uncertain_after_outcome_fail == 1u);

    // Outbox is now completely drained (only __meta/seq remains, 0 p/ entries).
    CHECK(st->list(kKindPromptOutbox, "p/").empty());

    // With the driver's word for it: one it has is done, one it never had goes again, in its place; nothing is in doubt.
    std::string first, second;
    CHECK(st->transact([&](store_ns::Transaction& tx) -> store_ns::Status {
                 SyncCommand cmd;
                 cmd.client_id = "fate";
                 cmd.client_epoch = 1;
                 cmd.name = kCmdSessionSubmitPrompt;
                 cmd.cmd_seq = 1;
                 if (auto s = enqueue_prompt_in_tx(tx, cmd, {"1", "f1"}, first); !s.is_ok()) return s;
                 cmd.cmd_seq = 2;
                 return enqueue_prompt_in_tx(tx, cmd, {"1", "f2"}, second);
             }).is_ok());
    for (const PromptFate fate : {PromptFate::Again, PromptFate::Taken}) {
        std::optional<PromptOutboxRecord> claimed;
        CHECK(claim_next_queued_prompt(*st, claimed).is_ok() && claimed && claimed->request_id == first);
        CHECK(recover_prompt_outbox(*st, [](const PromptOutboxRecord&) { return store_ns::Status::failed("in doubt"); }, nullptr,
                                    [&](const PromptOutboxRecord& rec) {
                                        CHECK(rec.request_id == first);
                                        return fate;
                                    }).is_ok());
    }
    std::vector<std::string> went;
    CHECK(drain_prompt_outbox(*st, [&](const PromptOutboxRecord& rec) -> PromptDispatchOutcome {
              went.push_back(rec.prompt);
              return PromptDispatchOutcome{true, 1u, "", ""};
          }).is_ok());
    CHECK((went == std::vector<std::string>{"f2"}));

    // One that ends the server each time it is handed over is tried twice, over any number of restarts, and then in doubt.
    std::string bad;
    CHECK(st->transact([&](store_ns::Transaction& tx) -> store_ns::Status {
                 SyncCommand cmd;
                 cmd.client_id = "fate";
                 cmd.client_epoch = 1;
                 cmd.name = kCmdSessionSubmitPrompt;
                 cmd.cmd_seq = 3;
                 return enqueue_prompt_in_tx(tx, cmd, {"1", "bad"}, bad);
             }).is_ok());
    int tries = 0;
    std::vector<std::string> doubted;
    for (; tries < 5; ++tries) {
        std::optional<PromptOutboxRecord> claimed;
        CHECK(claim_next_queued_prompt(*st, claimed).is_ok());
        if (!claimed) break;
        CHECK(claimed->request_id == bad);
        st.reset();
        CHECK(store_ns::Store::open(fs, "outbox_crash", store_ns::OpenOptions{}, st).is_ok());
        CHECK(recover_prompt_outbox(*st, [&](const PromptOutboxRecord& rec) {
                                        doubted.push_back(rec.request_id);
                                        return store_ns::Status::ok();
                                    }, nullptr, [](const PromptOutboxRecord&) { return PromptFate::Again; }).is_ok());
    }
    CHECK(tries == 2 && doubted == std::vector<std::string>{bad});
    CHECK(st->list(kKindPromptOutbox, "p/").empty());

    // A stop is done, however often the server went as it was handed over.
    std::string stop;
    CHECK(st->transact([&](store_ns::Transaction& tx) -> store_ns::Status {
                 SyncCommand cmd;
                 cmd.client_id = "fate";
                 cmd.client_epoch = 1;
                 cmd.name = kCmdSessionSubmitPrompt;
                 cmd.cmd_seq = 4;
                 return enqueue_prompt_in_tx(tx, cmd, {"1", "/stop"}, stop);
             }).is_ok());
    for (tries = 0; tries < 5; ++tries) {
        std::optional<PromptOutboxRecord> claimed;
        CHECK(claim_next_queued_prompt(*st, claimed).is_ok() && claimed && claimed->request_id == stop);
        CHECK(recover_prompt_outbox(*st, [](const PromptOutboxRecord&) { return store_ns::Status::failed("in doubt"); }, nullptr,
                                    [](const PromptOutboxRecord&) { return PromptFate::Always; }).is_ok());
    }
}

void test_link_drop_dedup_and_validation_and_v1_transcript() {
    store_ns::MemFs fs;
    std::unique_ptr<store_ns::Store> st;
    CHECK(store_ns::Store::open(fs, "outbox_dedup", store_ns::OpenOptions{}, st).is_ok());

    MemoryChannelPair pair;
    ServerSync srv(*st, pair.server_side());
    // Fail-closed when validator is null.
    srv.set_command_handler(make_submit_prompt_command_handler(nullptr));
    CHECK(srv.start().is_ok());

    WindowOptions wopts;
    wopts.client_id = "win-auth";
    wopts.client_epoch = 99u;
    WindowSync win(pair.window_side(), wopts);
    CHECK(win.send_hello().is_ok());
    pump_pair(srv, win);
    CHECK(win.ready());

    CHECK(win.send_command(kCmdSessionSubmitPrompt, encode_submit_prompt_payload({"1", "blocked"})).is_ok());
    pump_pair(srv, win);
    auto r_null = win.take_command_results();
    CHECK(r_null.size() == 1u && !r_null[0].accepted && r_null[0].code == static_cast<std::uint32_t>(Code::Refused));

    // Install real validator checking ownership + existence.
    srv.set_command_handler(make_submit_prompt_command_handler(
        [](const SyncCommand& cmd, const SubmitPromptRequest& req, store_ns::Transaction&) -> Status {
            if (cmd.client_id != "win-auth") return Status::make(Code::Refused, "unauthorized");
            if (req.session_id != "1") return Status::make(Code::NotFound, "unknown session");
            return Status::ok();
        }));

    // Unknown session -> NotFound.
    CHECK(win.send_command(kCmdSessionSubmitPrompt, encode_submit_prompt_payload({"999", "hi"})).is_ok());
    pump_pair(srv, win);
    auto r_nf = win.take_command_results();
    CHECK(r_nf.size() == 1u && !r_nf[0].accepted && r_nf[0].code == static_cast<std::uint32_t>(Code::NotFound));

    // The prompt commits, but the link drops midway through the acknowledgement.
    std::uint64_t seq = 0;
    CHECK(win.send_command(kCmdSessionSubmitPrompt, encode_submit_prompt_payload({"1", "once-only"}), &seq).is_ok());
    CHECK(srv.tick().is_ok());
    deliver_ack_prefix_then_disconnect(pair, win);
    win.on_link_reconnected();
    pump_pair(srv, win);

    const auto replay = win.take_command_result(seq);
    const auto request_id = make_prompt_request_id(wopts.client_id, wopts.client_epoch, seq);
    SubmitPromptAck replayed;
    CHECK(replay && replay->accepted && decode_submit_prompt_ack(replay->payload, replayed) &&
          replayed.request_id == request_id && replayed.enqueue_seq != 0u);
    CHECK(win.pending_command_count() == 0u);
    CHECK(srv.deduped_cmds() >= 1u);

    // Outbox must contain ONLY 1 entry for "once-only".
    std::vector<std::string> got;
    std::size_t n = 0;
    CHECK(drain_prompt_outbox(
              *st,
              [&](const PromptOutboxRecord& rec) -> PromptDispatchOutcome {
                  got.push_back(rec.prompt);
                  return PromptDispatchOutcome{true, 1u, "", ""};
              },
              {},
              &n)
              .is_ok());
    CHECK(n == 1u && got.size() == 1u && got[0] == "once-only");

    // Publish projection and verify v1 decode_synced_transcript + idempotent no-op second call.
    SessionProjectionInput proj;
    proj.session_id = 1u;
    proj.open_turn_id = 0u;
    proj.transcript_entries.push_back(SyncedTranscriptEntry{1u, 1u, SyncedTranscriptKind::Person, true, false, "once-only"});
    proj.transcript_entries.push_back(SyncedTranscriptEntry{2u, 1u, SyncedTranscriptKind::Ai, true, false, "reply"});
    proj.driver_alive = true;
    proj.queued_person_prompts = {"newest queued"};

    bool changed = false;
    CHECK(publish_session_projection(*st, proj, &changed).is_ok());
    CHECK(changed);
    changed = true;
    CHECK(publish_session_projection(*st, proj, &changed).is_ok());
    CHECK(!changed);

    pump_pair(srv, win);
    std::uint64_t open_tid = 999u;
    std::vector<SyncedTranscriptEntry> entries;
    CHECK(read_replicated_session_transcript(win, 1u, open_tid, entries));
    CHECK(open_tid == 0u && entries.size() == 2u);
    CHECK(entries[0].text == "once-only" && entries[1].text == "reply");
    auto wstatus = read_replicated_session_status(win, 1u);
    CHECK(wstatus.has_value() && wstatus->driver_alive && !wstatus->has_terminal_error);
    auto queue = win.get(kKindSessionPromptQueue, "1");
    std::vector<std::string> prompts;
    CHECK(queue.has_value() && decode_session_prompt_queue(queue->value, prompts));
    CHECK(prompts == std::vector<std::string>{"newest queued"});

    // Dispatch promotes the queued prompt to the transcript and removes its queue row.
    proj.queued_person_prompts.clear();
    proj.transcript_entries.push_back({3u, 2u, SyncedTranscriptKind::Person, true, false, "newest queued"});
    CHECK(publish_session_projection(*st, proj, &changed).is_ok() && changed);
    pump_pair(srv, win);
    CHECK(!win.get(kKindSessionPromptQueue, "1").has_value());
    CHECK(read_replicated_session_transcript(win, 1u, open_tid, entries));
    CHECK(entries.size() == 3u && entries.back().text == "newest queued");
}

void test_lost_prompt_ack_survives_dedup_cap_and_restart() {
    store_ns::MemFs fs;
    std::unique_ptr<store_ns::Store> st;
    CHECK(store_ns::Store::open(fs, "outbox_ack_restart", store_ns::OpenOptions{}, st).is_ok());

    MemoryChannelPair pair;
    ServerOptions sopts;
    WindowOptions oldest_opts;
    oldest_opts.client_id = "oldest-win";
    oldest_opts.client_epoch = 101u;
    WindowSync oldest(pair.window_side(), oldest_opts);

    unsigned oldest_submissions = 0;
    const auto handler = make_submit_prompt_command_handler(
        [&](const SyncCommand& cmd, const SubmitPromptRequest&, store_ns::Transaction&) {
            if (cmd.client_id == oldest_opts.client_id) ++oldest_submissions;
            return Status::ok();
        });
    std::uint64_t oldest_seq = 0;
    {
        ServerSync srv(*st, pair.server_side(), sopts);
        srv.set_command_handler(handler);
        CHECK(srv.start().is_ok());
        CHECK(oldest.send_hello().is_ok());
        pump_pair(srv, oldest);
        CHECK(oldest.ready());
        CHECK(oldest.send_command(kCmdSessionSubmitPrompt, encode_submit_prompt_payload({"1", "oldest prompt"}),
                                  &oldest_seq).is_ok());
        CHECK(srv.tick().is_ok());
        CHECK(oldest_submissions == 1u && oldest.pending_command_count() == 1u);
        CHECK(st->list(kKindPromptOutbox, "p/").size() == 1u);
        deliver_ack_prefix_then_disconnect(pair, oldest);

        // Disconnect each window with its acknowledgement undelivered before binding the next one.
        for (unsigned i = 0; i < 2u; ++i) {
            srv.unbind_connection(1);
            WindowOptions wopts;
            wopts.client_id = "newer-win-" + std::to_string(i);
            wopts.client_epoch = 102u + i;
            WindowSync newer(pair.window_side(), wopts);
            CHECK(newer.send_hello().is_ok());
            pump_pair(srv, newer);
            CHECK(newer.ready());
            CHECK(newer.send_command(kCmdSessionSubmitPrompt,
                                     encode_submit_prompt_payload({"1", "newer prompt"})).is_ok());
            CHECK(srv.tick().is_ok());
            CHECK(newer.pending_command_count() == 1u);
            pair.drop_channel_queues(kChannelCmd);
        }
        CHECK(st->list(kKindPromptOutbox, "p/").size() == 3u);
        srv.stop();
    }

    st.reset();
    CHECK(store_ns::Store::open(fs, "outbox_ack_restart", store_ns::OpenOptions{}, st).is_ok());
    pair.drop_channel_queues(kChannelState);
    ServerSync restarted(*st, pair.server_side(), sopts);
    restarted.set_command_handler(handler);
    CHECK(restarted.start().is_ok());
    oldest.on_link_reconnected();
    pump_pair(restarted, oldest);

    const auto ack = oldest.take_command_result(oldest_seq);
    CHECK(ack && ack->accepted && ack->code == static_cast<std::uint32_t>(Code::Ok));
    const auto request_id = make_prompt_request_id(oldest_opts.client_id, oldest_opts.client_epoch, oldest_seq);
    SubmitPromptAck acked;
    CHECK(ack && decode_submit_prompt_ack(ack->payload, acked) && acked.request_id == request_id && acked.enqueue_seq != 0u);
    CHECK(oldest.pending_command_count() == 0u);
    CHECK(restarted.deduped_cmds() == 1u && oldest_submissions == 1u);

    const auto rows = st->list(kKindPromptOutbox, "p/");
    CHECK(rows.size() == 3u);
    unsigned oldest_rows = 0;
    for (const auto& row : rows) {
        PromptOutboxRecord record;
        CHECK(decode_prompt_outbox_record(row.value, record));
        if (record.request_id == request_id) {
            ++oldest_rows;
            CHECK(record.prompt == "oldest prompt" && record.state == PromptOutboxState::Queued);
        }
    }
    CHECK(oldest_rows == 1u);
}

void test_opening_is_not_the_name_and_a_stored_name_stays() {
    store_ns::MemFs fs;
    std::unique_ptr<store_ns::Store> st;
    CHECK(store_ns::Store::open(fs, "titles", store_ns::OpenOptions{}, st).is_ok());
    if (!st) return;
    SessionProjectionInput opening;
    opening.session_id = 4;
    opening.transcript_entries = {
        {1u, 1u, SyncedTranscriptKind::Person, true, false, "Let's begin"},
        {2u, 2u, SyncedTranscriptKind::Person, true, false, "Plan the window"},
    };
    CHECK(publish_session_projection(*st, opening).is_ok());
    CHECK(read_session_name(*st, "4") == "Plan the window");
    SessionProjectionInput only;
    only.session_id = 5;
    only.transcript_entries = {{1u, 1u, SyncedTranscriptKind::Person, true, false, "Let's begin"}};
    CHECK(publish_session_projection(*st, only).is_ok());
    CHECK(read_session_name(*st, "5").empty());

    store_ns::AdditiveRecordBuilder harness(store_ns::SchemaVersion{1, 0, 1});
    harness.add_str("").add_u64(0).add_u64(0).add_str("");
    harness.add_str("From the harness").add_str("Let's begin");
    store_ns::AdditiveRecordBuilder prompt(store_ns::SchemaVersion{1, 0, 1});
    prompt.add_str("").add_u64(0).add_u64(0).add_str("");
    prompt.add_str("").add_str("Sketch the door");
    CHECK(st->transact([&](store_ns::Transaction& tx) {
              auto st1 = tx.put("import.v1_session", "4", harness.finish());
              if (!st1.is_ok()) return st1;
              return tx.put("import.v1_session", "6", prompt.finish());
          }).is_ok());
    CHECK(!st->get(kKindSessionName, "4"));
    CHECK(note_imported_session_names(*st).is_ok());
    CHECK(!st->get(kKindSessionName, "4"));
    CHECK(read_session_name(*st, "4") == "From the harness");
    CHECK(read_session_name(*st, "6") == "Sketch the door");
    const auto called = st->get(kKindSessionCalled, "4");
    CHECK(called.has_value());
    store_ns::Bytes kept{'K', 'e', 'p', 't'};
    CHECK(st->transact([&](store_ns::Transaction& tx) { return tx.put(kKindSessionName, "4", kept); }).is_ok());
    CHECK(note_imported_session_names(*st).is_ok());
    CHECK(read_session_name(*st, "4") == "Kept");
    CHECK(st->get(kKindSessionName, "4")->value == kept);
    CHECK(st->get(kKindSessionCalled, "4")->value == called->value);
    const std::string opening_text = "Let's begin";
    store_ns::Bytes opening_name(opening_text.begin(), opening_text.end());
    CHECK(st->transact([&](store_ns::Transaction& tx) { return tx.put(kKindSessionName, "5", opening_name); }).is_ok());
    CHECK(read_session_name(*st, "5") == "Let's begin");
}

void test_session_name_is_durable_silent_and_scoped() {
    store_ns::MemFs fs;
    std::unique_ptr<store_ns::Store> st;
    CHECK(store_ns::Store::open(fs, "session_names", store_ns::OpenOptions{}, st).is_ok());
    if (!st) return;
    SessionProjectionInput proj;
    proj.session_id = 1;
    proj.transcript_entries = {
        {1u, 1u, SyncedTranscriptKind::Ai, true, false, "An AI reply"},
        {2u, 1u, SyncedTranscriptKind::Person, true, false, "/old"},
        {3u, 2u, SyncedTranscriptKind::Person, true, false, "  First prompt\nMore detail"}
    };
    CHECK(publish_session_projection(*st, proj).is_ok());

    MemoryChannelPair pair;
    ServerSync srv(*st, pair.server_side());
    srv.set_command_handler(make_submit_prompt_command_handler(
        [](const SyncCommand&, const SubmitPromptRequest& req, store_ns::Transaction&) {
            return req.session_id == "2" ? Status::make(Code::Refused, "another session") : Status::ok();
        }));
    CHECK(srv.start().is_ok());
    WindowOptions opts;
    opts.client_id = "session-name-window";
    WindowSync win(pair.window_side(), opts);
    CHECK(win.send_hello().is_ok());
    pump_pair(srv, win);
    const auto send = [&](std::string sid, std::string text) {
        CHECK(win.send_command(kCmdSessionSubmitPrompt, encode_submit_prompt_payload({sid, text})).is_ok());
        pump_pair(srv, win);
        auto results = win.take_command_results();
        CHECK(results.size() == 1u);
        return results.empty() ? CommandResult{} : results.front();
    };
    CHECK(read_replicated_session_name(win, 1) == "First prompt");
    CHECK(send("1", "/name  My Title\nignored").payload.empty());
    CHECK(read_replicated_session_name(win, 1) == "My Title");
    CHECK(!send("2", "/name Wrong title").accepted);
    CHECK(read_replicated_session_name(win, 2).empty());
    CHECK(read_session_name(*st, "1") == "My Title");
    CHECK(send("1", "/name clear").payload.empty());
    CHECK(send("1", "/name clear").accepted);
    CHECK(read_replicated_session_name(win, 1) == "First prompt");
    CHECK(read_session_name(*st, "1") == "First prompt");
    CHECK(read_session_name(*st, "3").empty() && read_session_name(*st, "no id").empty());
    CHECK(st->list(kKindPromptOutbox).empty());
    // /name alone is answered in the conversation, so it is queued as any command is.
    CHECK(send("1", "\n/name\t").accepted);
    CHECK(!st->list(kKindPromptOutbox).empty());
    std::uint64_t open = 0;
    std::vector<SyncedTranscriptEntry> entries;
    CHECK(read_replicated_session_transcript(win, 1u, open, entries));
    CHECK(entries.size() == 3u);

    std::string unicode_title;
    for (int i = 0; i < 49; ++i) unicode_title += "\u2605";
    CHECK(send("1", "/name " + unicode_title).accepted);
    const auto expected = unicode_title.substr(0, 48u * 3u) + "\u2026";
    CHECK(read_replicated_session_name(win, 1) == expected);
    CHECK(read_session_name(*st, "1") == expected);
    srv.stop();

    CHECK(st->close().is_ok());
    st.reset();
    CHECK(store_ns::Store::open(fs, "session_names", store_ns::OpenOptions{}, st).is_ok());
    if (!st) return;
    const auto record = st->get(kKindSessionName, "1");
    CHECK(record && std::string(record->value.begin(), record->value.end()) == expected);
}

}  // namespace

void test_first_prompt_is_kept_once_and_a_harness_name_replaces_it() {
    store_ns::MemFs fs;
    std::unique_ptr<store_ns::Store> st;
    CHECK(store_ns::Store::open(fs, "called", store_ns::OpenOptions{}, st).is_ok());
    if (!st) return;
    CHECK(note_session_opening(*st, "8", "Hello there").is_ok());
    CHECK(note_prompt_session_name_once(*st, "8", "Hello there").is_ok());
    CHECK(read_session_name(*st, "8").empty());
    CHECK(note_prompt_session_name_once(*st, "8", "Draw the map").is_ok());
    CHECK(read_session_name(*st, "8") == "Draw the map");
    CHECK(note_prompt_session_name_once(*st, "8", "Later words").is_ok());
    CHECK(read_session_name(*st, "8") == "Draw the map");
    CHECK(note_harness_session_name(*st, "8", "  From Codex  ").is_ok());
    CHECK(read_session_name(*st, "8") == "From Codex");
    CHECK(note_harness_session_name(*st, "8", "").is_ok());
    CHECK(read_session_name(*st, "8") == "Draw the map");
    CHECK(note_session_opening(*st, "9", "").is_ok());
    CHECK(note_prompt_session_name_once(*st, "9", "Let's begin").is_ok());
    CHECK(read_session_name(*st, "9") == "Let's begin");
    CHECK(note_prompt_session_name_once(*st, "10", "/name").is_ok());
    CHECK(note_prompt_session_name_once(*st, "10", "Real title").is_ok());
    CHECK(read_session_name(*st, "10") == "Real title");
}


void test_an_opening_only_imported_name_is_undecided() {
    store_ns::MemFs fs;
    std::unique_ptr<store_ns::Store> st;
    CHECK(store_ns::Store::open(fs, "opening-import", store_ns::OpenOptions{}, st).is_ok());
    if (!st) return;
    SessionProjectionInput later;
    later.session_id = 11;
    later.transcript_entries = {
        {1u, 1u, SyncedTranscriptKind::Person, true, false, "Let's begin"},
        {2u, 2u, SyncedTranscriptKind::Person, true, false, "Plan the window"},
    };
    CHECK(publish_session_projection(*st, later).is_ok());
    store_ns::AdditiveRecordBuilder imported(store_ns::SchemaVersion{1, 0, 1});
    imported.add_str("").add_u64(0).add_u64(0).add_str("");
    imported.add_str("").add_str("Let's begin");
    CHECK(st->transact([&](store_ns::Transaction& tx) {
              return tx.put("import.v1_session", "11", imported.finish());
          }).is_ok());
    CHECK(note_imported_session_names(*st).is_ok());
    CalledNames names;
    CHECK(load_called_names(*st, "11", names));
    CHECK(names.prompt.empty() && !names.prompt_decided);
    CHECK(read_session_name(*st, "11") == "Plan the window");
}

void test_a_goal_line_is_not_the_session_name() {
    store_ns::MemFs fs;
    std::unique_ptr<store_ns::Store> st;
    CHECK(store_ns::Store::open(fs, "goal-name", store_ns::OpenOptions{}, st).is_ok());
    if (!st) return;
    CHECK(st->transact([&](store_ns::Transaction& tx) {
        return tx.put(kKindSessionGoal, "6", encode_session_goal_record({6, "climb the hill"}));
    }).is_ok());
    SessionProjectionInput only_goal;
    only_goal.session_id = 6;
    only_goal.transcript_entries = {{1u, 1u, SyncedTranscriptKind::Person, true, false, "climb the hill"}};
    CHECK(publish_session_projection(*st, only_goal).is_ok());
    CHECK(read_session_name(*st, "6").empty());
    SessionProjectionInput slash;
    slash.session_id = 5;
    slash.transcript_entries = {
        {1u, 1u, SyncedTranscriptKind::Person, true, false, "/goal climb the hill"},
        {2u, 2u, SyncedTranscriptKind::Person, true, false, "Hello there"},
    };
    CHECK(publish_session_projection(*st, slash).is_ok());
    CHECK(read_session_name(*st, "5") == "Hello there");
    CalledNames decided;
    decided.prompt_decided = true;
    CHECK(write_called_names(*st, "7", decided).is_ok());
    SessionProjectionInput after;
    after.session_id = 7;
    after.transcript_entries = {{1u, 1u, SyncedTranscriptKind::Person, true, false, "climb the hill"}};
    CHECK(publish_session_projection(*st, after).is_ok());
    CHECK(read_session_name(*st, "7").empty());
}

int main() {
    test_canonical_sid_and_collision_free_request_id();
    test_codecs_bounds_and_full_consumption();
    test_crash_before_and_after_external_call();
    test_link_drop_dedup_and_validation_and_v1_transcript();
    test_lost_prompt_ack_survives_dedup_cap_and_restart();
    test_opening_is_not_the_name_and_a_stored_name_stays();
    test_session_name_is_durable_silent_and_scoped();
    test_first_prompt_is_kept_once_and_a_harness_name_replaces_it();
    test_a_goal_line_is_not_the_session_name();
    test_an_opening_only_imported_name_is_undecided();
    if (g_failed != 0) {
        std::fprintf(stderr, "app_sync_prompt_outbox_test: %d/%d FAILED\n", g_failed, g_checks);
        return 1;
    }
    std::printf("app_sync_prompt_outbox_test: %d/%d passed\n", g_checks, g_checks);
    return 0;
}
