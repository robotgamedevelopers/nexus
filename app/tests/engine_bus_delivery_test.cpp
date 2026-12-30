#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#if defined(_WIN32)
#include <process.h>
#else
#include <unistd.h>
#endif
#include "app/engine/engine.h"
#include "app/store/fs.h"
#include "app/sync/attention_record.h"

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>

namespace {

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

bool transcript_contains(const nexus::app::drivers::SessionSnapshot& snap, const std::string& needle) {
    for (const auto& item : snap.transcript) {
        if (item.text.find(needle) != std::string::npos) return true;
    }
    return false;
}

std::filesystem::path make_temp_dir(const char* name) {
    std::error_code ec;
    const std::filesystem::path base = std::filesystem::temp_directory_path(ec);
#if !defined(_WIN32)
    std::string tmpl = (base / (std::string(name) + "-XXXXXX")).string();
    if (char* created = ::mkdtemp(tmpl.data())) return std::filesystem::path(created);
#endif
    static std::atomic<std::uint64_t> seq{0};
    const auto now = static_cast<std::uint64_t>(std::chrono::steady_clock::now().time_since_epoch().count());
#if defined(_WIN32)
    const auto pid = static_cast<std::uint64_t>(::_getpid());
#else
    const auto pid = static_cast<std::uint64_t>(::getpid());
#endif
    auto p = base / (std::string(name) + "-" + std::to_string(pid) + "-" + std::to_string(now) + "-" + std::to_string(++seq));
    std::filesystem::create_directories(p, ec);
    return p;
}

void test_live_and_offline_bus_delivery() {
    using namespace nexus::app;
    const auto dir = make_temp_dir("nexus_engine_bus_delivery_test_1");

    bus::ManualClock manual_clock;
    drivers::MockProcessHost mock_host;

    engine::EngineConfig cfg;
    cfg.state_dir = dir.string();
    cfg.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a4";
    cfg.repo_root.clear();
    cfg.clock_override = &manual_clock;
    cfg.driver_process_host_override = &mock_host;

    engine::UnifiedServerEngine eng(cfg);
    CHECK(eng.open().ok());

    // The engine links the shipped drivers library, which starts a Mock driver (never walled)
    // only for an admin AI seat (#1334). Bus delivery does not depend on the seat.
    auto register_mock_ai = [&](const char* name) {
        vault::PqIdentity id;
        CHECK(eng.vault().create_seat_identity(name, name, vault::Owner{"made-up-owner"}, id, /*is_admin=*/true, /*is_server=*/false).ok());
    };
    register_mock_ai("beta");
    register_mock_ai("gamma");
    register_mock_ai("delta");

    // Register two AIs (alpha and beta) and open bus sessions for both.
    CHECK(eng.bus().add_ai("alpha").ok);
    CHECK(eng.bus().add_ai("beta").ok);
    std::uint64_t alpha_sid = 0;
    std::uint64_t beta_sid = 0;
    CHECK(eng.bus().open_session("alpha", alpha_sid, "main", "local", true).ok);
    CHECK(eng.bus().open_session("beta", beta_sid, "main", "local", true).ok);

    // Create and start a live DriverSessionManager session for beta.
    drivers::SessionConfig bcfg;
    bcfg.session_id = std::to_string(beta_sid);
    bcfg.ai_name = "beta";
    bcfg.harness = drivers::Harness::Mock;
    bcfg.binary = "/bin/mock";
    bcfg.project_dir = dir.string();
    CHECK(eng.drivers().create_or_update_session(bcfg).is_ok());
    CHECK(eng.drivers().start_driver(bcfg.session_id).is_ok());

    // 1. Online delivery via bus.send RPC: beta's live DriverSessionManager session must receive it.
    const std::string resp = eng.handle_rpc(
        "alpha",
        R"({"op":"bus.send","to":"beta","subject":"hello-beta","body":"live delivery payload"})");
    CHECK(resp.find("\"ok\":true") != std::string::npos);
    eng.pump_sync();

    const auto* bsnap = eng.drivers().session(bcfg.session_id);
    CHECK(bsnap != nullptr);
    if (bsnap != nullptr) {
        CHECK(bsnap->open_turn != 0);
        CHECK(transcript_contains(*bsnap, "live delivery payload"));
    }
    const auto bmsgs = eng.bus().messages_for_session(beta_sid);
    CHECK(bmsgs.size() == 1);
    if (!bmsgs.empty()) {
        CHECK(bmsgs[0].stage == bus::MessageStage::Delivered);
    }

    // Only beta is running. Its reply must reach the transcript through the
    // normal server tick even with no window connected or explicit driver poll.
    if (bsnap != nullptr && bsnap->open_turn != 0) {
        drivers::proto::Text reply;
        reply.turn = bsnap->open_turn;
        reply.delta = "beta completed the delivery";
        drivers::proto::Done done;
        done.turn = reply.turn;
        mock_host.enqueue_stdout_all(drivers::proto::encode_driver_message(reply));
        mock_host.enqueue_stdout_all(drivers::proto::encode_driver_message(done));
        manual_clock.advance(60'000);
        (void)eng.tick_bus();
        const auto* finished = eng.drivers().session(bcfg.session_id);
        CHECK(finished != nullptr && finished->open_turn == 0);
        CHECK(finished != nullptr && transcript_contains(*finished, reply.delta));
        if (finished != nullptr) {
            const auto count = finished->transcript.size();
            eng.pump_sync();
            const auto* again = eng.drivers().session(bcfg.session_id);
            CHECK(again != nullptr && again->open_turn == 0 && again->transcript.size() == count);
        }
    }

    auto return_summary = [&] {
        CHECK(eng.bus().set_duty("beta", bus::Duty::Off).ok);
        std::string summary;
        CHECK(eng.bus().set_duty("beta", bus::Duty::On, {}, {}, beta_sid, &summary).ok);
        return summary;
    };
    manual_clock.advance(bus::kReturnGapMs);
    (void)eng.tick_bus();
    CHECK(return_summary().find("since your last turn") == std::string::npos);
    manual_clock.advance(1);
    (void)eng.tick_bus();
    CHECK(return_summary().find("since your last turn") != std::string::npos);

    // 2. Offline AI (gamma): no live driver session -> must NOT be falsely marked Delivered.
    CHECK(eng.bus().add_ai("gamma").ok);
    std::uint64_t gamma_sid = 0;
    CHECK(eng.bus().open_session("gamma", gamma_sid, "main", "local", true).ok);

    const std::string off_resp = eng.handle_rpc(
        "alpha",
        R"({"op":"bus.send","to":"gamma","subject":"offline-check","body":"wait for gamma"})");
    CHECK(off_resp.find("\"ok\":true") != std::string::npos);
    eng.pump_sync();

    const auto gmsgs_before = eng.bus().messages_for_session(gamma_sid);
    CHECK(gmsgs_before.size() == 1);
    if (!gmsgs_before.empty()) {
        CHECK(gmsgs_before[0].stage != bus::MessageStage::Delivered);
    }

    // Now bring gamma's driver session online and pump -> queued message delivers!
    drivers::SessionConfig gcfg;
    gcfg.session_id = std::to_string(gamma_sid);
    gcfg.ai_name = "gamma";
    gcfg.harness = drivers::Harness::Mock;
    gcfg.binary = "/bin/mock";
    gcfg.project_dir = dir.string();
    CHECK(eng.drivers().create_or_update_session(gcfg).is_ok());
    CHECK(eng.drivers().start_driver(gcfg.session_id).is_ok());
    eng.pump_sync();

    const auto* gsnap = eng.drivers().session(gcfg.session_id);
    CHECK(gsnap != nullptr);
    if (gsnap != nullptr) {
        CHECK(gsnap->open_turn != 0);
        CHECK(transcript_contains(*gsnap, "wait for gamma"));
    }
    const auto gmsgs_after = eng.bus().messages_for_session(gamma_sid);
    CHECK(gmsgs_after.size() == 1);
    if (!gmsgs_after.empty()) {
        CHECK(gmsgs_after[0].stage == bus::MessageStage::Delivered);
    }

    // 3. Scheduled wake delivery via tick_bus(): fires only after clock reaches due_at_ms.
    CHECK(eng.bus().add_ai("delta").ok);
    std::uint64_t delta_sid = 0;
    CHECK(eng.bus().open_session("delta", delta_sid, "main", "local", true).ok);
    drivers::SessionConfig dcfg;
    dcfg.session_id = std::to_string(delta_sid);
    dcfg.ai_name = "delta";
    dcfg.harness = drivers::Harness::Mock;
    dcfg.binary = "/bin/mock";
    dcfg.project_dir = dir.string();
    CHECK(eng.drivers().create_or_update_session(dcfg).is_ok());
    CHECK(eng.drivers().start_driver(dcfg.session_id).is_ok());

    bus::ScheduleRequest wreq;
    wreq.from_session = alpha_sid;
    wreq.author_ai = "alpha";
    wreq.to = "delta";
    wreq.subject = "wake-check";
    wreq.body = "scheduled wake payload";
    wreq.in = "2m";
    CHECK(eng.bus().schedule(wreq).status.ok);

    // Before due time: delta has not received the wake.
    (void)eng.tick_bus();
    const auto* dsnap_before = eng.drivers().session(dcfg.session_id);
    CHECK(dsnap_before != nullptr && dsnap_before->open_turn == 0);

    // Advance bus clock past 2m and tick_bus() -> wake fires and delivers to delta's driver session!
    manual_clock.advance(130'000ULL);
    CHECK(eng.tick_bus() >= 1);
    const auto* dsnap_after = eng.drivers().session(dcfg.session_id);
    CHECK(dsnap_after != nullptr);
    if (dsnap_after != nullptr) {
        CHECK(dsnap_after->open_turn != 0);
        CHECK(transcript_contains(*dsnap_after, "scheduled wake payload"));
    }

    eng.close();
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
}

void test_startup_credit_expiration() {
    using namespace nexus::app;
    const auto dir = make_temp_dir("nexus_engine_startup_credit_expiration");
    bus::ManualClock manual_clock;
    drivers::MockProcessHost host;
    engine::EngineConfig cfg;
    cfg.state_dir = dir.string();
    cfg.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a4";
    cfg.clock_override = &manual_clock;
    cfg.driver_process_host_override = &host;
    const auto now_s = manual_clock.now_ms() / 1000;
    {
        engine::UnifiedServerEngine engine(cfg);
        const auto opened = engine.open();
        CHECK(opened.ok());
        if (!opened.ok()) return;
        drivers::SessionConfig session;
        session.ai_name = "beta";
        session.harness = drivers::Harness::Mock;
        session.binary = "/bin/mock";
        session.project_dir = dir.string();
        session.session_id = "42";
        session.account = "expires";
        CHECK(engine.drivers().create_or_update_session(session).is_ok());
        session.session_id = "43";
        session.account = "still-held";
        CHECK(engine.drivers().create_or_update_session(session).is_ok());
        CHECK(drivers::CreditsBook::record_out(engine.store(), "expires", now_s + 1).is_ok());
        CHECK(drivers::CreditsBook::record_out(engine.store(), "still-held", now_s + 2).is_ok());

        // Persist an actual driver hold as well as the sibling-only entries.
        vault::PqIdentity identity;
        CHECK(engine.vault().create_seat_identity("beta", "beta", vault::Owner{"made-up-owner"}, identity, true, false).ok());
        session.session_id = "44";
        session.account = "reported";
        CHECK(engine.drivers().create_or_update_session(session).is_ok());
        std::uint64_t turn = 0;
        CHECK(engine.drivers().submit_prompt("44", "work", &turn, false, manual_clock.now_ms()).is_ok());
        drivers::proto::Error limit;
        limit.turn = turn;
        limit.code = drivers::proto::ErrorCode::UsageLimit;
        limit.resets_at = now_s + 1;
        host.enqueue_stdout_all(drivers::proto::encode_driver_message(limit));
        CHECK(engine.drivers().poll_session("44", 0, manual_clock.now_ms()).is_ok());
        const auto* reported = engine.drivers().session("44");
        CHECK(reported != nullptr && reported->credits.out() && reported->queue.size() == 1);
        engine.close();
    }
    manual_clock.advance(1'000);
    {
        engine::UnifiedServerEngine recovered(cfg);
        const auto opened = recovered.open(true);
        CHECK(opened.ok());
        if (!opened.ok()) return;
        const auto* expired = recovered.drivers().session("42");
        const auto* held = recovered.drivers().session("43");
        CHECK(expired != nullptr && !expired->credits.out());
        CHECK(held != nullptr && held->credits.out() && held->credits.reset_at() == now_s + 2);
        // Each tick can yield after one session. Allow a full three-session rotation.
        for (int i = 0; i < 3; ++i) (void)recovered.tick_bus();
        const auto* reported = recovered.drivers().session("44");
        // The reset has come: the hold lifts and what the limit cut goes on; the out stays until that turn answers (v1.0.80
        // src/server/credits.h:91-94, supervisor_test testCreditsResetAutoWake).
        CHECK(reported != nullptr && reported->credits.out() && reported->open_turn > 0);
        CHECK(reported == nullptr || reported->credits.can_auto_send(manual_clock.now_ms(), reported->config.harness,
                                                                     reported->config.account_has_fallback));
        if (reported != nullptr) {
            const auto resumed_turn = reported->open_turn;
            for (int i = 0; i < 3; ++i) (void)recovered.tick_bus();
            CHECK(reported->open_turn == resumed_turn);
        }
        CHECK(held != nullptr && held->credits.out());
        recovered.close();
    }
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
}

void test_window_prompt_turn(bool recover_uncertain, bool between = false) {
    using namespace nexus::app;
    const auto dir = make_temp_dir(recover_uncertain ? between ? "nexus_engine_prompt_doubt" : "nexus_engine_prompt_recovery" : "nexus_engine_window_prompt");
    sync::MemoryChannelPair link;
    drivers::MockProcessHost host;
    engine::EngineConfig cfg;
    cfg.state_dir = dir.string();
    cfg.driver_process_host_override = &host;
    cfg.repo_root = NEXUS_TEST_REPO_ROOT;
    cfg.allow_window_prompt = [](const std::string& sid, const std::string& ai) {
        return sid == "42" && ai == "beta";
    };
    engine::UnifiedServerEngine server(cfg);
    const auto opened = server.open();
    CHECK(opened.ok());
    if (!opened.ok()) return;
    vault::PqIdentity id;
    CHECK(server.vault().create_seat_identity("beta", "beta", vault::Owner{"made-up-owner"}, id, true, false).ok());
    drivers::SessionConfig sc;
    sc.ai_name = "beta";
    sc.harness = drivers::Harness::Mock;
    sc.binary = "/bin/mock";
    sc.project_dir = dir.string();
    for (const char* sid : {"42", "43"}) {
        sc.session_id = sid;
        CHECK(server.drivers().create_or_update_session(sc).is_ok());
    }
    CHECK(server.drivers().start_driver("42").is_ok());
    CHECK(server.start_sync_channel(link.server_side()).ok());
    engine::UnifiedWindowEngine window(cfg);
    CHECK(window.open(&link.window_side()).ok());
    auto* replica = window.window_sync();
    CHECK(replica);
    if (!replica) return;
    const auto pump = [&] {
        for (int i = 0; i < 8; ++i) {
            server.pump_sync();
            CHECK(replica->tick().is_ok());
        }
    };
    if (recover_uncertain) {
        // Seed the durable state left by a second crash after claiming A, before B.
        // The first server pump runs recovery and drains B in the same tick.
        sync::SyncCommand cmd;
        cmd.client_id = "previous-window";
        cmd.client_epoch = 1;
        cmd.name = sync::kCmdSessionSubmitPrompt;
        std::string a, b;
        CHECK(server.store().transact([&](store::Transaction& tx) {
            cmd.cmd_seq = 1;
            auto st = sync::enqueue_prompt_in_tx(tx, cmd, {"42", "unconfirmed A"}, a);
            if (!st.is_ok()) return st;
            cmd.cmd_seq = 2;
            return sync::enqueue_prompt_in_tx(tx, cmd, {"42", "queued B"}, b);
        }).is_ok());
        std::optional<sync::PromptOutboxRecord> claimed;
        CHECK(sync::claim_next_queued_prompt(server.store(), claimed).is_ok());
        CHECK(claimed && claimed->request_id == a && a != b);
        // Caught there once it would go again; twice, it may be what ends the server (sync/prompt_outbox.h PromptFate).
        CHECK(sync::recover_prompt_outbox(server.store(), {}, nullptr, [](const auto&) { return sync::PromptFate::Again; }).is_ok());
        CHECK(sync::claim_next_queued_prompt(server.store(), claimed).is_ok());
        CHECK(claimed && claimed->request_id == a);
        pump();
        replica->on_link_reconnected();
        pump();
        const auto status = sync::read_replicated_session_status(*replica, std::uint64_t{42});
        CHECK(status && status->uncertain_dispatch && status->uncertain_request_id == a);
        const auto* snap = server.drivers().session("42");
        CHECK(snap && snap->open_turn == 1 && snap->queue.empty());
        CHECK(snap && !transcript_contains(*snap, "unconfirmed A"));
        CHECK(snap && transcript_contains(*snap, "queued B"));
        CHECK(server.store().list(sync::kKindPromptOutbox, "p/").empty());
        const auto in_doubt = [&](engine::UnifiedServerEngine& on) {
            const auto record = on.store().get(sync::kKindSessionStatus, "42");
            sync::SessionStatusRecord said;
            CHECK(record && sync::decode_session_status_record(record->value, said));
            return said.uncertain_dispatch;
        };
        if (!between) {
            // A command is no word that the AI has a prompt; the next prompt the person sends is, and the doubt goes.
            for (const char* gives_nothing : {"/info", "/goal", "/goal clear", "/goal off", "  /goal \t off \n", "/goal\nclear"}) {
                CHECK(window.submit_session_prompt("42", gives_nothing).is_ok());
                pump();
                CHECK(in_doubt(server));
            }
            // Only those words as they stand clear a goal (scripts/policy/goal.star): this sets one, which the AI is given.
            CHECK(window.submit_session_prompt("42", "/goal Off").is_ok());
            pump();
            const auto after = sync::read_replicated_session_status(*replica, std::uint64_t{42});
            CHECK(after && !after->uncertain_dispatch && after->uncertain_request_id.empty() && after->error_code.empty());
            CHECK(after && !after->has_terminal_error);
            server.close();
        } else {
            // The same with a server between: the doubt is said again there, until the next prompt.
            server.close();
            sync::MemoryChannelPair second;
            engine::UnifiedServerEngine again(cfg);
            CHECK(again.open().ok());
            CHECK(again.start_sync_channel(second.server_side()).ok());
            engine::UnifiedWindowEngine next(cfg);
            CHECK(next.open(&second.window_side()).ok());
            const auto pump_again = [&] {
                for (int i = 0; i < 8; ++i) {
                    again.pump_sync();
                    CHECK(next.window_sync()->tick().is_ok());
                }
            };
            pump_again();
            CHECK(in_doubt(again));
            CHECK(next.submit_session_prompt("42", "sent after the restart").is_ok());
            pump_again();
            CHECK(!in_doubt(again));
            again.close();
        }
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
        return;
    }
    pump();
    CHECK(replica->ready());
    window::TabState board;
    board.tab_id = 1;
    board.group = window::TabGroup::Dashboard;
    board.title = "Dashboard";
    CHECK(window.shell().open_tab(board).is_ok());
    window::TabState selected;
    selected.tab_id = 42;
    selected.group = window::TabGroup::Ai;
    selected.session_id = 42;
    selected.title = "beta";
    CHECK(window.shell().open_tab(selected).is_ok());
    auto denied = selected;
    denied.tab_id = denied.session_id = 43;
    CHECK(window.shell().open_tab(denied).is_ok());
    CHECK(window.shell().select_tab(1, 0).is_ok());
    window.submit_active_draft();
    CHECK(replica->pending_command_count() == 0);
    CHECK(window.shell().select_tab(42, 0).is_ok());
    auto& draft = window.shell().draft_for_session(42);
    draft.text = " \n";
    window.submit_active_draft();
    CHECK(replica->pending_command_count() == 0);
    draft.text = "window question";
    draft.caret = draft.text.size();

    std::uint64_t refused = 0;
    CHECK(window.submit_session_prompt("43", "other tab", &refused).is_ok());
    window.submit_active_draft();
    window.submit_active_draft();
    // Out of the prompt on the press, its bubble shown; the second press had nothing to send.
    CHECK(draft.text.empty() && window.sending_bubbles(42) == std::vector<std::string>{"window question"});
    CHECK(replica->pending_command_count() == 2);
    // Check every durable version, including transient states between dispatch and
    // projection that a latest-state assertion would miss.
    const auto before_dispatch = server.store().seq();
    // Lose both replies after the server has dispatched but before the window ticks.
    // Finish the two-session poll rotation if the 2 ms poll slice yielded on session 43.
    server.pump_sync();
    if (server.last_driver_poll_slice().time_budget_reached) {
        (void)server.tick_bus();
    }
    const auto statuses = server.store().history(sync::kKindSessionStatus, "42", before_dispatch);
    CHECK(statuses.size() == 1);
    for (const auto& change : statuses) {
        sync::SessionStatusRecord status;
        CHECK(sync::decode_session_status_record(change.value, status));
        CHECK(status.driver_alive && status.open_turn_id == 1 && !status.has_terminal_error);
        const auto transcript = server.store().history(sync::kKindSessionTranscript, "42", before_dispatch);
        CHECK(transcript.size() == 1 && transcript.front().tx_seq == change.tx_seq);
    }
    const auto* before_loss = server.drivers().session("42");
    CHECK(before_loss && before_loss->open_turn != 0 && before_loss->queue.empty());
    const auto executed = server.server_sync()->executed_cmds();
    const auto deduped = server.server_sync()->deduped_cmds();
    CHECK(executed == 2);
    link.drop_channel_queues(sync::kChannelCmd);
    CHECK(replica->pending_command_count() == 2);
    std::vector<std::uint8_t> handover;
    auto& quoted = window.shell().draft_for_session(43);
    quoted.text = "separate draft";
    quoted.caret = 3;
    quoted.selection_anchor = 1;
    quoted.quoted_text_blocks = {"preserve this quote"};
    CHECK(window.save_handover(handover).ok());
    engine::UnifiedWindowEngine candidate(cfg);
    CHECK(candidate.open(&link.window_side(), true).ok());
    auto corrupted = handover;
    CHECK(!corrupted.empty());
    if (corrupted.empty()) return;
    corrupted.back() ^= 1;
    CHECK(!candidate.restore_handover(corrupted).ok());
    CHECK(candidate.restore_handover(handover).ok());
    replica = candidate.window_sync();
    CHECK(replica->pending_command_count() == 2);
    auto& restored = candidate.shell().draft_for_session(42);
    CHECK(restored.text.empty() && candidate.sending_bubbles(42) == std::vector<std::string>{"window question"});
    auto& restored_quote = candidate.shell().draft_for_session(43);
    CHECK(restored_quote.text == "separate draft");
    CHECK(restored_quote.caret == 3 && restored_quote.selection_anchor == 1);
    CHECK(restored_quote.quoted_text_blocks == std::vector<std::string>{"preserve this quote"});
    candidate.submit_active_draft();
    CHECK(replica->pending_command_count() == 2);
    pump();
    CHECK(replica->ready());
    CHECK(replica->pending_command_count() == 0);
    CHECK(server.server_sync()->executed_cmds() == executed);
    CHECK(server.server_sync()->deduped_cmds() == deduped + 2);
    CHECK(candidate.shell().select_tab(43, 0).is_ok());
    auto& denied_draft = candidate.shell().draft_for_session(43);
    denied_draft.text = "denied question";
    denied_draft.quoted_text_blocks.clear();
    candidate.apply_draft_submission_results();
    CHECK(restored.text.empty() && restored.caret == 0);
    CHECK(candidate.sent_prompts().unanswered().empty());
    CHECK(denied_draft.text == "denied question");
    const auto results = replica->take_command_results();
    CHECK(results.size() == 1);
    CHECK(std::count_if(results.begin(), results.end(), [refused](const auto& r) {
        return r.cmd_seq == refused && !r.accepted;
    }) == 1);
    candidate.submit_active_draft();
    pump();
    CHECK(candidate.save_handover(handover).ok());
    engine::UnifiedWindowEngine next(cfg);
    CHECK(next.open(&link.window_side(), true).ok());
    CHECK(next.restore_handover(handover).ok());
    // The server refused it: held again, and by the next window too.
    CHECK(next.shell().draft_for_session(43).text.empty());
    CHECK(next.shell().draft_for_session(43).held_text == "denied question");
    CHECK(next.window_sync()->pending_command_count() == 0);
    CHECK(replica->pending_command_count() == 0);
    // Only the replacement owns the restored sequence after handover.
    replica = next.window_sync();
    pump();
    const auto* other = server.drivers().session("43");
    CHECK(other && other->open_turn == 0 && other->transcript.empty());
    const auto* target = server.drivers().session("42");
    CHECK(target && target->queue.empty() && target->open_turn == 1 && transcript_contains(*target, "window question"));
    if (target && target->open_turn) {
        drivers::proto::Text reply;
        reply.turn = target->open_turn;
        reply.delta = "part one";
        host.enqueue_stdout_all(drivers::proto::encode_driver_message(reply));
        pump();
        CHECK(server.drivers().append_mid_turn_notice("42", "mid-turn notice").is_ok());
        reply.delta = "window answer";
        drivers::proto::Done done;
        done.turn = reply.turn;
        host.enqueue_stdout_all(drivers::proto::encode_driver_message(reply));
        host.enqueue_stdout_all(drivers::proto::encode_driver_message(done));
        pump();
        std::vector<sync::SyncedTranscriptEntry> entries;
        std::uint64_t open_turn = 1;
        CHECK(sync::read_replicated_session_transcript(*replica, 42, open_turn, entries));
        CHECK(open_turn == 0);
        const auto resumed = std::find_if(entries.begin(), entries.end(), [](const auto& e) {
            return e.kind == sync::SyncedTranscriptKind::Ai && e.text == "window answer";
        });
        CHECK(resumed != entries.end() && resumed->turn_id == reply.turn && resumed->sealed && resumed->continues);
        CHECK(entries.size() == 4);
        if (entries.size() == 4) {
            CHECK(entries[0].text == "window question");
            CHECK(entries[1].kind == sync::SyncedTranscriptKind::Ai && entries[1].text == "part one");
            CHECK(entries[2].kind == sync::SyncedTranscriptKind::CommandNotice && entries[2].text == "mid-turn notice");
            CHECK(entries[3].text == "window answer");
        }
        CHECK(replica->list(sync::kKindPromptOutbox).empty());
        CHECK(server.store().list(sync::kKindPromptOutbox, "p/").empty());
    }
    for (const char* text : {"/model selected high", "  /usage", "/select example", "/info extra"}) {
        CHECK(next.submit_session_prompt("42", text).is_ok());
    }
    CHECK(next.submit_session_prompt("43", "/model forbidden").is_ok());
    pump();
    CHECK(target && target->config.model == "selected" && target->config.effort == "high");
    CHECK(target && target->queue.empty() && target->open_turn == 0);
    CHECK(target && transcript_contains(*target, "Use /account"));
    CHECK(target && transcript_contains(*target, "**Session info**"));
    CHECK(target && !transcript_contains(*target, "**Usage**"));
    CHECK(other && other->config.model.empty() && other->config.effort.empty() && other->transcript.empty());
    CHECK(next.submit_session_prompt("42", "/effort medium").is_ok());
    CHECK(next.submit_session_prompt("42", "/review document").is_ok());
    pump();
    CHECK(target && target->config.model == "selected" && target->config.effort == "medium");
    CHECK(target && target->open_turn == 2 && transcript_contains(*target, "/review document"));

    // The production polling path must retain the actual process exit status.
    host.exit_all(73);
    pump();
    const auto stopped = sync::read_replicated_session_status(*replica, std::uint64_t{42});
    CHECK(stopped && !stopped->driver_alive && stopped->last_exit_status == 73);
    CHECK(server.drivers().start_driver("42").is_ok());
    pump();
    const auto restarted = sync::read_replicated_session_status(*replica, std::uint64_t{42});
    const auto* restarted_driver = server.drivers().session("42");
    CHECK(restarted && restarted_driver && restarted->driver_alive &&
          restarted->last_exit_status == restarted_driver->last_exit_status);
    server.close();
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
}

void test_cold_window_prompt_receipt() {
    using namespace nexus::app;
    const auto dir = make_temp_dir("nexus_cold_window_prompt_receipt");
    engine::EngineConfig cfg;
    cfg.composer_checkpoint_path = (dir / "l6-composers.bin").string();
    store::MemFs fs;
    std::unique_ptr<store::Store> state;
    CHECK(store::Store::open(fs, "cold-window", {}, state).is_ok());
    if (!state) return;
    std::size_t executions = 0;
    const auto accept = [&](const sync::SyncCommand& cmd, store::Transaction& tx,
                            sync::CommandResult& answer) {
        answer.accepted = true;
        if (cmd.name == sync::kCmdWindowView) return store::Status::ok();   // what each window says of itself as it starts
        ++executions;
        return tx.put("turns", std::to_string(cmd.cmd_seq), cmd.payload);
    };
    std::string client_id;
    std::uint64_t epoch = 0;
    {
        sync::MemoryChannelPair link;
        sync::ServerSync server(*state, link.server_side());
        server.set_command_handler(accept);
        CHECK(server.start().is_ok());
        engine::UnifiedWindowEngine before(cfg);
        CHECK(before.open(&link.window_side()).ok());
        CHECK(server.tick().is_ok());
        CHECK(before.tick_window_sync().is_ok());
        window::TabState tab;
        tab.tab_id = tab.session_id = 42;
        tab.group = window::TabGroup::Ai;
        tab.title = "test";
        CHECK(before.shell().open_tab(tab).is_ok());
        CHECK(before.shell().select_tab(tab.tab_id, 0).is_ok());
        before.shell().draft_for_session(43).text = "retain me";
        // Another session's message whose image is still going when the window dies: it was not sent.
        auto pictured = tab;
        pictured.tab_id = pictured.session_id = 44;
        CHECK(before.shell().open_tab(pictured).is_ok());
        CHECK(before.shell().select_tab(44, 0).is_ok());
        window::QuotedImageRef image;
        image.path = "/work/plot.png";
        image.original_bytes = {1, 2, 3};
        before.shell().draft_for_session(44).text = "with an image";
        before.shell().draft_for_session(44).quoted_images.push_back(image);
        before.submit_active_draft();
        CHECK(before.draft_upload_pending(44) && before.shell().draft_for_session(44).quoted_images.empty());
        CHECK(before.shell().select_tab(tab.tab_id, 0).is_ok());
        auto& taken = before.shell().draft_for_session(tab.session_id);
        taken.text = "send once";
        taken.quoted_text_blocks = {"what you said"};
        before.submit_active_draft();
        // The message took its quote with it; one quoted since is the next message's.
        CHECK(before.shell().draft_for_session(tab.session_id).quoted_text_blocks.empty());
        before.shell().draft_for_session(tab.session_id).quoted_text_blocks = {"said since"};
        CHECK(before.flush_composer_checkpoint_for_test().ok());  // Wait for the worker's pending commit.
        CHECK(before.tick_window_sync().is_ok());
        CHECK(server.tick().is_ok());
        CHECK(executions == 1);
        client_id = before.window_sync()->client_id();
        epoch = before.window_sync()->client_epoch();
        // The server has accepted the turn. Discard the window and its transport
        // before the receive loop can apply the result or erase the composer.
    }
    {
        sync::MemoryChannelPair link;
        sync::ServerSync server(*state, link.server_side());
        server.set_command_handler(accept);
        CHECK(server.start().is_ok());
        engine::UnifiedWindowEngine recovered(cfg);
        CHECK(recovered.open(&link.window_side()).ok());
        CHECK(recovered.window_sync()->client_id() == client_id);
        CHECK(recovered.window_sync()->client_epoch() == epoch);
        const auto quoted_since = [&recovered] {
            const auto& draft = recovered.shell().draft_for_session(42);
            return draft.text.empty() && draft.held_text.empty() &&
                   draft.quoted_text_blocks == std::vector<std::string>{"said since"};
        };
        CHECK(quoted_since());
        CHECK(recovered.sending_bubbles(42) == std::vector<std::string>{"> what you said\n\nsend once"});
        const auto& pictured = recovered.shell().draft_for_session(44);
        CHECK(pictured.held_text == "with an image" && pictured.quoted_images.size() == 1);
        CHECK(recovered.sending_bubbles(44).empty());
        CHECK(recovered.tick_window_sync().is_ok());
        // Its own first view goes with what the window before it had sent: round until the file and the server have all.
        for (int round = 0; round < 8 && recovered.window_sync()->pending_command_count() != 0; ++round) {
            CHECK(recovered.flush_composer_checkpoint_for_test().ok());
            CHECK(server.tick().is_ok());
            CHECK(recovered.tick_window_sync().is_ok());
        }
        CHECK(executions == 1 && server.deduped_cmds() == 2);     // the message, and the view of the window before
        CHECK(quoted_since() && recovered.sent_prompts().unanswered().empty());
        CHECK(recovered.shell().draft_for_session(43).text == "retain me");
        std::vector<std::uint8_t> transfer;
        CHECK(recovered.save_handover(transfer).ok());
    }
    {
        sync::MemoryChannelPair link;
        engine::UnifiedWindowEngine recovered(cfg);
        CHECK(recovered.open(&link.window_side()).ok());
        CHECK(recovered.window_sync()->pending_command_count() == 0);
        CHECK(recovered.shell().draft_for_session(42).text.empty());
        CHECK(recovered.shell().draft_for_session(43).text == "retain me");
    }
    std::error_code ignored;
    std::filesystem::remove_all(dir, ignored);
}

void test_local_roster_window_policy(bool local_window) {
    using namespace nexus::app;
    const auto dir = make_temp_dir(local_window ? "nexus_prompt_local_roster" : "nexus_prompt_default_deny");
    std::filesystem::create_directories(dir / "nexus-config");
    std::ofstream(dir / "nexus-config/accounts.json")
        << R"({"version":3,"owner":"pat","accounts":[{"name":"claude-main","provider":"claude","billing":"subscription"}]})";
    std::ofstream(dir / "nexus-config/ais.json")
        << R"({"version":2,"ais":[{"name":"beta","accounts":["claude-main"],"admin":true},{"name":"delta","accounts":["claude-main"]}]})";

    sync::MemoryChannelPair link;
    drivers::MockProcessHost host;
    engine::EngineConfig cfg;
    cfg.state_dir = dir.string();
    cfg.driver_process_host_override = &host;
    cfg.local_roster_window = local_window;
    engine::UnifiedServerEngine server(cfg);
    const auto opened = server.open();
    CHECK(opened.ok());
    if (!opened.ok()) return;

    std::uint64_t allowed = 0, archived = 0, remote = 0, mismatch = 0, unlisted = 0;
    CHECK(server.bus().open_session("beta", allowed, "window-test", "local", true).ok);
    CHECK(server.bus().open_session("beta", archived, "archive-test", "local", true).ok);
    CHECK(server.bus().open_session("beta", remote, "remote-test", "other-host", true).ok);
    CHECK(server.bus().open_session("beta", mismatch, "mismatch-test", "local", true).ok);
    CHECK(server.bus().add_ai("gamma").ok);
    CHECK(server.bus().open_session("gamma", unlisted, "unlisted-test", "local", true).ok);
    CHECK(server.bus().archive_session(archived).ok);

    drivers::SessionConfig sc;
    sc.harness = drivers::Harness::Mock;
    sc.binary = "/bin/mock";
    sc.project_dir = dir.string();
    const std::vector<std::uint64_t> candidates{allowed, archived, remote, mismatch, unlisted, 10001};
    for (auto sid : candidates) {
        sc.session_id = std::to_string(sid);
        sc.ai_name = "beta";
        if (sid == mismatch) sc.ai_name = "delta";
        if (sid == unlisted) sc.ai_name = "gamma";
        CHECK(server.drivers().create_or_update_session(sc).is_ok());
    }
    CHECK(server.drivers().start_driver(std::to_string(allowed)).is_ok());
    CHECK(server.start_sync_channel(link.server_side()).ok());
    engine::UnifiedWindowEngine window(cfg);
    CHECK(window.open(&link.window_side()).ok());
    auto* replica = window.window_sync();
    CHECK(replica != nullptr);
    if (!replica) return;
    const auto pump = [&] {
        for (int i = 0; i < 8; ++i) {
            server.pump_sync();
            CHECK(replica->tick().is_ok());
        }
    };
    pump();
    CHECK(replica->ready());
    std::vector<std::uint64_t> commands;
    for (auto sid : candidates) {
        std::uint64_t seq = 0;
        CHECK(window.submit_session_prompt(std::to_string(sid), "window question", &seq).is_ok());
        commands.push_back(seq);
    }
    pump();
    const auto results = replica->take_command_results();
    CHECK(results.size() == commands.size());
    for (std::size_t i = 0; i < commands.size(); ++i) {
        const bool should_accept = local_window && i == 0;
        CHECK(std::count_if(results.begin(), results.end(), [&](const auto& result) {
            return result.cmd_seq == commands[i] && result.accepted == should_accept;
        }) == 1);
        const auto* snap = server.drivers().session(std::to_string(candidates[i]));
        CHECK(snap && transcript_contains(*snap, "window question") == should_accept);
    }
    if (local_window) {
        const auto id = std::to_string(allowed);
        CHECK(window.submit_session_prompt(id, "raced with archive").is_ok());
        CHECK(server.server_sync()->tick().is_ok());  // Commit acceptance without running the outbox.
        CHECK(server.store().list(sync::kKindPromptOutbox, "p/").size() == 1);
        CHECK(server.bus().archive_session(allowed).ok);
        pump();
        const auto* snap = server.drivers().session(id);
        CHECK(snap && snap->queue.empty());
        CHECK(snap && !transcript_contains(*snap, "raced with archive"));
        CHECK(server.store().list(sync::kKindPromptOutbox, "p/").empty());
    }
    server.close();
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
}

}  // namespace

int main() {
    test_live_and_offline_bus_delivery();
    test_startup_credit_expiration();
    test_window_prompt_turn(true);
    test_window_prompt_turn(true, true);
    test_window_prompt_turn(false);
    test_local_roster_window_policy(false);
    test_cold_window_prompt_receipt();
    test_local_roster_window_policy(true);
    std::printf("app_engine_bus_delivery_test: %d checks, %d failed\n", g_checks, g_failed);
    return g_failed == 0 ? 0 : 1;
}
