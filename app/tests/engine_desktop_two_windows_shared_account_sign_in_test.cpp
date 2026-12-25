#include "desktop_test_harness.h"

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {

using namespace nexus::app;
namespace ci = nexus::core::interface;
namespace test = nexus::app::test;

constexpr char kAlphaTurn1Prompt[] = "Alpha Turn 1 from Window A: hits NoCredential on acct-shared.";
constexpr char kAlphaTurn1Partial[] = "Alpha Turn 1 partial ";
constexpr char kAlphaTurn2Prompt[] = "Alpha Turn 2 queued from Window A while sign-in held.";
constexpr char kAlphaTurn2Partial[] = "Alpha Turn 2 resumed after shared sign-in ";
constexpr char kAlphaTurn2Suffix[] = "cleanly.";
constexpr char kAlphaTurn2Full[] = "Alpha Turn 2 resumed after shared sign-in cleanly.";

constexpr char kBetaTurn1Prompt[] = "Beta Turn 1 from Window B: hits NoCredential on acct-shared.";
constexpr char kBetaTurn1Partial[] = "Beta Turn 1 partial ";
constexpr char kBetaTurn2Prompt[] = "Beta Turn 2 queued from Window B while sign-in held.";
constexpr char kBetaTurn2Partial[] = "Beta Turn 2 resumed after shared sign-in ";
constexpr char kBetaTurn2Suffix[] = "cleanly.";
constexpr char kBetaTurn2Full[] = "Beta Turn 2 resumed after shared sign-in cleanly.";

std::string make_mock_text(std::uint64_t turn, std::string delta) {
    drivers::proto::Text txt;
    txt.turn = turn;
    txt.delta = std::move(delta);
    return drivers::proto::encode_driver_message(txt);
}

std::string make_mock_done(std::uint64_t turn) {
    drivers::proto::Done done;
    done.turn = turn;
    done.outcome = drivers::proto::Outcome::Ok;
    return drivers::proto::encode_driver_message(done);
}

std::string make_mock_no_cred(std::uint64_t turn, std::string cause) {
    drivers::proto::Error er;
    er.turn = turn;
    er.code = drivers::proto::ErrorCode::NoCredential;
    er.cause = std::move(cause);
    return drivers::proto::encode_driver_message(er);
}

sync::ServerOptions make_server_options() {
    sync::ServerOptions options;
    options.expose_kind = [](std::string_view kind) {
        return kind == "roster" || kind == sync::kKindSessionCursor ||
               kind == sync::kKindSessionStatus || kind == sync::kKindSessionTranscript ||
               kind == sync::kKindSessionPromptQueue || kind == sync::kKindSessionName;
    };
    return options;
}

std::size_t count_pending_outbox_rows(store::Store& st) {
    auto tx = st.begin();
    test::require(tx != nullptr, "begin on store succeeded");
    std::size_t count = 0;
    for (const auto& rec : tx->list(sync::kKindPromptOutbox)) {
        if (rec.key.rfind("__meta/", 0) != 0) ++count;
    }
    return count;
}

class WindowPeer {
public:
    explicit WindowPeer(const engine::EngineConfig& config) : window_(config) {}

    template <class Channel>
    void open(Channel& channel) {
        test::require(window_.open(&channel).ok(), "open UnifiedWindowEngine peer");
    }

    bool ready() {
        return window_.window_sync() && window_.window_sync()->ready();
    }

    void render_frame() {
        test::require(window_.render_surface_rgba("scripts/sprint/dashboard.star", "build_sprint_dashboard",
                                                  "", ++frame_, 640, 360, rgba_, 1.0f, nullptr, true).ok(),
                      "render window peer RGBA frame");
    }

    void verify_render_clean() {
        const auto frame = window_.shell().render_active_frame(++frame_, window_.window_sync());
        test::require(!frame.arena_overflow && !frame.locked && !frame.content_blanked &&
                          frame.node_count > 0u && frame.cmd_count > 0u,
                      "render_active_frame clean on window peer");
    }

    window::TabState tab(std::string_view title) const {
        for (const auto& t : window_.shell().tab_strip().tabs()) {
            if (t.group == window::TabGroup::Ai && t.title == title) return t;
        }
        throw std::runtime_error("configured AI tab did not appear: " + std::string(title));
    }

    template <class PumpFn>
    void select(const window::TabState& t, PumpFn&& pump_all) {
        test::require(window_.shell().select_tab(t.tab_id, 0).is_ok(), "select AI tab on window peer");
        pump_all();
        test::require(window_.shell().focused_composer_session() == t.session_id,
                      "selected AI tab composer owns focus on window peer");
    }

    template <class PumpFn>
    void type_and_submit(const window::TabState& t, std::string_view prompt, PumpFn&& pump_all) {
        ci::Input text;
        text.kind = ci::InputKind::text;
        text.text = std::string(prompt);
        window_.route_input(text);
        test::require(window_.shell().draft_for_session(t.session_id).text == prompt,
                      "typed text reached window peer draft");
        ci::Input enter;
        enter.kind = ci::InputKind::key_down;
        enter.key_sym = 13u;
        nexus::app::test::send_with_enter(window_, enter);
        pump_all();
        test::require(window_.shell().draft_for_session(t.session_id).text.empty(),
                      "accepted command cleared draft on window peer");
    }

    const window::SessionTranscript* transcript(std::uint64_t sid) const {
        return window_.shell().find_transcript_for_session(sid);
    }

    const sync::SessionStatusRecord* session_status(std::uint64_t sid) const {
        return window_.shell().session_status_for(sid);
    }

    std::optional<window::SessionStatusBanner> banner_for(std::uint64_t sid) const {
        return window_.shell().session_status_banner_for(sid);
    }

    sync::CursorLook cursor_look(std::uint64_t sid) {
        return window_.shell().cursor_for_session(sid).state().look;
    }

private:
    engine::UnifiedWindowEngine window_;
    std::vector<std::uint8_t> rgba_;
    std::uint64_t frame_ = 0;
};

struct TranscriptSnapshot {
    window::TranscriptEntryKind kind;
    bool closed = false;
    std::string text;
};

std::vector<TranscriptSnapshot> snapshot_transcript(const window::SessionTranscript* tx) {
    test::require(tx != nullptr && tx->streaming_text().empty(), "settled transcript exists");
    std::vector<TranscriptSnapshot> out;
    out.reserve(tx->committed_entries().size());
    for (const auto& entry : tx->committed_entries()) {
        out.push_back(TranscriptSnapshot{entry.kind, entry.closed, entry.text});
    }
    return out;
}

void verify_transcript_matches(const window::SessionTranscript* tx,
                               const std::vector<TranscriptSnapshot>& expected,
                               const char* label) {
    test::require(tx != nullptr && tx->streaming_text().empty(), label);
    const auto& entries = tx->committed_entries();
    test::require(entries.size() == expected.size(), label);
    for (std::size_t i = 0; i < expected.size(); ++i) {
        test::require(entries[i].kind == expected[i].kind &&
                          entries[i].closed == expected[i].closed &&
                          entries[i].text == expected[i].text,
                      label);
    }
}

void test_two_windows_shared_account_sign_in(const char* repo_root) {
    test::Scratch state("nexus-two-win-shsi");
    test::write_roster_fixtures(
        state.path,
        R"({"version":2,"ais":[{"name":"alpha","accounts":["acct-shared"],"admin":true},{"name":"beta","accounts":["acct-shared"],"admin":true}]})");
    test::write_fixture(
        state.path / "nexus-config" / "accounts.json",
        R"({"version":3,"owner":"pat","accounts":[{"name":"acct-shared","provider":"claude","billing":"subscription"}]})");

    unsigned alpha_t1_sends = 0;
    unsigned alpha_t2_sends = 0;
    unsigned beta_t1_sends = 0;
    unsigned beta_t2_sends = 0;

    test::PerSessionMockHost host([&](const std::string& seat, std::string_view line) -> std::vector<std::string> {
        if (seat == "alpha") {
            if (line.find(kAlphaTurn1Prompt) != std::string_view::npos) {
                ++alpha_t1_sends;
                return {make_mock_text(1, kAlphaTurn1Partial)};
            }
            if (line.find(kAlphaTurn2Prompt) != std::string_view::npos) {
                ++alpha_t2_sends;
                return {make_mock_text(2, kAlphaTurn2Partial)};
            }
        }
        if (seat == "beta") {
            if (line.find(kBetaTurn1Prompt) != std::string_view::npos) {
                ++beta_t1_sends;
                return {make_mock_text(1, kBetaTurn1Partial)};
            }
            if (line.find(kBetaTurn2Prompt) != std::string_view::npos) {
                ++beta_t2_sends;
                return {make_mock_text(2, kBetaTurn2Partial)};
            }
        }
        return {};
    });

    bus::ManualClock clock;
    engine::EngineConfig server_cfg;
    server_cfg.state_dir = state.path.string();
    server_cfg.game_dir = repo_root;
    server_cfg.day1_bridge_nova_clis = false;
    server_cfg.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b993";
    server_cfg.clock_override = &clock;
    server_cfg.driver_process_host_override = &host;
    server_cfg.local_roster_window = true;

    std::uint64_t alpha_id = 0;
    std::uint64_t beta_id = 0;
    std::vector<TranscriptSnapshot> alpha_settled;
    std::vector<TranscriptSnapshot> beta_settled;

    // Phases 1-3: Two simultaneous windows on alpha & beta sharing acct-shared.
    {
        engine::UnifiedServerEngine server(server_cfg);
        test::require(server.open().ok(), "open UnifiedServerEngine");

        engine::EngineConfig cfg_a = server_cfg;
        cfg_a.sync_client_id = "window-a";
        cfg_a.roster_selection_path = (state.path / "selection-a.bin").string();

        engine::EngineConfig cfg_b = server_cfg;
        cfg_b.sync_client_id = "window-b";
        cfg_b.roster_selection_path = (state.path / "selection-b.bin").string();

        sync::MemoryChannelPair link_a;
        test::require(server.start_sync_channel(link_a.server_side(), make_server_options()).ok(),
                      "start Window A sync channel");
        WindowPeer win_a(cfg_a);
        win_a.open(link_a.window_side());

        sync::MemoryChannelPair link_b;
        sync::ServerSync sync_b(server.store(), link_b.server_side(), make_server_options());
        sync_b.set_active_connection(2);
        sync_b.set_command_handler(sync::make_submit_prompt_command_handler(
            [](const sync::SyncCommand&, const sync::SubmitPromptRequest& req, store::Transaction& tx) {
                if (!tx.get(drivers::DriverSessionManager::kSessionKind, req.session_id)) {
                    return sync::Status::make(sync::Code::NotFound, "unknown session");
                }
                return sync::Status::ok();
            }));
        test::require(sync_b.start().is_ok(), "start Window B ServerSync");
        WindowPeer win_b(cfg_b);
        win_b.open(link_b.window_side());

        auto pump_all = [&](unsigned rounds = 8) {
            for (unsigned r = 0; r < rounds; ++r) {
                server.pump_sync();
                test::require(sync_b.tick().is_ok(), "tick Window B ServerSync");
                win_a.render_frame();
                win_b.render_frame();
            }
        };

        auto pump_until = [&](auto&& predicate, unsigned max_rounds = 48) {
            for (unsigned i = 0; i < max_rounds; ++i) {
                if (predicate()) return true;
                pump_all(2);
            }
            return predicate();
        };

        test::require(pump_until([&] { return win_a.ready() && win_b.ready(); }),
                      "both windows reached ready state");

        const auto alpha_a = win_a.tab("alpha");
        const auto beta_a = win_a.tab("beta");
        const auto alpha_b = win_b.tab("alpha");
        const auto beta_b = win_b.tab("beta");
        alpha_id = alpha_a.session_id;
        beta_id = beta_a.session_id;
        test::require(alpha_id != 0 && beta_id != 0 && alpha_id != beta_id &&
                          alpha_b.session_id == alpha_id && beta_b.session_id == beta_id,
                      "both windows resolved identical distinct alpha and beta session ids");
        const std::string alpha_sid = std::to_string(alpha_id);
        const std::string beta_sid = std::to_string(beta_id);

        // Switch both sessions to Harness::Mock so we can inject proto::Error{NoCredential} directly.
        for (const std::string& sid : {alpha_sid, beta_sid}) {
            const auto* snap = server.drivers().session(sid);
            test::require(snap != nullptr, "driver session exists");
            auto dcfg = snap->config;
            dcfg.harness = drivers::Harness::Mock;
            test::require(server.drivers().create_or_update_session(std::move(dcfg)).is_ok(),
                          "switch session harness to Mock");
        }

        // Phase 1: Window A views alpha, Window B views beta; clean baseline on both.
        win_a.select(alpha_a, [&] { pump_all(3); });
        win_b.select(beta_b, [&] { pump_all(3); });
        test::require(pump_until([&] {
                          const auto* sa = win_a.session_status(alpha_id);
                          const auto* sb = win_b.session_status(beta_id);
                          return (!sa || (!sa->sign_in_held && !sa->has_terminal_error)) &&
                                 (!sb || (!sb->sign_in_held && !sb->has_terminal_error)) &&
                                 win_a.cursor_look(alpha_id) == sync::CursorLook::Grey &&
                                 win_b.cursor_look(beta_id) == sync::CursorLook::Grey;
                      }),
                      "clean baseline state on both windows");
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        // Phase 2: alpha & beta (sharing acct-shared) each open Turn 1, queue follow-up Turn 2
        // behind the open turn, and hit NoCredential -> both enter sign_in_held + driver_down +
        // active SessionStatusBanner on BOTH windows with queued Turn 2 held cleanly (zero premature spawns).
        win_a.type_and_submit(alpha_a, kAlphaTurn1Prompt, [&] { pump_all(4); });
        test::require(pump_until([&] {
                          const auto* drv = server.drivers().session(alpha_sid);
                          const auto* ta = win_a.transcript(alpha_id);
                          return alpha_t1_sends == 1u && drv && drv->open_turn == 1 &&
                                 ta && test::is_visible_stream_prefix(ta->streaming_text(), kAlphaTurn1Partial);
                      }),
                      "alpha Turn 1 streamed on Window A");
        win_a.type_and_submit(alpha_a, kAlphaTurn2Prompt, [&] { pump_all(4); });
        test::require(pump_until([&] {
                          const auto* drv = server.drivers().session(alpha_sid);
                          return drv && drv->open_turn == 1 && drv->queue.size() == 1u &&
                                 drv->queue.front().post.text == kAlphaTurn2Prompt;
                      }),
                      "alpha Turn 2 queued cleanly behind open Turn 1");
        host.enqueue_stdout("alpha", make_mock_no_cred(1, "acct-shared token expired on alpha"));
        test::require(pump_until([&] {
                          const auto* drv = server.drivers().session(alpha_sid);
                          const auto* sa = win_a.session_status(alpha_id);
                          const auto* sb = win_b.session_status(alpha_id);
                          const auto ba = win_a.banner_for(alpha_id);
                          const auto bb = win_b.banner_for(alpha_id);
                          return drv && drv->open_turn == 0 && drv->sign_in_held && drv->driver_down &&
                                 drv->queue.size() == 1u &&
                                 sa && sa->sign_in_held && sa->driver_down &&
                                 sa->has_terminal_error && sa->error_code == "no_credential" &&
                                 sb && sb->sign_in_held && sb->driver_down &&
                                 sb->has_terminal_error && sb->error_code == "no_credential" &&
                                 ba.has_value() && ba->active && !ba->summary.empty() &&
                                 bb.has_value() && bb->active && !bb->summary.empty();
                      }),
                      "alpha entered sign_in_held + driver_down + has_terminal_error on BOTH windows");
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        win_b.type_and_submit(beta_b, kBetaTurn1Prompt, [&] { pump_all(4); });
        test::require(pump_until([&] {
                          const auto* drv = server.drivers().session(beta_sid);
                          const auto* tb = win_b.transcript(beta_id);
                          return beta_t1_sends == 1u && drv && drv->open_turn == 1 &&
                                 tb && test::is_visible_stream_prefix(tb->streaming_text(), kBetaTurn1Partial);
                      }),
                      "beta Turn 1 streamed on Window B");
        win_b.type_and_submit(beta_b, kBetaTurn2Prompt, [&] { pump_all(4); });
        test::require(pump_until([&] {
                          const auto* drv = server.drivers().session(beta_sid);
                          return drv && drv->open_turn == 1 && drv->queue.size() == 1u &&
                                 drv->queue.front().post.text == kBetaTurn2Prompt;
                      }),
                      "beta Turn 2 queued cleanly behind open Turn 1");
        host.enqueue_stdout("beta", make_mock_no_cred(1, "acct-shared token expired on beta"));
        test::require(pump_until([&] {
                          const auto* drv = server.drivers().session(beta_sid);
                          const auto* sa = win_a.session_status(beta_id);
                          const auto* sb = win_b.session_status(beta_id);
                          const auto ba = win_a.banner_for(beta_id);
                          const auto bb = win_b.banner_for(beta_id);
                          return drv && drv->open_turn == 0 && drv->sign_in_held && drv->driver_down &&
                                 drv->queue.size() == 1u &&
                                 sa && sa->sign_in_held && sa->driver_down &&
                                 sa->has_terminal_error && sa->error_code == "no_credential" &&
                                 sb && sb->sign_in_held && sb->driver_down &&
                                 sb->has_terminal_error && sb->error_code == "no_credential" &&
                                 ba.has_value() && ba->active && !ba->summary.empty() &&
                                 bb.has_value() && bb->active && !bb->summary.empty();
                      }),
                      "beta entered sign_in_held + driver_down + has_terminal_error on BOTH windows");
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        // Confirm both queued follow-up prompts stay held with zero premature spawns/dispatches.
        const std::size_t spawns_while_held = host.spawned_specs().size();
        pump_all(6);
        test::require(host.spawned_specs().size() == spawns_while_held &&
                          alpha_t2_sends == 0u && beta_t2_sends == 0u &&
                          count_pending_outbox_rows(server.store()) == 0u,
                      "zero premature spawns or dispatches while acct-shared is sign_in_held");
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        // Phase 3: clear_account_sign_in_hold("acct-shared") fans out resume_after_sign_in to BOTH alpha & beta!
        const auto resumed = server.drivers().clear_account_sign_in_hold("acct-shared", clock.now_ms());
        test::require(resumed.size() == 2u &&
                          ((resumed[0] == alpha_sid && resumed[1] == beta_sid) ||
                           (resumed[0] == beta_sid && resumed[1] == alpha_sid)),
                      "clear_account_sign_in_hold resumed BOTH alpha and beta on acct-shared");

        test::require(pump_until([&] {
                          const auto* da = server.drivers().session(alpha_sid);
                          const auto* db = server.drivers().session(beta_sid);
                          const auto* ta = win_a.transcript(alpha_id);
                          const auto* tb = win_b.transcript(beta_id);
                          return alpha_t2_sends == 1u && beta_t2_sends == 1u &&
                                 da && !da->sign_in_held && !da->driver_down && da->open_turn == 2 && da->queue.empty() &&
                                 db && !db->sign_in_held && !db->driver_down && db->open_turn == 2 && db->queue.empty() &&
                                 ta && test::is_visible_stream_prefix(ta->streaming_text(), kAlphaTurn2Partial) &&
                                 tb && test::is_visible_stream_prefix(tb->streaming_text(), kBetaTurn2Partial);
                      }, 64),
                      "both alpha and beta drained queued recovery turns after shared sign-in");
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        host.enqueue_stdout("alpha", make_mock_text(2, kAlphaTurn2Suffix));
        host.enqueue_stdout("alpha", make_mock_done(2));
        host.enqueue_stdout("beta", make_mock_text(2, kBetaTurn2Suffix));
        host.enqueue_stdout("beta", make_mock_done(2));

        test::require(pump_until([&] {
                          const auto* da = server.drivers().session(alpha_sid);
                          const auto* db = server.drivers().session(beta_sid);
                          const auto* sa_alpha = win_a.session_status(alpha_id);
                          const auto* sb_alpha = win_b.session_status(alpha_id);
                          const auto* sa_beta = win_a.session_status(beta_id);
                          const auto* sb_beta = win_b.session_status(beta_id);
                          const auto ba_alpha = win_a.banner_for(alpha_id);
                          const auto bb_alpha = win_b.banner_for(alpha_id);
                          const auto ba_beta = win_a.banner_for(beta_id);
                          const auto bb_beta = win_b.banner_for(beta_id);
                          const auto* ta_alpha = win_a.transcript(alpha_id);
                          const auto* tb_alpha = win_b.transcript(alpha_id);
                          const auto* ta_beta = win_a.transcript(beta_id);
                          const auto* tb_beta = win_b.transcript(beta_id);
                          return da && da->open_turn == 0 && da->next_turn == 3 && da->queue.empty() &&
                                 db && db->open_turn == 0 && db->next_turn == 3 && db->queue.empty() &&
                                 sa_alpha && !sa_alpha->sign_in_held && !sa_alpha->driver_down && !sa_alpha->has_terminal_error &&
                                 sb_alpha && !sb_alpha->sign_in_held && !sb_alpha->driver_down && !sb_alpha->has_terminal_error &&
                                 sa_beta && !sa_beta->sign_in_held && !sa_beta->driver_down && !sa_beta->has_terminal_error &&
                                 sb_beta && !sb_beta->sign_in_held && !sb_beta->driver_down && !sb_beta->has_terminal_error &&
                                 (!ba_alpha.has_value() || !ba_alpha->active) &&
                                 (!bb_alpha.has_value() || !bb_alpha->active) &&
                                 (!ba_beta.has_value() || !ba_beta->active) &&
                                 (!bb_beta.has_value() || !bb_beta->active) &&
                                 win_a.cursor_look(alpha_id) == sync::CursorLook::Grey &&
                                 win_b.cursor_look(alpha_id) == sync::CursorLook::Grey &&
                                 win_a.cursor_look(beta_id) == sync::CursorLook::Grey &&
                                 win_b.cursor_look(beta_id) == sync::CursorLook::Grey &&
                                 ta_alpha && ta_alpha->streaming_text().empty() &&
                                 tb_alpha && tb_alpha->streaming_text().empty() &&
                                 ta_beta && ta_beta->streaming_text().empty() &&
                                 tb_beta && tb_beta->streaming_text().empty() &&
                                 !ta_alpha->committed_entries().empty() &&
                                 ta_alpha->committed_entries().back().text == kAlphaTurn2Full &&
                                 !tb_beta->committed_entries().empty() &&
                                 tb_beta->committed_entries().back().text == kBetaTurn2Full &&
                                 ta_alpha->committed_entries().size() == tb_alpha->committed_entries().size() &&
                                 ta_beta->committed_entries().size() == tb_beta->committed_entries().size();
                      }, 64),
                      "BOTH alpha and beta cleared sign-in banners and settled identically across BOTH windows");

        alpha_settled = snapshot_transcript(win_a.transcript(alpha_id));
        beta_settled = snapshot_transcript(win_b.transcript(beta_id));
        verify_transcript_matches(win_b.transcript(alpha_id), alpha_settled,
                                  "Window B alpha transcript matches Window A verbatim");
        verify_transcript_matches(win_a.transcript(beta_id), beta_settled,
                                  "Window A beta transcript matches Window B verbatim");
        test::require(alpha_t1_sends == 1u && alpha_t2_sends == 1u &&
                          beta_t1_sends == 1u && beta_t2_sends == 1u &&
                          count_pending_outbox_rows(server.store()) == 0u,
                      "exact single delivery per turn and zero pending outbox rows");
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        for (const std::string& sid : {alpha_sid, beta_sid}) {
            const auto* snap = server.drivers().session(sid);
            test::require(snap != nullptr, "session exists before reopen");
            auto dcfg = snap->config;
            dcfg.harness = drivers::Harness::Claude;
            test::require(server.drivers().create_or_update_session(std::move(dcfg)).is_ok(),
                          "restore Claude harness before reopen");
        }

        sync_b.stop();
        server.stop_sync_channel();
    }

    // Phase 4: Full server + both-window reopen preserves all settled entries & cleared state verbatim with zero spawns/replay.
    {
        const std::size_t spawns_before_reopen = host.spawned_specs().size();
        engine::UnifiedServerEngine server(server_cfg);
        test::require(server.open().ok(), "reopen UnifiedServerEngine");

        engine::EngineConfig cfg_a = server_cfg;
        cfg_a.sync_client_id = "window-a";
        cfg_a.roster_selection_path = (state.path / "selection-a.bin").string();

        engine::EngineConfig cfg_b = server_cfg;
        cfg_b.sync_client_id = "window-b";
        cfg_b.roster_selection_path = (state.path / "selection-b.bin").string();

        sync::MemoryChannelPair link_a;
        test::require(server.start_sync_channel(link_a.server_side(), make_server_options()).ok(),
                      "start reopened Window A sync channel");
        WindowPeer win_a(cfg_a);
        win_a.open(link_a.window_side());

        sync::MemoryChannelPair link_b;
        sync::ServerSync sync_b(server.store(), link_b.server_side(), make_server_options());
        sync_b.set_active_connection(2);
        sync_b.set_command_handler(sync::make_submit_prompt_command_handler(
            [](const sync::SyncCommand&, const sync::SubmitPromptRequest& req, store::Transaction& tx) {
                if (!tx.get(drivers::DriverSessionManager::kSessionKind, req.session_id)) {
                    return sync::Status::make(sync::Code::NotFound, "unknown session");
                }
                return sync::Status::ok();
            }));
        test::require(sync_b.start().is_ok(), "start reopened Window B ServerSync");
        WindowPeer win_b(cfg_b);
        win_b.open(link_b.window_side());

        auto pump_all = [&](unsigned rounds = 8) {
            for (unsigned r = 0; r < rounds; ++r) {
                server.pump_sync();
                test::require(sync_b.tick().is_ok(), "tick reopened Window B ServerSync");
                win_a.render_frame();
                win_b.render_frame();
            }
        };

        auto pump_until = [&](auto&& predicate, unsigned max_rounds = 48) {
            for (unsigned i = 0; i < max_rounds; ++i) {
                if (predicate()) return true;
                pump_all(2);
            }
            return predicate();
        };

        test::require(pump_until([&] { return win_a.ready() && win_b.ready(); }),
                      "both reopened windows reached ready state");

        const auto alpha_a = win_a.tab("alpha");
        const auto beta_a = win_a.tab("beta");
        const auto alpha_b = win_b.tab("alpha");
        const auto beta_b = win_b.tab("beta");
        test::require(alpha_a.session_id == alpha_id && alpha_b.session_id == alpha_id &&
                          beta_a.session_id == beta_id && beta_b.session_id == beta_id,
                      "reopened windows preserved both alpha and beta session ids");

        win_a.select(alpha_a, [&] { pump_all(3); });
        win_b.select(beta_b, [&] { pump_all(3); });

        test::require(pump_until([&] {
                          const auto* ta_alpha = win_a.transcript(alpha_id);
                          const auto* tb_alpha = win_b.transcript(alpha_id);
                          const auto* ta_beta = win_a.transcript(beta_id);
                          const auto* tb_beta = win_b.transcript(beta_id);
                          return ta_alpha && ta_alpha->committed_entries().size() == alpha_settled.size() &&
                                 tb_alpha && tb_alpha->committed_entries().size() == alpha_settled.size() &&
                                 ta_beta && ta_beta->committed_entries().size() == beta_settled.size() &&
                                 tb_beta && tb_beta->committed_entries().size() == beta_settled.size();
                      }),
                      "both reopened windows loaded full alpha and beta transcripts");

        verify_transcript_matches(win_a.transcript(alpha_id), alpha_settled,
                                  "reopened Window A alpha transcript matches verbatim");
        verify_transcript_matches(win_b.transcript(alpha_id), alpha_settled,
                                  "reopened Window B alpha transcript matches verbatim");
        verify_transcript_matches(win_a.transcript(beta_id), beta_settled,
                                  "reopened Window A beta transcript matches verbatim");
        verify_transcript_matches(win_b.transcript(beta_id), beta_settled,
                                  "reopened Window B beta transcript matches verbatim");

        const auto* sa_alpha = win_a.session_status(alpha_id);
        const auto* sb_alpha = win_b.session_status(alpha_id);
        const auto* sa_beta = win_a.session_status(beta_id);
        const auto* sb_beta = win_b.session_status(beta_id);
        test::require(sa_alpha && !sa_alpha->sign_in_held && !sa_alpha->has_terminal_error &&
                          sb_alpha && !sb_alpha->sign_in_held && !sb_alpha->has_terminal_error &&
                          sa_beta && !sa_beta->sign_in_held && !sa_beta->has_terminal_error &&
                          sb_beta && !sb_beta->sign_in_held && !sb_beta->has_terminal_error,
                      "reopened windows preserved cleared sign_in_held and error state on both AIs");
        test::require(host.spawned_specs().size() == spawns_before_reopen &&
                          alpha_t1_sends == 1u && alpha_t2_sends == 1u &&
                          beta_t1_sends == 1u && beta_t2_sends == 1u &&
                          count_pending_outbox_rows(server.store()) == 0u,
                      "zero driver spawns or prompt replay across reopen");
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        sync_b.stop();
        server.stop_sync_channel();
    }
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::cerr << "usage: app_engine_desktop_two_windows_shared_account_sign_in_test <repo_root>\n";
        return 2;
    }
    try {
        test_two_windows_shared_account_sign_in(argv[1]);
        std::cout << "app_engine_desktop_two_windows_shared_account_sign_in_test: PASS\n";
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "app_engine_desktop_two_windows_shared_account_sign_in_test: FAIL: " << e.what() << "\n";
        return 1;
    }
}
