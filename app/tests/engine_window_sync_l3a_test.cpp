#include "app/engine/engine.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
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
    CHECK(eng.vault().create_seat_identity("alpha", "alpha", vault::Owner::glenn, id, /*is_admin=*/true, /*is_server=*/false).ok());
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

    // (b3) Restart driver, emit proto::Error{NoCredential} -> sign_in_held=true; submitting while
    // sign_in_held must fail dispatch once, surface dispatch_failed, and never loop.
    CHECK(eng.drivers().start_driver(scfg.session_id).is_ok());
    CHECK(eng.drivers().submit_prompt(scfg.session_id, "auth check", nullptr, false, manual_clock.now_ms()).is_ok());
    {
        drivers::proto::Error no_cred;
        no_cred.turn = eng.drivers().session(scfg.session_id)->open_turn;
        no_cred.code = drivers::proto::ErrorCode::NoCredential;
        no_cred.cause = "sign in required";
        mock_host.enqueue_stdout_all(drivers::proto::encode_driver_message(no_cred));
        (void)eng.tick_bus();
    }
    const auto* held_snap = eng.drivers().session(scfg.session_id);
    CHECK(held_snap != nullptr && held_snap->sign_in_held && held_snap->driver_down);

    CHECK(win.send_command(sync::kCmdSessionSubmitPrompt,
                           sync::encode_submit_prompt_payload({scfg.session_id, "while sign_in_held"}))
              .is_ok());
    pump_all(eng, win, shell);
    auto acks3 = win.take_command_results();
    CHECK(acks3.size() == 1u && acks3[0].accepted);
    CHECK(drain_and_project(false, "", "") == 1u);
    CHECK(drain_and_project(false, "", "") == 0u);  // Never loops!
    pump_all(eng, win, shell);
    const auto* wst_disp = shell.session_status_for(alpha_sid);
    CHECK(wst_disp != nullptr && wst_disp->has_terminal_error && wst_disp->error_code == "dispatch_failed");
}

}  // namespace

int main() {
    test_l3a_window_prompt_failure_and_no_replay();
    if (g_failed != 0) {
        std::fprintf(stderr, "app_engine_window_sync_l3a_test: %d/%d FAILED\n", g_failed, g_checks);
        return 1;
    }
    std::printf("app_engine_window_sync_l3a_test: %d/%d passed\n", g_checks, g_checks);
    return 0;
}
