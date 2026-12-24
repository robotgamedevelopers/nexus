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

constexpr char kAlphaTurn1Prompt[] = "Alpha Turn 1 from Window A: triggers acct-shared UsageLimit.";
constexpr char kAlphaTurn1Partial[] = "Alpha Turn 1 partial before shared UsageLimit ";

constexpr char kBetaTurn1Prompt[] = "Beta Turn 1 from Window B: shares acct-shared with alpha.";
constexpr char kBetaTurn1Partial[] = "Beta Turn 1 partial before shared UsageLimit ";

constexpr char kBetaQueuedPrompt[] = "Beta queued prompt from Window B held until acct-shared reset.";
constexpr char kBetaQueuedPartial[] = "Beta queued prompt drained after shared reset ";
constexpr char kBetaQueuedSuffix[] = "cleanly.";
constexpr char kBetaQueuedFull[] = "Beta queued prompt drained after shared reset cleanly.";

constexpr char kAlphaTurn2Prompt[] = "Alpha Turn 2 from Window A: post-reset recovery check.";
constexpr char kAlphaTurn2Partial[] = "Alpha Turn 2 recovered ";
constexpr char kAlphaTurn2Suffix[] = "cleanly.";
constexpr char kAlphaTurn2Full[] = "Alpha Turn 2 recovered cleanly.";

constexpr char kAlphaWakeReply[] = "Alpha auto-wake settled after acct-shared reset.";
constexpr char kBetaKeptPrompt[] = "Kept while the credits were out.";
constexpr char kBetaKeptReply[] = "Beta answered the kept prompt.";
constexpr char kBetaWakeReply[] = "Beta auto-wake settled after acct-shared reset.";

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
        window_.route_input(enter);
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

void run_two_windows_shared_account_credits_test(const char* repo_root) {
    test::Scratch state("nexus-2w-shcred");
    test::write_roster_fixtures(
        state.path,
        R"({"version":2,"ais":[)"
        R"({"name":"alpha","accounts":["acct-shared"],"admin":true},)"
        R"({"name":"beta","accounts":["acct-shared"],"admin":true})"
        R"(]})");
    test::write_fixture(
        state.path / "nexus-config" / "accounts.json",
        R"({"version":3,"owner":"pat","accounts":[{"name":"acct-shared","provider":"claude","billing":"subscription"}]})");

    unsigned alpha_t1_sends = 0;
    unsigned alpha_wake_sends = 0;
    unsigned alpha_t2_sends = 0;
    unsigned beta_t1_sends = 0;
    unsigned beta_wake_sends = 0;
    unsigned beta_queued_sends = 0;
    unsigned beta_kept_sends = 0;

    test::PerSessionMockHost host([&](const std::string& seat, std::string_view line) -> std::vector<std::string> {
        if (seat == "alpha") {
            if (line.find(kAlphaTurn1Prompt) != std::string_view::npos) {
                ++alpha_t1_sends;
                return {
                    R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"2wsc-a1"}}})",
                    test::make_text_delta(kAlphaTurn1Partial),
                };
            }
            if (line.find("Credits have reset") != std::string_view::npos || line.find("Automated wake: account credits restored") != std::string_view::npos) {
                ++alpha_wake_sends;
                return {
                    R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"2wsc-aw"}}})",
                    test::make_text_delta(kAlphaWakeReply),
                    R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"content_block_stop","index":0}})",
                    R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_stop"}})",
                    std::string(R"({"type":"result","subtype":"success","is_error":false,"result":")") +
                        kAlphaWakeReply + R"("})",
                };
            }
            if (line.find(kAlphaTurn2Prompt) != std::string_view::npos) {
                ++alpha_t2_sends;
                return {
                    R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"2wsc-a2"}}})",
                    test::make_text_delta(kAlphaTurn2Partial),
                };
            }
        }
        if (seat == "beta") {
            if (line.find(kBetaTurn1Prompt) != std::string_view::npos) {
                ++beta_t1_sends;
                return {
                    R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"2wsc-b1"}}})",
                    test::make_text_delta(kBetaTurn1Partial),
                };
            }
            if (line.find("Credits have reset") != std::string_view::npos || line.find("Automated wake: account credits restored") != std::string_view::npos) {
                ++beta_wake_sends;
                return {
                    R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"2wsc-bw"}}})",
                    test::make_text_delta(kBetaWakeReply),
                    R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"content_block_stop","index":0}})",
                    R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_stop"}})",
                    std::string(R"({"type":"result","subtype":"success","is_error":false,"result":")") +
                        kBetaWakeReply + R"("})",
                };
            }
            if (line.find(kBetaKeptPrompt) != std::string_view::npos) {
                ++beta_kept_sends;
                return {
                    R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"2wsc-bk"}}})",
                    test::make_text_delta(kBetaKeptReply),
                    R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"content_block_stop","index":0}})",
                    R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_stop"}})",
                    std::string(R"({"type":"result","subtype":"success","is_error":false,"result":")") +
                        kBetaKeptReply + R"("})",
                };
            }
            if (line.find(kBetaQueuedPrompt) != std::string_view::npos) {
                ++beta_queued_sends;
                return {
                    R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"2wsc-bq"}}})",
                    test::make_text_delta(kBetaQueuedPartial),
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
    server_cfg.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b841";
    server_cfg.clock_override = &clock;
    server_cfg.driver_process_host_override = &host;
    server_cfg.local_roster_window = true;

    std::uint64_t alpha_id = 0;
    std::uint64_t beta_id = 0;
    std::vector<TranscriptSnapshot> alpha_settled;
    std::vector<TranscriptSnapshot> beta_settled;

    // Phases 1-3: Two simultaneous windows (Window A viewing alpha, Window B viewing beta),
    // both sharing acct-shared: shared UsageLimit holds both AIs + beta's queued prompt until
    // resetsAt, then ManualClock (+305s) + check_reset_auto_wakes recovers both cleanly.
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
        sync::MemoryChannelPair link_b;
        test::require(server.start_sync_channel(link_a.server_side(), make_server_options()).ok(),
                      "start server sync channel for Window A");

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

        WindowPeer win_a(cfg_a);
        WindowPeer win_b(cfg_b);
        win_a.open(link_a.window_side());
        win_b.open(link_b.window_side());

        auto pump_once = [&]() {
            (void)server.tick_bus();
            server.pump_sync();
            test::require(sync_b.tick().is_ok(), "tick Window B ServerSync");
            win_a.render_frame();
            win_b.render_frame();
            server.pump_sync();
            test::require(sync_b.tick().is_ok(), "tick Window B ServerSync");
            win_a.render_frame();
            win_b.render_frame();
        };
        auto pump_all = [&](unsigned steps = 4) {
            for (unsigned i = 0; i < steps; ++i) pump_once();
        };
        auto pump_until = [&](auto&& predicate, unsigned max_steps = 48) -> bool {
            for (unsigned i = 0; i < max_steps; ++i) {
                pump_once();
                if (predicate()) return true;
            }
            return predicate();
        };

        test::require(pump_until([&] { return win_a.ready() && win_b.ready(); }),
                      "both windows reached sync ready");

        const auto alpha_a = win_a.tab("alpha");
        const auto alpha_b = win_b.tab("alpha");
        const auto beta_a = win_a.tab("beta");
        const auto beta_b = win_b.tab("beta");
        test::require(alpha_a.session_id != 0 && alpha_a.session_id == alpha_b.session_id &&
                          beta_a.session_id != 0 && beta_a.session_id == beta_b.session_id &&
                          alpha_a.session_id != beta_a.session_id,
                      "both windows agree on distinct alpha and beta session identities");
        alpha_id = alpha_a.session_id;
        beta_id = beta_a.session_id;
        const std::string alpha_sid = std::to_string(alpha_id);
        const std::string beta_sid = std::to_string(beta_id);

        // Phase 1: Window A views alpha, Window B views beta; clean baseline state on both.
        win_a.select(alpha_a, [&] { pump_all(3); });
        win_b.select(beta_b, [&] { pump_all(3); });
        const auto* init_sa = win_a.session_status(alpha_id);
        const auto* init_sb = win_b.session_status(beta_id);
        test::require((!init_sa || (!init_sa->credits_out && !init_sa->driver_down && !init_sa->has_terminal_error)) &&
                          (!init_sb || (!init_sb->credits_out && !init_sb->driver_down && !init_sb->has_terminal_error)) &&
                          host.spawned_specs().empty() && count_pending_outbox_rows(server.store()) == 0u,
                      "Phase 1: clean initial baseline on both windows");
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        // Phase 2: Window A starts Turn 1 on alpha; Window B starts Turn 1 on beta and queues
        // a follow-up prompt; then acct-shared rejects both with resetsAt = now + 300.
        win_a.type_and_submit(alpha_a, kAlphaTurn1Prompt, [&] { pump_all(2); });
        test::require(pump_until([&] {
                          const auto* drv = server.drivers().session(alpha_sid);
                          const auto* ta = win_a.transcript(alpha_id);
                          return alpha_t1_sends == 1u && drv && drv->open_turn == 1 &&
                                 win_a.cursor_look(alpha_id) == sync::CursorLook::Pulse &&
                                 ta && test::is_visible_stream_prefix(ta->streaming_text(), kAlphaTurn1Partial);
                      }),
                      "Phase 2: alpha Turn 1 opened and streamed on Window A");

        win_b.type_and_submit(beta_b, kBetaTurn1Prompt, [&] { pump_all(2); });
        test::require(pump_until([&] {
                          const auto* drv = server.drivers().session(beta_sid);
                          const auto* tb = win_b.transcript(beta_id);
                          return beta_t1_sends == 1u && drv && drv->open_turn == 1 &&
                                 win_b.cursor_look(beta_id) == sync::CursorLook::Pulse &&
                                 tb && test::is_visible_stream_prefix(tb->streaming_text(), kBetaTurn1Partial);
                      }),
                      "Phase 2: beta Turn 1 opened and streamed on Window B");

        // Queue a follow-up prompt from Window B behind beta's open Turn 1.
        win_b.type_and_submit(beta_b, kBetaQueuedPrompt, [&] { pump_all(2); });
        test::require(pump_until([&] {
                          const auto* drv = server.drivers().session(beta_sid);
                          return drv && drv->open_turn == 1 && drv->queue.size() == 1u &&
                                 drv->queue.front().text == kBetaQueuedPrompt;
                      }),
                      "Phase 2: Window B queued follow-up prompt behind beta Turn 1");
        test::require(beta_queued_sends == 0u && host.spawned_specs().size() == 2u,
                      "Phase 2: queued prompt not dispatched prematurely");
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        // Inject rate_limit_event (status=rejected, resetsAt=now+300) on alpha and beta.
        const std::string rate_limit_json =
            std::string(R"({"type":"rate_limit_event","rate_limit_info":{"status":"rejected","rateLimitType":"five_hour","resetsAt":)") +
            std::to_string(kResetSec) + R"(,"message":"acct-shared usage limit reached"}})";
        host.enqueue_stdout("alpha", rate_limit_json);
        host.enqueue_stdout("alpha", R"({"type":"result","subtype":"error_during_execution","is_error":true})");
        host.enqueue_stdout("beta", rate_limit_json);
        host.enqueue_stdout("beta", R"({"type":"result","subtype":"error_during_execution","is_error":true})");

        test::require(pump_until([&] {
                          const auto* adrv = server.drivers().session(alpha_sid);
                          const auto* bdrv = server.drivers().session(beta_sid);
                          const auto* sa_a = win_a.session_status(alpha_id);
                          const auto* sa_b = win_b.session_status(alpha_id);
                          const auto* sb_a = win_a.session_status(beta_id);
                          const auto* sb_b = win_b.session_status(beta_id);
                          const auto ba_a = win_a.banner_for(alpha_id);
                          const auto ba_b = win_b.banner_for(alpha_id);
                          const auto bb_a = win_a.banner_for(beta_id);
                          const auto bb_b = win_b.banner_for(beta_id);
                          return adrv && adrv->open_turn == 0 && adrv->credits.out() && adrv->driver_down &&
                                 bdrv && bdrv->open_turn == 0 && bdrv->credits.out() && bdrv->driver_down &&
                                 bdrv->queue.size() == 1u && bdrv->queue.front().text == kBetaQueuedPrompt &&
                                 sa_a && sa_a->credits_out && sa_a->driver_down && sa_a->has_terminal_error &&
                                 sa_b && sa_b->credits_out && sa_b->driver_down && sa_b->has_terminal_error &&
                                 sb_a && sb_a->credits_out && sb_a->driver_down && sb_a->has_terminal_error &&
                                 sb_b && sb_b->credits_out && sb_b->driver_down && sb_b->has_terminal_error &&
                                 ba_a.has_value() && ba_a->active && !ba_a->summary.empty() &&
                                 ba_b.has_value() && ba_b->active && !ba_b->summary.empty() &&
                                 bb_a.has_value() && bb_a->active && !bb_a->summary.empty() &&
                                 bb_b.has_value() && bb_b->active && !bb_b->summary.empty() &&
                                 win_a.cursor_look(alpha_id) != sync::CursorLook::Pulse &&
                                 win_b.cursor_look(beta_id) != sync::CursorLook::Pulse;
                      }),
                      "Phase 2: both alpha and beta entered credits_out + driver_down + active banner on both windows");
        test::require(drivers::CreditsBook::until(server.store(), "acct-shared", kStartSec) == kResetSec,
                      "Phase 2: CreditsBook recorded acct-shared exhaustion with resetsAt");
        test::require(beta_queued_sends == 0u && alpha_wake_sends == 0u && beta_wake_sends == 0u &&
                          host.spawned_specs().size() == 2u &&
                          count_pending_outbox_rows(server.store()) == 0u,
                      "Phase 2: beta honored shared credits-out hold without spawning or dispatching queued prompt");
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        // Held: nothing but the person's own prompt goes to beta's account before the reset (v1.0.80
        // src/server/credits.h:86-112). Another AI's message and a wake wait (the gate the bus reads); the person's
        // prompt would go, as the check, and is not sent here so the queued prompt stays the one that drains.
        {
            const auto* bdrv = server.drivers().session(beta_sid);
            test::require(bdrv && !bdrv->credits.can_auto_send(clock.now_ms(), bdrv->config.harness,
                                                               bdrv->config.account_has_fallback) &&
                              host.spawned_specs().size() == 2u,
                          "Phase 2: held beta takes nothing automated and spawns nothing");
        }

        // Just before resetsAt: both alpha and beta remain held with beta's prompt queued.
        clock.set(kResetSec * 1000ULL - 1ULL);
        pump_all(6);
        {
            const auto* adrv = server.drivers().session(alpha_sid);
            const auto* bdrv = server.drivers().session(beta_sid);
            test::require(adrv && adrv->credits.out() && bdrv && bdrv->credits.out() &&
                              bdrv->queue.size() == 2u && bdrv->queue.front().text == kBetaQueuedPrompt &&
                              beta_kept_sends == 0u && alpha_wake_sends == 0u && beta_wake_sends == 0u && beta_queued_sends == 0u &&
                              host.spawned_specs().size() == 2u,
                          "Phase 2: both alpha and beta stayed held right up to resetsAt");
        }
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        // Phase 3: Advance ManualClock past resetsAt (+305s) + check_reset_auto_wakes (via server.tick_bus()).
        clock.set((kStartSec + 305ULL) * 1000ULL);
        test::require(pump_until([&] {
                          const auto* adrv = server.drivers().session(alpha_sid);
                          const auto* bdrv = server.drivers().session(beta_sid);
                          const auto* tb_b = win_b.transcript(beta_id);
                          const auto* sa_a = win_a.session_status(alpha_id);
                          const auto* sa_b = win_b.session_status(alpha_id);
                          return drivers::CreditsBook::until(server.store(), "acct-shared", kStartSec + 305ULL) == 0u &&
                                 alpha_wake_sends == 1u && beta_wake_sends == 1u && beta_queued_sends == 1u &&
                                 adrv && adrv->open_turn == 0 && !adrv->credits.out() && !adrv->driver_down &&
                                 sa_a && !sa_a->credits_out && !sa_a->driver_down && !sa_a->has_terminal_error &&
                                 sa_b && !sa_b->credits_out && !sa_b->driver_down && !sa_b->has_terminal_error &&
                                 bdrv && bdrv->open_turn > 0 && bdrv->queue.size() == 1u &&
                                 bdrv->queue.front().text == kBetaKeptPrompt && beta_kept_sends == 0u &&
                                 !bdrv->credits.out() && !bdrv->driver_down &&
                                 tb_b && test::is_visible_stream_prefix(tb_b->streaming_text(), kBetaQueuedPartial);
                      }, 64),
                      "Phase 3: clock advance + check_reset_auto_wakes recovered BOTH alpha and beta and drained beta's queued prompt");
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        // Complete beta's drained prompt and verify both windows clear banners & settle identically.
        test::enqueue_completion(host, "beta", kBetaQueuedSuffix, kBetaQueuedFull);
        test::require(pump_until([&] {
                          const auto* bdrv = server.drivers().session(beta_sid);
                          const auto* sb_a = win_a.session_status(beta_id);
                          const auto* sb_b = win_b.session_status(beta_id);
                          const auto bb_a = win_a.banner_for(beta_id);
                          const auto bb_b = win_b.banner_for(beta_id);
                          const auto* tb_a = win_a.transcript(beta_id);
                          const auto* tb_b = win_b.transcript(beta_id);
                          return bdrv && bdrv->open_turn == 0 && bdrv->queue.empty() &&
                                 sb_a && !sb_a->credits_out && !sb_a->driver_down && !sb_a->has_terminal_error &&
                                 sb_b && !sb_b->credits_out && !sb_b->driver_down && !sb_b->has_terminal_error &&
                                 (!bb_a.has_value() || !bb_a->active) && (!bb_b.has_value() || !bb_b->active) &&
                                 win_a.cursor_look(beta_id) == sync::CursorLook::Grey &&
                                 win_b.cursor_look(beta_id) == sync::CursorLook::Grey &&
                                 tb_a && tb_a->streaming_text().empty() &&
                                 tb_b && tb_b->streaming_text().empty() &&
                                 tb_a->committed_entries().size() == tb_b->committed_entries().size() &&
                                 !tb_b->committed_entries().empty() &&
                                 beta_kept_sends == 1u &&
                                 tb_b->committed_entries().back().text == kBetaKeptReply;
                      }),
                      "Phase 3: beta settled cleanly across both windows");
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        // Submit post-reset Turn 2 on alpha from Window A to prove full interactive recovery on alpha as well.
        win_a.type_and_submit(alpha_a, kAlphaTurn2Prompt, [&] { pump_all(2); });
        test::require(pump_until([&] {
                          const auto* adrv = server.drivers().session(alpha_sid);
                          const auto* ta_a = win_a.transcript(alpha_id);
                          return alpha_t2_sends == 1u && adrv && adrv->open_turn > 0 &&
                                 win_a.cursor_look(alpha_id) == sync::CursorLook::Pulse &&
                                 ta_a && test::is_visible_stream_prefix(ta_a->streaming_text(), kAlphaTurn2Partial);
                      }),
                      "Phase 3: alpha post-reset Turn 2 streamed on Window A");
        test::enqueue_completion(host, "alpha", kAlphaTurn2Suffix, kAlphaTurn2Full);
        test::require(pump_until([&] {
                          const auto* adrv = server.drivers().session(alpha_sid);
                          const auto* sa_a = win_a.session_status(alpha_id);
                          const auto* sa_b = win_b.session_status(alpha_id);
                          const auto ba_a = win_a.banner_for(alpha_id);
                          const auto ba_b = win_b.banner_for(alpha_id);
                          const auto* ta_a = win_a.transcript(alpha_id);
                          const auto* ta_b = win_b.transcript(alpha_id);
                          return adrv && adrv->open_turn == 0 && adrv->queue.empty() &&
                                 sa_a && !sa_a->credits_out && !sa_a->driver_down && !sa_a->has_terminal_error &&
                                 sa_b && !sa_b->credits_out && !sa_b->driver_down && !sa_b->has_terminal_error &&
                                 (!ba_a.has_value() || !ba_a->active) && (!ba_b.has_value() || !ba_b->active) &&
                                 win_a.cursor_look(alpha_id) == sync::CursorLook::Grey &&
                                 win_b.cursor_look(alpha_id) == sync::CursorLook::Grey &&
                                 ta_a && ta_a->streaming_text().empty() &&
                                 ta_b && ta_b->streaming_text().empty() &&
                                 ta_a->committed_entries().size() == ta_b->committed_entries().size() &&
                                 !ta_a->committed_entries().empty() &&
                                 ta_a->committed_entries().back().text == kAlphaTurn2Full;
                      }),
                      "Phase 3: alpha post-reset Turn 2 settled cleanly across both windows");

        alpha_settled = snapshot_transcript(win_a.transcript(alpha_id));
        beta_settled = snapshot_transcript(win_b.transcript(beta_id));
        verify_transcript_matches(win_b.transcript(alpha_id), alpha_settled,
                                  "Phase 3: Window B alpha transcript matches Window A verbatim");
        verify_transcript_matches(win_a.transcript(beta_id), beta_settled,
                                  "Phase 3: Window A beta transcript matches Window B verbatim");
        test::require(alpha_t1_sends == 1u && alpha_wake_sends == 1u && alpha_t2_sends == 1u &&
                          beta_t1_sends == 1u && beta_wake_sends == 1u && beta_queued_sends == 1u &&
                          count_pending_outbox_rows(server.store()) == 0u,
                      "Phase 3: exact single delivery for each turn and zero pending outbox rows");
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        sync_b.stop();
        server.stop_sync_channel();
    }

    // Phase 4: Full server + both-window reopen preserves all settled entries & cleared state
    // verbatim across both AIs on BOTH window-a and window-b with zero driver spawns/replay.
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
        sync::MemoryChannelPair link_b;
        test::require(server.start_sync_channel(link_a.server_side(), make_server_options()).ok(),
                      "reopen server sync channel for Window A");

        sync::ServerSync sync_b(server.store(), link_b.server_side(), make_server_options());
        sync_b.set_active_connection(2);
        sync_b.set_command_handler(sync::make_submit_prompt_command_handler(
            [](const sync::SyncCommand&, const sync::SubmitPromptRequest& req, store::Transaction& tx) {
                if (!tx.get(drivers::DriverSessionManager::kSessionKind, req.session_id)) {
                    return sync::Status::make(sync::Code::NotFound, "unknown session");
                }
                return sync::Status::ok();
            }));
        test::require(sync_b.start().is_ok(), "reopen Window B ServerSync");

        WindowPeer win_a(cfg_a);
        WindowPeer win_b(cfg_b);
        win_a.open(link_a.window_side());
        win_b.open(link_b.window_side());

        auto pump_once = [&]() {
            (void)server.tick_bus();
            server.pump_sync();
            test::require(sync_b.tick().is_ok(), "tick Window B ServerSync");
            win_a.render_frame();
            win_b.render_frame();
            server.pump_sync();
            test::require(sync_b.tick().is_ok(), "tick Window B ServerSync");
            win_a.render_frame();
            win_b.render_frame();
        };
        auto pump_until = [&](auto&& predicate, unsigned max_steps = 48) -> bool {
            for (unsigned i = 0; i < max_steps; ++i) {
                pump_once();
                if (predicate()) return true;
            }
            return predicate();
        };

        test::require(pump_until([&] { return win_a.ready() && win_b.ready(); }),
                      "both windows reached sync ready after reopen");

        const auto alpha_a = win_a.tab("alpha");
        const auto alpha_b = win_b.tab("alpha");
        const auto beta_a = win_a.tab("beta");
        const auto beta_b = win_b.tab("beta");
        test::require(alpha_a.session_id == alpha_id && alpha_b.session_id == alpha_id &&
                          beta_a.session_id == beta_id && beta_b.session_id == beta_id,
                      "reopen preserved alpha and beta session identities on both windows");
        win_a.select(alpha_a, [&] { for (unsigned i = 0; i < 3; ++i) pump_once(); });
        win_b.select(beta_b, [&] { for (unsigned i = 0; i < 3; ++i) pump_once(); });

        test::require(pump_until([&] {
                          const auto* ta_a = win_a.transcript(alpha_id);
                          const auto* ta_b = win_b.transcript(alpha_id);
                          const auto* tb_a = win_a.transcript(beta_id);
                          const auto* tb_b = win_b.transcript(beta_id);
                          return ta_a && ta_a->committed_entries().size() == alpha_settled.size() &&
                                 ta_b && ta_b->committed_entries().size() == alpha_settled.size() &&
                                 tb_a && tb_a->committed_entries().size() == beta_settled.size() &&
                                 tb_b && tb_b->committed_entries().size() == beta_settled.size();
                      }),
                      "reopen populated both alpha and beta transcripts on both windows");

        verify_transcript_matches(win_a.transcript(alpha_id), alpha_settled,
                                  "reopen preserved alpha verbatim on Window A");
        verify_transcript_matches(win_b.transcript(alpha_id), alpha_settled,
                                  "reopen preserved alpha verbatim on Window B");
        verify_transcript_matches(win_a.transcript(beta_id), beta_settled,
                                  "reopen preserved beta verbatim on Window A");
        verify_transcript_matches(win_b.transcript(beta_id), beta_settled,
                                  "reopen preserved beta verbatim on Window B");

        for (const std::uint64_t sid : {alpha_id, beta_id}) {
            const auto* sa = win_a.session_status(sid);
            const auto* sb = win_b.session_status(sid);
            test::require((!sa || (!sa->credits_out && !sa->has_terminal_error)) &&
                              (!sb || (!sb->credits_out && !sb->has_terminal_error)),
                          "reopen preserved cleared credits/error status on both windows");
        }
        test::require(alpha_t1_sends == 1u && alpha_wake_sends == 1u && alpha_t2_sends == 1u &&
                          beta_t1_sends == 1u && beta_wake_sends == 1u && beta_queued_sends == 1u &&
                          host.spawned_specs().size() == spawns_before_reopen &&
                          count_pending_outbox_rows(server.store()) == 0u,
                      "reopen had zero driver spawns and zero prompt replay across both AIs");
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        sync_b.stop();
        server.stop_sync_channel();
    }

    std::cout << "desktop two-windows shared-account credits: 4/4 phases passed\n";
}

}  // namespace

int main(int argc, char** argv) {
    try {
        if (argc < 2) {
            std::cerr << "expected the Nexus source root\n";
            return 2;
        }
        run_two_windows_shared_account_credits_test(argv[1]);
        return 0;
    } catch (const std::exception& ex) {
        std::cerr << "FAIL: " << ex.what() << "\n";
        return 1;
    }
}
