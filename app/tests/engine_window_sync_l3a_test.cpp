#include "app/engine/engine.h"
#include <nexus/vault/redactor.h>
#include "app/drivers/session_record.h"
#include "app/sync/transcript_log.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>
#if defined(_WIN32)
#include <process.h>
#else
#include <unistd.h>
#endif

namespace {

using namespace nexus::app;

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

struct ScopedUniqueTempDir {
    std::filesystem::path path;
    explicit ScopedUniqueTempDir(const char* prefix) {
        std::error_code ec;
        const std::filesystem::path base = std::filesystem::temp_directory_path(ec);
#if !defined(_WIN32)
        std::string tmpl = (base / (std::string(prefix) + "-XXXXXX")).string();
        if (char* created = ::mkdtemp(tmpl.data())) {
            path = created;
            return;
        }
#endif
        static std::atomic<std::uint64_t> seq{0};
        const auto now = static_cast<std::uint64_t>(
            std::chrono::steady_clock::now().time_since_epoch().count());
#if defined(_WIN32)
        const auto pid = static_cast<std::uint64_t>(::_getpid());
#else
        const auto pid = static_cast<std::uint64_t>(::getpid());
#endif
        path = base / (std::string(prefix) + "-" + std::to_string(pid) + "-" +
                       std::to_string(now) + "-" + std::to_string(++seq));
        std::filesystem::create_directories(path, ec);
    }
    ~ScopedUniqueTempDir() {
        if (!path.empty()) {
            std::error_code ec;
            std::filesystem::remove_all(path, ec);
        }
    }
    ScopedUniqueTempDir(const ScopedUniqueTempDir&) = delete;
    ScopedUniqueTempDir& operator=(const ScopedUniqueTempDir&) = delete;
};

sync::SessionProjectionInput build_projection(const drivers::SessionSnapshot& snap,
                                              std::uint64_t sid_num,
                                              bool last_turn_errored = false,
                                              const std::string& err_code = "",
                                              const std::string& err_msg = "",
                                              bool uncertain = false,
                                              const std::string& uncertain_req_id = "") {
    sync::SessionProjectionInput in;
    in.session_id = sid_num;
    in.session_id_str = snap.config.session_id;
    in.open_turn_id = snap.open_turn;
    in.growing_text = snap.growing_text;
    in.growing_continuing = snap.growing_continuing;
    in.driver_alive = snap.driver_alive;
    in.driver_down = snap.driver_down;
    in.sign_in_held = snap.sign_in_held;
    in.credits_out = snap.credits.out();
    in.last_turn_errored = last_turn_errored || snap.driver_down || snap.sign_in_held;
    in.last_error_code = err_code;
    in.last_error_message = err_msg;
    if (snap.last_exit_status.has_value()) {
        in.last_exit_status = static_cast<std::int32_t>(*snap.last_exit_status);
    }
    in.uncertain_dispatch = uncertain;
    in.uncertain_request_id = uncertain_req_id;

    std::uint64_t seq = 1u;
    for (const auto& ti : snap.transcript) {
        sync::SyncedTranscriptEntry e;
        e.entry_seq = seq++;
        e.turn_id = ti.turn;
        e.sealed = true;
        e.continues = false;
        e.text = ti.text;
        switch (ti.kind) {
            case drivers::SessionSnapshot::TranscriptItem::Kind::UserPrompt:
                e.kind = sync::SyncedTranscriptKind::Person;
                break;
            case drivers::SessionSnapshot::TranscriptItem::Kind::AiText:
                e.kind = sync::SyncedTranscriptKind::Ai;
                break;
            case drivers::SessionSnapshot::TranscriptItem::Kind::Notice:
                e.kind = sync::SyncedTranscriptKind::CommandNotice;
                break;
            case drivers::SessionSnapshot::TranscriptItem::Kind::Tool:
                e.kind = sync::SyncedTranscriptKind::Tool;
                break;
            case drivers::SessionSnapshot::TranscriptItem::Kind::Bus:
                e.kind = sync::SyncedTranscriptKind::Bus;
                break;
        }
        in.transcript_entries.push_back(std::move(e));
    }
    return in;
}

bool shell_transcript_contains(const window::WindowShell& shell, std::uint64_t sid, const std::string& needle) {
    const auto* tx = shell.find_transcript_for_session(sid);
    if (!tx) return false;
    for (const auto& e : tx->committed_entries()) {
        if (e.text.find(needle) != std::string::npos) return true;
    }
    return tx->streaming_text().find(needle) != std::string::npos;
}

void pump_all(engine::UnifiedServerEngine& eng,
              sync::WindowSync& win,
              window::WindowShell& shell,
              int rounds = 6) {
    window::AnimationPolicy anim;
    for (int i = 0; i < rounds; ++i) {
        (void)win.tick();
        eng.pump_sync();
        (void)win.tick();
        shell.sync_from_engine(win, sync::LinkPhase::Connected, 0u, 0.016, anim);
    }
}

void test_l3a_window_prompt_failure_and_no_replay() {
    const ScopedUniqueTempDir dir_guard("nexus_engine_window_sync_l3a_test");
    const auto dir = dir_guard.path;

    bus::ManualClock manual_clock;
    drivers::MockProcessHost mock_host;

    engine::EngineConfig cfg;
    cfg.state_dir = dir.string();
    cfg.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a9";
    cfg.repo_root.clear();
    cfg.clock_override = &manual_clock;
    cfg.driver_process_host_override = &mock_host;

    engine::UnifiedServerEngine eng(cfg);
    CHECK(eng.open().ok());

    vault::PqIdentity id;
    CHECK(eng.vault().create_seat_identity("alpha", "alpha", vault::Owner{"made-up-owner"}, id, /*is_admin=*/true, /*is_server=*/false).ok());
    CHECK(eng.bus().add_ai("alpha").ok);
    std::uint64_t alpha_sid = 0;
    CHECK(eng.bus().open_session("alpha", alpha_sid, "main", "local", true).ok);
    CHECK(alpha_sid == 1u);

    drivers::SessionConfig scfg;
    scfg.session_id = std::to_string(alpha_sid);
    scfg.ai_name = "alpha";
    scfg.harness = drivers::Harness::Mock;
    scfg.binary = "/bin/mock";
    scfg.project_dir = dir.string();
    CHECK(eng.drivers().create_or_update_session(scfg).is_ok());
    CHECK(eng.drivers().start_driver(scfg.session_id).is_ok());

    sync::MemoryChannelPair pair;
    CHECK(eng.start_sync_channel(pair.server_side()).ok());
    CHECK(eng.server_sync() != nullptr);

    // Wire L3a prompt command handler with strict session ownership + canonical sid check.
    eng.server_sync()->set_command_handler(sync::make_submit_prompt_command_handler(
        [&](const sync::SyncCommand& cmd, const sync::SubmitPromptRequest& req, store::Transaction&) -> sync::Status {
            if (cmd.client_id != "window-owner") {
                return sync::Status::make(sync::Code::Refused, "unauthorized window client");
            }
            if (eng.drivers().session(req.session_id) == nullptr) {
                return sync::Status::make(sync::Code::NotFound, "unknown session: " + req.session_id);
            }
            return sync::Status::ok();
        }));

    sync::WindowOptions wopts;
    wopts.client_id = "window-owner";
    wopts.client_epoch = 42u;
    sync::WindowSync win(pair.window_side(), wopts);
    CHECK(win.send_hello().is_ok());

    window::WindowShell shell(window::ChromeConfig{}, window::PlatformAuthKind::AppleLocalAuthentication, 600.0, false);
    window::TabState tab;
    tab.tab_id = 1u;
    tab.group = window::TabGroup::Ai;
    tab.title = "alpha";
    tab.session_id = alpha_sid;
    CHECK(shell.open_tab(tab).is_ok());
    pump_all(eng, win, shell);
    CHECK(win.ready());

    auto drain_and_project = [&](bool err_flag, const std::string& ecode, const std::string& emsg) {
        std::size_t drained = 0;
        CHECK(sync::drain_prompt_outbox(
                  eng.store(),
                  [&](const sync::PromptOutboxRecord& rec) -> sync::PromptDispatchOutcome {
                      std::uint64_t tid = 0;
                      const auto st = eng.drivers().submit_prompt(
                          rec.session_id, rec.prompt, &tid, /*is_peer=*/false, manual_clock.now_ms());
                      if (!st.is_ok()) {
                          return sync::PromptDispatchOutcome{false, 0u, "dispatch_failed", st.message()};
                      }
                      return sync::PromptDispatchOutcome{true, tid, "", ""};
                  },
                  [&](const sync::PromptOutboxRecord& rec, const sync::PromptDispatchOutcome& out) -> store::Status {
                      const auto* snap = eng.drivers().session(rec.session_id);
                      if (!snap) return store::Status::ok();
                      const bool has_err = !out.ok || err_flag;
                      const std::string code = !out.ok ? out.error_code : ecode;
                      const std::string msg = !out.ok ? out.error_message : emsg;
                      return sync::publish_session_projection(
                          eng.store(), build_projection(*snap, alpha_sid, has_err, code, msg));
                  },
                  &drained)
                  .is_ok());
        return drained;
    };

    // (a) Window prompt reaches same sid's transcript + driver reply syncs back to WindowShell.
    CHECK(win.send_command(sync::kCmdSessionSubmitPrompt,
                           sync::encode_submit_prompt_payload({scfg.session_id, "hello from window"}))
              .is_ok());
    pump_all(eng, win, shell);
    auto acks1 = win.take_command_results();
    CHECK(acks1.size() == 1u && acks1[0].accepted);
    CHECK(drain_and_project(false, "", "") == 1u);

    const auto* s1 = eng.drivers().session(scfg.session_id);
    CHECK(s1 != nullptr && s1->open_turn == 1u);
    CHECK(s1 != nullptr && !s1->transcript.empty() && s1->transcript.back().text == "hello from window");

    drivers::proto::Text reply;
    reply.turn = 1u;
    reply.delta = "reply from alpha";
    drivers::proto::Done done;
    done.turn = 1u;
    mock_host.enqueue_stdout_all(drivers::proto::encode_driver_message(reply));
    mock_host.enqueue_stdout_all(drivers::proto::encode_driver_message(done));
    (void)eng.tick_bus();

    const auto* s2 = eng.drivers().session(scfg.session_id);
    CHECK(s2 != nullptr && s2->open_turn == 0u);
    CHECK(sync::publish_session_projection(eng.store(), build_projection(*s2, alpha_sid)).is_ok());
    pump_all(eng, win, shell);

    CHECK(shell_transcript_contains(shell, alpha_sid, "hello from window"));
    CHECK(shell_transcript_contains(shell, alpha_sid, "reply from alpha"));
    const auto* wst1 = shell.session_status_for(alpha_sid);
    CHECK(wst1 != nullptr && wst1->open_turn_id == 0u && !wst1->has_terminal_error && wst1->driver_alive);

    // (c) Link drop before CommandAck + reconnect + repeated polls -> NO silent replay or duplicate!
    CHECK(win.send_command(sync::kCmdSessionSubmitPrompt,
                           sync::encode_submit_prompt_payload({scfg.session_id, "second prompt once"}))
              .is_ok());
    (void)eng.server_sync()->tick();       // Server commits outbox + sends CommandAck
    pair.drop_channel_queues(sync::kChannelCmd);  // Drop CommandAck in flight
    win.on_link_reconnected();
    pump_all(eng, win, shell);

    auto acks2 = win.take_command_results();
    CHECK(acks2.size() == 1u && acks2[0].accepted);
    CHECK(eng.server_sync()->deduped_cmds() >= 1u);
    CHECK(drain_and_project(false, "", "") == 1u);

    // Repeated polls (including disconnected tick_bus) must NOT replay or duplicate entries.
    const std::size_t tx_count_before = eng.drivers().session(scfg.session_id)->transcript.size();
    for (int i = 0; i < 10; ++i) {
        (void)eng.tick_bus();
        CHECK(drain_and_project(false, "", "") == 0u);
    }
    CHECK(eng.drivers().session(scfg.session_id)->transcript.size() == tx_count_before);

    // (b) Terminal failure (driver crash / exit 137 mid-turn) is visible to WindowShell.
    mock_host.exit_all(137);
    (void)eng.tick_bus();
    const auto* crashed = eng.drivers().session(scfg.session_id);
    CHECK(crashed != nullptr && crashed->driver_down && crashed->open_turn == 0u);
    CHECK(crashed != nullptr && crashed->last_exit_status.has_value() && *crashed->last_exit_status == 137);
    CHECK(sync::publish_session_projection(
              eng.store(),
              build_projection(*crashed, alpha_sid, true, "driver_exit", crashed->last_return_notice))
              .is_ok());
    pump_all(eng, win, shell);

    const auto* wst_err = shell.session_status_for(alpha_sid);
    CHECK(wst_err != nullptr);
    if (wst_err != nullptr) {
        CHECK(wst_err->driver_down);
        CHECK(wst_err->has_terminal_error);
        CHECK(wst_err->open_turn_id == 0u);
        CHECK(wst_err->last_exit_status.has_value() && *wst_err->last_exit_status == 137);
        CHECK(wst_err->error_code == "driver_exit");
        CHECK(wst_err->error_message.find("RETURNED:") != std::string::npos);
    }

    // (b3) A start that is refused: the person's prompt is kept in the queue, is no failed dispatch, and never loops.
    // (Neither a hold for a login nor one for credits refuses the person's prompt any more; a driver this server may not
    // start does: a mock for an AI that is no admin.)
    eng.drivers().set_admin_authority([](const std::string&) { return false; });

    CHECK(win.send_command(sync::kCmdSessionSubmitPrompt,
                           sync::encode_submit_prompt_payload({scfg.session_id, "to an AI whose driver may not start"}))
              .is_ok());
    pump_all(eng, win, shell);
    auto acks3 = win.take_command_results();
    CHECK(acks3.size() == 1u && acks3[0].accepted);
    CHECK(drain_and_project(false, "", "") == 1u);
    CHECK(drain_and_project(false, "", "") == 0u);  // Never loops!
    pump_all(eng, win, shell);
    const auto* wst_disp = shell.session_status_for(alpha_sid);
    CHECK(wst_disp != nullptr && wst_disp->error_code != "dispatch_failed" && wst_disp->open_turn_id == 0u);
    const auto* kept_snap = eng.drivers().session(scfg.session_id);
    CHECK(kept_snap != nullptr && kept_snap->open_turn == 0u && kept_snap->queue.size() == 1u &&
          kept_snap->queue.front().text == "to an AI whose driver may not start");
}

void test_lost_acks_with_queued_prompts_driver_error_and_roster_change() {
    const ScopedUniqueTempDir dir("nexus_desktop_ack_replay");
    std::filesystem::create_directories(dir.path / "nexus-config");
    std::ofstream(dir.path / "nexus-config/accounts.json")
        << R"({"version":3,"owner":"fixture","accounts":[{"name":"test-account","provider":"claude","billing":"subscription"}]})";
    std::ofstream(dir.path / "nexus-config/ais.json")
        << R"({"version":2,"ais":[{"name":"alpha","accounts":["test-account"],"admin":true}]})";
    drivers::MockProcessHost host;
    bus::ManualClock clock(1000u);
    engine::EngineConfig cfg;
    cfg.state_dir = dir.path.string();
    cfg.clock_override = &clock;
    cfg.driver_process_host_override = &host;
    cfg.local_roster_window = true;
    sync::MemoryChannelPair link;
    engine::UnifiedServerEngine server(cfg);
    const auto opened = server.open();
    CHECK(opened.ok());
    if (!opened.ok()) return;

    const auto primary = server.store().get("roster", "primary:alpha");
    CHECK(primary.has_value());
    if (!primary) return;
    const std::string sid(primary->value.begin(), primary->value.end());
    const auto session = std::stoull(sid);
    drivers::SessionConfig driver;
    driver.session_id = sid;
    driver.ai_name = "alpha";
    driver.account = "test-account";
    driver.harness = drivers::Harness::Mock;
    driver.binary = "/bin/mock";
    driver.project_dir = dir.path.string();
    CHECK(server.drivers().create_or_update_session(driver).is_ok());

    CHECK(server.start_sync_channel(link.server_side()).ok());
    engine::UnifiedWindowEngine window(cfg);
    CHECK(window.open(&link.window_side()).ok());
    auto* replica = window.window_sync();
    CHECK(replica != nullptr);
    if (!replica) return;
    const auto pump = [&] {
        for (int i = 0; i < 8; ++i) {
            CHECK(replica->tick().is_ok());
            server.pump_sync();
        }
    };
    const auto render = [&] {
        std::vector<std::uint8_t> rgba;
        CHECK(window.render_surface_rgba("", "", "{}", 1u, 640u, 480u, rgba).ok());
    };
    const auto& shell = window.shell();
    const auto history = [&] {
        std::vector<std::string> texts;
        if (const auto* tx = shell.find_transcript_for_session(session)) {
            for (const auto& row : tx->committed_entries()) texts.push_back(row.text);
        }
        return texts;
    };
    const auto committed_turn = [&] {
        const auto* status = shell.session_status_for(session);
        return status == nullptr ? 0u : status->open_turn_id;
    };
    pump();
    render();
    CHECK(replica->ready());
    const auto tab = shell.tab_strip().roster_tab_id("alpha");
    CHECK(tab != 0u && window.shell().select_tab(tab, 0.0).is_ok());

    std::uint64_t first = 0, second = 0, third = 0, created = 0;
    CHECK(window.submit_session_prompt(sid, "first turn", &first).is_ok());
    pump();
    (void)server.tick_bus();
    pump();
    render();
    const auto initial = replica->take_command_result(first);
    CHECK(initial && initial->accepted);
    const auto first_turn = committed_turn();
    CHECK(first_turn != 0u);
    CHECK(history() == std::vector<std::string>{"first turn"});

    // Accept all three commands while the first turn is still open, then drop
    // their acknowledgments. The roster addition and driver queue proceed offline.
    CHECK(window.submit_session_prompt(sid, "queued", &second).is_ok());
    CHECK(window.submit_session_prompt(sid, "queued", &third).is_ok());
    CHECK(window.create_session_for_ai("alpha", &created).is_ok());
    CHECK(server.server_sync()->tick().is_ok());
    link.drop_channel_queues(sync::kChannelCmd);
    (void)server.tick_bus();
    // The poll budget may visit only one of the two roster sessions per tick.
    (void)server.tick_bus();
    CHECK(replica->pending_command_count() == 3u);
    CHECK(server.store().list(sync::kKindPromptOutbox, "p/").empty());

    std::vector<std::string> queued;
    const auto queue = server.store().get(sync::kKindSessionPromptQueue, sid);
    CHECK(queue && sync::decode_session_prompt_queue(queue->value, queued));
    CHECK((queued == std::vector<std::string>{"queued", "queued"}));

    drivers::proto::Error failure;
    failure.turn = first_turn;
    failure.code = drivers::proto::ErrorCode::Harness;
    failure.cause = "Synthetic turn failure";
    host.enqueue_stdout_all(drivers::proto::encode_driver_message(failure));
    (void)server.tick_bus();

    // Force a fresh snapshot alongside command replay. The identical accepted
    // texts are separate requests, and neither may be delivered a third time.
    const auto snapshots = replica->snapshots_applied();
    replica->on_link_reconnected();
    CHECK(replica->send_hello(true).is_ok());
    pump();
    render();
    CHECK(replica->snapshots_applied() > snapshots);
    CHECK(replica->pending_command_count() == 0u);
    for (const auto seq : {second, third, created}) {
        const auto result = replica->take_command_result(seq);
        CHECK(result && result->accepted);
    }
    CHECK(server.server_sync()->deduped_cmds() == 3u);

    const auto* members = shell.tab_sessions(tab);
    CHECK(members && members->size() == 2u);
    CHECK(shell.tab_strip().active_tab_id() == tab);
    CHECK(shell.tab_strip().active_tab() && shell.tab_strip().active_tab()->session_id == session);
    CHECK(replica->list("roster", "created:").size() == 1u);
    // The failure is logged and shows as the errored state, not as an entry (v1 src/server/driver_messages.cpp).
    CHECK((history() == std::vector<std::string>{"first turn", "queued"}));
    CHECK(shell.prompts_before(session, shell.prompt_history_position(session)) == 3u);
    const auto second_turn = committed_turn();
    CHECK(second_turn > first_turn);

    // A late completion for the failed turn must not complete its successor.
    drivers::proto::Done done;
    done.turn = first_turn;
    host.enqueue_stdout_all(drivers::proto::encode_driver_message(done));
    (void)server.tick_bus();
    pump();
    render();
    CHECK(committed_turn() == second_turn);
    for (int i = 0; i < 2; ++i) {
        done.turn = committed_turn();
        CHECK(done.turn == second_turn + static_cast<std::uint64_t>(i));
        host.enqueue_stdout_all(drivers::proto::encode_driver_message(done));
        (void)server.tick_bus();
        pump();
        render();
    }
    CHECK(committed_turn() == 0u);
    CHECK((history() == std::vector<std::string>{"first turn", "queued", "queued"}));
    CHECK(shell.prompts_before(session, shell.prompt_history_position(session)) == 3u);
    CHECK(!replica->get(sync::kKindSessionPromptQueue, sid));
    CHECK(replica->take_command_results().empty());
}

void test_refused_driver_transcript_commit_stays_off_sync() {
    for (const bool tool : {false, true}) {
        const ScopedUniqueTempDir dir("nexus_driver_transcript_commit");
        std::filesystem::create_directories(dir.path / "nexus-config");
        std::ofstream(dir.path / "nexus-config/accounts.json")
            << R"({"version":3,"owner":"fixture","accounts":[{"name":"test-account","provider":"claude","billing":"subscription"}]})";
        std::ofstream(dir.path / "nexus-config/ais.json")
            << R"({"version":2,"ais":[{"name":"alpha","accounts":["test-account"],"admin":true}]})";
        store::MemFs mem;
        drivers::MockProcessHost host;
        bus::ManualClock clock(1000u);
        engine::EngineConfig cfg;
        cfg.state_dir = dir.path.string();
        cfg.store_fs_override = &mem;
        cfg.clock_override = &clock;
        cfg.driver_process_host_override = &host;
        cfg.local_roster_window = true;
        sync::MemoryChannelPair link;
        engine::UnifiedServerEngine server(cfg);
        const auto opened = server.open();
        CHECK(opened.ok());
        if (!opened.ok()) continue;
        // A random vault value can share a prefix with the end of a delta. Force
        // that case in every run so the window must show just the safe prefix.
        const std::string held = "ply ";
        server.shared_redactor()->add_secret_view("fixture", held + "fixture suffix");
        const auto primary = server.store().get("roster", "primary:alpha");
        CHECK(primary.has_value());
        if (!primary) continue;
        drivers::SessionConfig driver;
        driver.session_id = std::string(primary->value.begin(), primary->value.end());
        driver.ai_name = "alpha";
        driver.account = "test-account";
        driver.harness = drivers::Harness::Mock;
        driver.binary = "/bin/mock";
        driver.project_dir = dir.path.string();
        CHECK(server.drivers().create_or_update_session(driver).is_ok());
        CHECK(server.start_sync_channel(link.server_side()).ok());
        sync::WindowOptions options;
        options.client_id = "window-owner";
        sync::WindowSync window(link.window_side(), options);
        CHECK(window.send_hello().is_ok());
        const auto pump = [&] {
            for (int i = 0; i < 8; ++i) {
                CHECK(window.tick().is_ok());
                server.pump_sync();
            }
        };

        const std::string& sid = driver.session_id;
        const auto numeric_sid = std::stoull(sid);
        std::uint64_t turn = 0;
        CHECK(server.drivers().submit_prompt(sid, "first", &turn).is_ok() && turn != 0);
        const std::string visible = "existing partial re";
        const std::string reply = visible + held;
        host.enqueue_stdout_all(drivers::proto::encode_driver_message(drivers::proto::Text{turn, reply}));
        CHECK(server.drivers().poll_session(sid, 0, clock.now_ms()).is_ok());
        // Peer text is durable in the driver checkpoint but absent from the window's queue projection.
        constexpr std::size_t max_payload = 8 * 1024;
        std::string peer_text;
        while (peer_text.size() < 2 * max_payload) peer_text += "queue fixture words ";
        CHECK(server.drivers().submit_prompt(sid, peer_text, nullptr, true).is_ok());
        const auto driver_head = server.store().get(drivers::DriverSessionManager::kSessionKind, sid);
        CHECK(driver_head && driver_head->value.size() > max_payload);
        pump();
        CHECK(window.ready());
        const auto source_before = drivers::whole_session_record(server.store(), sid);
        const auto replica_before = sync::whole_transcript_record(window, sid);
        CHECK(source_before && replica_before);
        if (!source_before || !replica_before) continue;
        std::uint64_t replica_turn = 0;
        std::vector<sync::SyncedTranscriptEntry> entries;
        CHECK(sync::read_session_transcript(window, numeric_sid, replica_turn, entries));
        const auto* live = server.drivers().session(sid);
        CHECK(live && live->growing_text == visible);
        CHECK(replica_turn == turn && !entries.empty() && !entries.back().sealed && entries.back().text == visible);

        // Refuse only the larger source checkpoint. The small sync transcript can still be written.
        server.store().set_max_payload_for_test(max_payload);
        host.enqueue_stdout_all(tool
            ? drivers::proto::encode_driver_message(drivers::proto::Tool{turn, "Read", "fixture.txt"})
            : drivers::proto::encode_driver_message(drivers::proto::TextEnd{turn}));
        const auto boundary = server.drivers().poll_session(sid, 0, clock.now_ms());
        CHECK(!boundary.is_ok() && boundary.message().find("journal transaction payload") != std::string::npos);
        CHECK(server.drivers().output_checkpoint_pending(sid));
        CHECK(!server.store().failed());
        const auto source_refused = drivers::whole_session_record(server.store(), sid);
        CHECK(source_refused && source_refused->value == source_before->value);
        pump();
        const auto replica_refused = sync::whole_transcript_record(window, sid);
        CHECK(replica_refused && replica_refused->value == replica_before->value);

        server.store().set_max_payload_for_test(0x7FFFFFFFu);
        pump();
        // The retry commits the exact sealed output to the source and then publishes it.
        const auto source_after = drivers::whole_session_record(server.store(), sid);
        drivers::SessionSnapshot saved;
        CHECK(source_after && drivers::decode_session_record(store::ByteSpan(source_after->value), saved).is_ok());
        CHECK(sync::read_session_transcript(window, numeric_sid, replica_turn, entries));
        CHECK(replica_turn == turn && saved.open_turn == turn);
        using DriverKind = drivers::SessionSnapshot::TranscriptItem::Kind;
        CHECK(std::count_if(entries.begin(), entries.end(), [&](const auto& entry) {
            return entry.turn_id == turn && entry.kind == sync::SyncedTranscriptKind::Ai && entry.text == reply;
        }) == 1);
        CHECK(std::count_if(entries.begin(), entries.end(), [&](const auto& entry) {
            return entry.turn_id == turn && entry.kind == sync::SyncedTranscriptKind::Ai &&
                   entry.text == reply && entry.sealed;
        }) == 1);
        CHECK(std::count_if(saved.transcript.begin(), saved.transcript.end(), [&](const auto& entry) {
            return entry.turn == turn && entry.kind == DriverKind::AiText && entry.text == reply;
        }) == 1);
        CHECK(std::count_if(entries.begin(), entries.end(), [&](const auto& entry) {
            return entry.turn_id == turn && entry.kind == sync::SyncedTranscriptKind::Tool;
        }) == (tool ? 1 : 0));
        CHECK(std::count_if(saved.transcript.begin(), saved.transcript.end(), [&](const auto& entry) {
            return entry.turn == turn && entry.kind == DriverKind::Tool;
        }) == (tool ? 1 : 0));
    }
}

// Row 3.9: the only count limit in nexus is 1,024 child agents. The server took at most 64 queued session
// creations and refused the 65th ("session creation queue is full"); v1 has no such queue bound. 100 queued
// creations from one window, before the server drains any, are all accepted.
void test_session_create_queue_has_no_count() {
    const ScopedUniqueTempDir dir("nexus_session_create_no_cap");
    std::filesystem::create_directories(dir.path / "nexus-config");
    std::ofstream(dir.path / "nexus-config/accounts.json")
        << R"({"version":3,"owner":"fixture","accounts":[{"name":"test-account","provider":"claude","billing":"subscription"}]})";
    std::ofstream(dir.path / "nexus-config/ais.json")
        << R"({"version":2,"ais":[{"name":"alpha","accounts":["test-account"],"admin":true}]})";
    drivers::MockProcessHost host;
    bus::ManualClock clock(1000u);
    engine::EngineConfig cfg;
    cfg.state_dir = dir.path.string();
    cfg.clock_override = &clock;
    cfg.driver_process_host_override = &host;
    cfg.local_roster_window = true;
    sync::MemoryChannelPair link;
    engine::UnifiedServerEngine server(cfg);
    const auto opened = server.open();
    CHECK(opened.ok());
    if (!opened.ok()) return;
    const auto primary = server.store().get("roster", "primary:alpha");
    CHECK(primary.has_value());
    if (!primary) return;
    drivers::SessionConfig driver;
    driver.session_id = std::string(primary->value.begin(), primary->value.end());
    driver.ai_name = "alpha";
    driver.account = "test-account";
    driver.harness = drivers::Harness::Mock;
    driver.binary = "/bin/mock";
    driver.project_dir = dir.path.string();
    CHECK(server.drivers().create_or_update_session(driver).is_ok());
    CHECK(server.start_sync_channel(link.server_side()).ok());
    engine::UnifiedWindowEngine window(cfg);
    CHECK(window.open(&link.window_side()).ok());
    auto* replica = window.window_sync();
    CHECK(replica != nullptr);
    if (!replica) return;
    const auto pump = [&] {
        for (int i = 0; i < 8; ++i) {
            CHECK(replica->tick().is_ok());
            server.pump_sync();
        }
    };
    pump();
    CHECK(replica->ready());

    constexpr int kCreates = 100;
    std::vector<std::uint64_t> seqs(kCreates, 0);
    for (auto& seq : seqs) CHECK(window.create_session_for_ai("alpha", &seq).is_ok());
    pump();
    int accepted = 0;
    for (const auto seq : seqs) {
        const auto result = replica->take_command_result(seq);
        if (result && result->accepted) ++accepted;
    }
    CHECK(accepted == kCreates);
    const std::size_t queued = server.store().list("session_create_outbox").size();
    const std::size_t done = server.store().list("roster", "created:").size() +
                             server.store().list("roster", "failed:").size();
    CHECK(queued + done == static_cast<std::size_t>(kCreates));
}

}  // namespace

int main() {
    test_l3a_window_prompt_failure_and_no_replay();
    test_lost_acks_with_queued_prompts_driver_error_and_roster_change();
    test_refused_driver_transcript_commit_stays_off_sync();
    test_session_create_queue_has_no_count();
    if (g_failed != 0) {
        std::fprintf(stderr, "app_engine_window_sync_l3a_test: %d/%d FAILED\n", g_failed, g_checks);
        return 1;
    }
    std::printf("app_engine_window_sync_l3a_test: %d/%d passed\n", g_checks, g_checks);
    return 0;
}
