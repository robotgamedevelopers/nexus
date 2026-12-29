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

constexpr char kAlphaTurn1Prompt[] = "Alpha Turn 1 from Window A: hits UsageLimit on acct-a.";
constexpr char kAlphaTurn1Partial[] = "Alpha on acct-a streaming before UsageLimit ";

constexpr char kBetaTurn1Prompt[] = "Beta Turn 1 from Window B: unaffected on acct-b.";
constexpr char kBetaTurn1Partial[] = "Beta on acct-b streaming cleanly ";
constexpr char kBetaTurn1Suffix[] = "and settled.";
constexpr char kBetaTurn1Full[] = "Beta on acct-b streaming cleanly and settled.";

constexpr char kAlphaWakeReply[] = "Alpha automated wake settled after acct-a resetsAt.";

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

void test_two_windows_account_isolation(const char* repo_root) {
    test::Scratch state("nexus-two-win-acct-iso");
    test::write_roster_fixtures(
        state.path,
        R"({"version":2,"ais":[{"name":"alpha","accounts":["acct-a"],"admin":true},{"name":"beta","accounts":["acct-b"],"admin":true}]})");
    test::write_fixture(
        state.path / "nexus-config" / "accounts.json",
        R"({"version":3,"owner":"pat","accounts":[{"name":"acct-a","provider":"claude","billing":"subscription"},{"name":"acct-b","provider":"claude","billing":"subscription"}]})");

    unsigned alpha_t1_sends = 0;
    unsigned alpha_wake_sends = 0;
    unsigned beta_t1_sends = 0;

    test::PerSessionMockHost host([&](const std::string& seat, std::string_view line) -> std::vector<std::string> {
        // What a limit cut comes back as itself (app/drivers/limit_moves.cpp), here where v1 said to go on.
        const bool goes_on = line.find("Continue the unfinished request below") != std::string_view::npos;
        if (seat == "alpha") {
            if (!goes_on && line.find(kAlphaTurn1Prompt) != std::string_view::npos) {
                ++alpha_t1_sends;
                return {
                    R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"2wa-a1"}}})",
                    test::make_text_delta(kAlphaTurn1Partial),
                };
            }
            if (goes_on) {
                ++alpha_wake_sends;
                return {
                    R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"2wa-wake"}}})",
                    test::make_text_delta(kAlphaWakeReply),
                    R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"content_block_stop","index":0}})",
                    R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_stop"}})",
                    std::string(R"({"type":"result","subtype":"success","is_error":false,"result":")") +
                        kAlphaWakeReply + R"("})",
                };
            }
        }
        if (seat == "beta") {
            if (!goes_on && line.find(kBetaTurn1Prompt) != std::string_view::npos) {
                ++beta_t1_sends;
                return {
                    R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"2wa-b1"}}})",
                    test::make_text_delta(kBetaTurn1Partial),
                };
            }
        }
        return {};
    });

    constexpr std::uint64_t kStartSec = 1'700'000'000ULL;
    constexpr std::uint64_t kResetSec = kStartSec + 300ULL;
    bus::ManualClock clock(kStartSec * 1000ULL);

    engine::EngineConfig server_cfg;
    server_cfg.state_dir = state.path.string();
    server_cfg.game_dir = repo_root;
    server_cfg.day1_bridge_nova_clis = false;
    server_cfg.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b991";
    server_cfg.clock_override = &clock;
    server_cfg.driver_process_host_override = &host;
    server_cfg.local_roster_window = true;

    std::uint64_t alpha_id = 0;
    std::uint64_t beta_id = 0;
    std::vector<TranscriptSnapshot> alpha_settled;
    std::vector<TranscriptSnapshot> beta_settled;

    // Phases 1-4 (pre-reopen): Two simultaneous windows on distinct accounts (alpha/acct-a, beta/acct-b).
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

        // Phase 1: Window A views alpha, Window B views beta; clean baseline on both.
        win_a.select(alpha_a, [&] { pump_all(3); });
        win_b.select(beta_b, [&] { pump_all(3); });
        test::require(pump_until([&] {
                          const auto* sa_alpha = win_a.session_status(alpha_id);
                          const auto* sb_beta = win_b.session_status(beta_id);
                          return (!sa_alpha || (!sa_alpha->credits_out && !sa_alpha->has_terminal_error)) &&
                                 (!sb_beta || (!sb_beta->credits_out && !sb_beta->has_terminal_error)) &&
                                 win_a.cursor_look(alpha_id) == sync::CursorLook::Grey &&
                                 win_b.cursor_look(beta_id) == sync::CursorLook::Grey;
                      }),
                      "clean baseline state on both windows");
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        // Phase 2: Window A submits Turn 1 on alpha (acct-a) and injects rate_limit_event rejected.
        win_a.type_and_submit(alpha_a, kAlphaTurn1Prompt, [&] { pump_all(4); });
        test::require(pump_until([&] {
                          const auto* drv = server.drivers().session(alpha_sid);
                          const auto* ta = win_a.transcript(alpha_id);
                          return alpha_t1_sends == 1u && drv && drv->open_turn == 1 &&
                                 ta && test::is_visible_stream_prefix(ta->streaming_text(), kAlphaTurn1Partial) &&
                                 win_a.cursor_look(alpha_id) == sync::CursorLook::Pulse;
                      }),
                      "Window A observed alpha Turn 1 streaming");
        win_a.verify_render_clean();

        host.enqueue_stdout(
            "alpha",
            std::string(R"({"type":"rate_limit_event","rate_limit_info":{"status":"rejected","rateLimitType":"five_hour","resetsAt":)") +
                std::to_string(kResetSec) + R"(,"message":"Usage limit reached on acct-a"}})");
        host.enqueue_stdout("alpha", R"({"type":"result","subtype":"error_during_execution","is_error":true})");
        test::require(pump_until([&] {
                          const auto* drv = server.drivers().session(alpha_sid);
                          const auto* sa = win_a.session_status(alpha_id);
                          const auto* sb = win_b.session_status(alpha_id);
                          const auto ba = win_a.banner_for(alpha_id);
                          const auto bb = win_b.banner_for(alpha_id);
                          return drv && drv->open_turn == 0 && drv->credits.out() && drv->driver_down &&
                                 sa && sa->credits_out && sa->driver_down && sa->has_terminal_error &&
                                 sb && sb->credits_out && sb->driver_down && sb->has_terminal_error &&
                                 ba.has_value() && ba->active && !ba->summary.empty() &&
                                 bb.has_value() && bb->active && !bb->summary.empty() &&
                                 win_a.cursor_look(alpha_id) != sync::CursorLook::Pulse;
                      }),
                      "alpha entered credits_out + driver_down + has_terminal_error with active banner");
        test::require(count_pending_outbox_rows(server.store()) == 0u,
                      "zero pending outbox rows after alpha UsageLimit");
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        // Phase 3: While alpha (acct-a) is credits-out, Window B submits Turn 1 on beta (acct-b).
        win_b.type_and_submit(beta_b, kBetaTurn1Prompt, [&] { pump_all(4); });
        test::require(pump_until([&] {
                          const auto* drv = server.drivers().session(beta_sid);
                          const auto* tb = win_b.transcript(beta_id);
                          return beta_t1_sends == 1u && drv && drv->open_turn == 1 &&
                                 !drv->credits.out() && !drv->driver_down &&
                                 tb && test::is_visible_stream_prefix(tb->streaming_text(), kBetaTurn1Partial) &&
                                 win_b.cursor_look(beta_id) == sync::CursorLook::Pulse;
                      }),
                      "beta on acct-b spawned and streamed cleanly while alpha is credits-out");
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        test::enqueue_completion(host, "beta", kBetaTurn1Suffix, kBetaTurn1Full);
        test::require(pump_until([&] {
                          const auto* drv = server.drivers().session(beta_sid);
                          const auto* sb = win_b.session_status(beta_id);
                          const auto* sa_beta = win_a.session_status(beta_id);
                          const auto bb = win_b.banner_for(beta_id);
                          const auto ba_beta = win_a.banner_for(beta_id);
                          const auto* tb = win_b.transcript(beta_id);
                          return drv && drv->open_turn == 0 && drv->next_turn == 2 &&
                                 !drv->credits.out() && !drv->driver_down &&
                                 sb && !sb->credits_out && !sb->has_terminal_error && !sb->driver_down &&
                                 sa_beta && !sa_beta->credits_out && !sa_beta->has_terminal_error &&
                                 (!bb.has_value() || !bb->active) &&
                                 (!ba_beta.has_value() || !ba_beta->active) &&
                                 win_b.cursor_look(beta_id) == sync::CursorLook::Grey &&
                                 tb && tb->streaming_text().empty() &&
                                 tb->committed_entries().size() == 2u &&
                                 tb->committed_entries()[0].text == kBetaTurn1Prompt &&
                                 tb->committed_entries()[1].text == kBetaTurn1Full;
                      }),
                      "beta settled cleanly with 2 entries and zero credits/error bleed");
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        // Cross-check both tabs on both windows to verify zero cross-account credits-out/error bleed.
        win_a.select(beta_a, [&] { pump_all(3); });
        win_b.select(alpha_b, [&] { pump_all(3); });
        {
            const auto* a_on_beta = win_a.session_status(beta_id);
            const auto* b_on_alpha = win_b.session_status(alpha_id);
            const auto ba_beta = win_a.banner_for(beta_id);
            const auto bb_alpha = win_b.banner_for(alpha_id);
            const auto* ta_beta = win_a.transcript(beta_id);
            test::require(a_on_beta && !a_on_beta->credits_out && !a_on_beta->has_terminal_error &&
                              (!ba_beta.has_value() || !ba_beta->active) &&
                              ta_beta && ta_beta->committed_entries().size() == 2u &&
                              ta_beta->committed_entries()[1].text == kBetaTurn1Full,
                          "Window A viewing beta sees clean settled beta with zero credits-out bleed");
            test::require(b_on_alpha && b_on_alpha->credits_out && b_on_alpha->driver_down &&
                              b_on_alpha->has_terminal_error &&
                              bb_alpha.has_value() && bb_alpha->active && !bb_alpha->summary.empty(),
                          "Window B viewing alpha sees alpha still credits-out with active banner");
        }
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        // Return windows to their primary tabs.
        win_a.select(alpha_a, [&] { pump_all(3); });
        win_b.select(beta_b, [&] { pump_all(3); });

        // Phase 4: Advance ManualClock past resetsAt (+305s) + check_reset_auto_wakes -> alpha recovers on BOTH windows.
        clock.advance(305'000ULL);
        test::require(clock.now_ms() > kResetSec * 1000ULL, "clock advanced past resetsAt");
        server.drivers().check_reset_auto_wakes(clock.now_ms());
        test::require(pump_until([&] {
                          const auto* drv_a = server.drivers().session(alpha_sid);
                          const auto* drv_b = server.drivers().session(beta_sid);
                          const auto* sa_alpha = win_a.session_status(alpha_id);
                          const auto* sb_alpha = win_b.session_status(alpha_id);
                          const auto ba_alpha = win_a.banner_for(alpha_id);
                          const auto bb_alpha = win_b.banner_for(alpha_id);
                          const auto* ta_alpha = win_a.transcript(alpha_id);
                          const auto* tb_alpha = win_b.transcript(alpha_id);
                          return alpha_wake_sends == 1u &&
                                 drv_a && drv_a->open_turn == 0 && !drv_a->credits.out() && !drv_a->driver_down &&
                                 drv_b && drv_b->open_turn == 0 && !drv_b->credits.out() && !drv_b->driver_down &&
                                 sa_alpha && !sa_alpha->credits_out && !sa_alpha->driver_down && !sa_alpha->has_terminal_error &&
                                 sb_alpha && !sb_alpha->credits_out && !sb_alpha->driver_down && !sb_alpha->has_terminal_error &&
                                 (!ba_alpha.has_value() || !ba_alpha->active) &&
                                 (!bb_alpha.has_value() || !bb_alpha->active) &&
                                 win_a.cursor_look(alpha_id) == sync::CursorLook::Grey &&
                                 win_b.cursor_look(alpha_id) == sync::CursorLook::Grey &&
                                 ta_alpha && ta_alpha->streaming_text().empty() &&
                                 tb_alpha && tb_alpha->streaming_text().empty() &&
                                 ta_alpha->committed_entries().size() >= 3u &&
                                 ta_alpha->committed_entries().back().text == kAlphaWakeReply &&
                                 tb_alpha->committed_entries().size() == ta_alpha->committed_entries().size();
                      }, 64),
                      "alpha recovered cleanly past resetsAt and cleared credits-out banner on BOTH windows");

        alpha_settled = snapshot_transcript(win_a.transcript(alpha_id));
        beta_settled = snapshot_transcript(win_b.transcript(beta_id));
        verify_transcript_matches(win_b.transcript(alpha_id), alpha_settled,
                                  "Window B alpha transcript matches Window A verbatim");
        verify_transcript_matches(win_a.transcript(beta_id), beta_settled,
                                  "Window A beta transcript matches Window B verbatim");
        test::require(alpha_t1_sends == 1u && alpha_wake_sends == 1u && beta_t1_sends == 1u &&
                          count_pending_outbox_rows(server.store()) == 0u,
                      "exact single delivery per turn and zero pending outbox rows");
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        sync_b.stop();
        server.stop_sync_channel();
    }

    // Reopen: full server + both-window reopen preserves all entries & cleared state verbatim with zero spawns/replay.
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
        test::require(sa_alpha && !sa_alpha->credits_out && !sa_alpha->has_terminal_error &&
                          sb_alpha && !sb_alpha->credits_out && !sb_alpha->has_terminal_error &&
                          sa_beta && !sa_beta->credits_out && !sa_beta->has_terminal_error &&
                          sb_beta && !sb_beta->credits_out && !sb_beta->has_terminal_error,
                      "reopened windows preserved cleared credits_out and error state on both AIs");
        test::require(host.spawned_specs().size() == spawns_before_reopen &&
                          alpha_t1_sends == 1u && alpha_wake_sends == 1u && beta_t1_sends == 1u &&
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
        std::cerr << "usage: app_engine_desktop_two_windows_account_isolation_test <repo_root>\n";
        return 2;
    }
    try {
        test_two_windows_account_isolation(argv[1]);
        std::cout << "app_engine_desktop_two_windows_account_isolation_test: PASS\n";
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "app_engine_desktop_two_windows_account_isolation_test: FAIL: " << e.what() << "\n";
        return 1;
    }
}
