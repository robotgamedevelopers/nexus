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

constexpr char kTurn1Prompt[] = "Turn 1 from Window A: hits rate_limit_event with resetsAt.";
constexpr char kTurn1Partial[] = "Turn 1 partial before rate limit ";

constexpr char kWakeReply[] = "Alpha automated wake settled after credits reset.";

constexpr char kPeerSubject[] = "peer-during-credits-out";
constexpr char kPeerBody[] = "beta-peer-message-arrived-while-alpha-credits-out";
constexpr char kPeerPartial[] = "Alpha answered held peer message ";
constexpr char kPeerSuffix[] = "after credits reset.";
constexpr char kPeerFull[] = "Alpha answered held peer message after credits reset.";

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
        test::require(window_.render_surface_rgba("game/sprint/dashboard.star", "build_sprint_dashboard",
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

void test_two_windows_peer_while_credits_out(const char* repo_root) {
    test::Scratch state("nexus-2w-pco");
    test::write_roster_fixtures(
        state.path,
        R"({"version":2,"ais":[{"name":"alpha","accounts":["acct-alpha"],"admin":true},{"name":"beta","accounts":["acct-beta"],"admin":true}]})");
    test::write_fixture(
        state.path / "nexus-config" / "accounts.json",
        R"({"version":3,"owner":"pat","accounts":[{"name":"acct-alpha","provider":"claude","billing":"subscription"},{"name":"acct-beta","provider":"claude","billing":"subscription"}]})");

    unsigned alpha_t1_sends = 0;
    unsigned alpha_wake_sends = 0;
    unsigned alpha_peer_sends = 0;
    unsigned beta_sends = 0;

    test::PerSessionMockHost host([&](const std::string& seat, std::string_view line) -> std::vector<std::string> {
        if (seat == "beta") {
            ++beta_sends;
            return {};
        }
        if (seat != "alpha") return {};
        if (line.find(kTurn1Prompt) != std::string_view::npos) {
            ++alpha_t1_sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"2wpco-t1"}}})",
                test::make_text_delta(kTurn1Partial),
            };
        }
        if (line.find("Credits have reset") != std::string_view::npos) {
            ++alpha_wake_sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"2wpco-wake"}}})",
                test::make_text_delta(kWakeReply),
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"content_block_stop","index":0}})",
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_stop"}})",
                std::string(R"({"type":"result","subtype":"success","is_error":false,"result":")") +
                    kWakeReply + R"("})",
            };
        }
        if (line.find(kPeerBody) != std::string_view::npos) {
            ++alpha_peer_sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"2wpco-peer"}}})",
                test::make_text_delta(kPeerPartial),
            };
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
    server_cfg.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b998";
    server_cfg.clock_override = &clock;
    server_cfg.driver_process_host_override = &host;
    server_cfg.local_roster_window = true;

    std::uint64_t alpha_id = 0;
    std::uint64_t beta_id = 0;
    std::vector<TranscriptSnapshot> alpha_settled;

    // Phases 1-3: Two simultaneous windows observing alpha credits-out, deferred peer msg from beta,
    // and automatic reset + deferred peer delivery converging across BOTH windows.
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
                (void)server.tick_bus();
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

        // Phase 1: Window A views alpha, Window B views beta; clean baseline on both.
        win_a.select(alpha_a, [&] { pump_all(3); });
        win_b.select(beta_b, [&] { pump_all(3); });
        test::require(win_a.cursor_look(alpha_id) == sync::CursorLook::Grey &&
                          win_b.cursor_look(beta_id) == sync::CursorLook::Grey,
                      "clean baseline cursors on both windows");
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        // Phase 2: Window A submits Turn 1 on alpha and injects rate_limit_event rejected -> credits_out.
        win_a.type_and_submit(alpha_a, kTurn1Prompt, [&] { pump_all(4); });
        test::require(pump_until([&] {
                          const auto* drv = server.drivers().session(alpha_sid);
                          const auto* ta = win_a.transcript(alpha_id);
                          return alpha_t1_sends == 1u && drv && drv->open_turn == 1 &&
                                 ta && test::is_visible_stream_prefix(ta->streaming_text(), kTurn1Partial) &&
                                 win_a.cursor_look(alpha_id) == sync::CursorLook::Pulse;
                      }),
                      "Window A observed alpha Turn 1 streaming");

        host.enqueue_stdout(
            "alpha",
            std::string(R"({"type":"rate_limit_event","rate_limit_info":{"status":"rejected","resetsAt":)") +
                std::to_string(kResetSec) + R"(,"message":"Usage limit reached until reset"}})");
        test::require(pump_until([&] {
                          const auto* drv = server.drivers().session(alpha_sid);
                          const auto* sa = win_a.session_status(alpha_id);
                          const auto* sb = win_b.session_status(alpha_id);
                          const auto ba = win_a.banner_for(alpha_id);
                          const auto bb = win_b.banner_for(alpha_id);
                          return drv && drv->open_turn == 0 && drv->credits.out() && drv->driver_down &&
                                 drv->credits.reset_at() == kResetSec &&
                                 sa && sa->credits_out && sa->driver_down && sa->has_terminal_error &&
                                 sb && sb->credits_out && sb->driver_down && sb->has_terminal_error &&
                                 ba.has_value() && ba->active && !ba->summary.empty() &&
                                 bb.has_value() && bb->active && !bb->summary.empty();
                      }),
                      "alpha entered credits_out + driver_down + has_terminal_error on BOTH windows");
        const std::size_t spawns_while_held = host.spawned_specs().size();
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        // beta sends peer bus message to alpha while alpha is credits-out -> held without premature respawn/drop.
        bus::SendRequest sreq;
        sreq.from_ai = "beta";
        sreq.to = "alpha";
        sreq.subject = kPeerSubject;
        sreq.body = kPeerBody;
        test::require(server.bus().send(sreq).status.ok, "peer bus send beta -> alpha accepted while credits-out");

        clock.advance(150'000ULL);
        pump_all(6);
        {
            const auto* drv = server.drivers().session(alpha_sid);
            const auto* sa = win_a.session_status(alpha_id);
            const auto* sb = win_b.session_status(alpha_id);
            test::require(alpha_peer_sends == 0u && alpha_wake_sends == 0u &&
                              alpha_t1_sends == 1u && beta_sends == 0u &&
                              host.spawned_specs().size() == spawns_while_held &&
                              drv && drv->open_turn == 0 && drv->credits.out() && drv->driver_down &&
                              sa && sa->credits_out && sa->driver_down &&
                              sb && sb->credits_out && sb->driver_down,
                          "peer message held cleanly without premature spawn or drop before resetsAt");
        }
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        // Phase 3: Advance ManualClock past resetsAt (+305s total) + check_reset_auto_wakes ->
        // alpha recovers, clears credits banner, and delivers beta's deferred peer message across BOTH windows!
        clock.advance(155'000ULL);
        test::require(clock.now_ms() > kResetSec * 1000ULL, "clock advanced past resetsAt");
        server.drivers().check_reset_auto_wakes(clock.now_ms());

        test::require(pump_until([&] {
                          const auto* drv = server.drivers().session(alpha_sid);
                          const auto* ta = win_a.transcript(alpha_id);
                          const auto* tb = win_b.transcript(alpha_id);
                          return alpha_wake_sends == 1u && alpha_peer_sends == 1u &&
                                 drv && !drv->credits.out() && !drv->driver_down && drv->open_turn != 0 &&
                                 ta && test::is_visible_stream_prefix(ta->streaming_text(), kPeerPartial) &&
                                 tb && test::is_visible_stream_prefix(tb->streaming_text(), kPeerPartial);
                      }, 64),
                      "auto-wake settled and deferred peer message from beta streamed on BOTH windows");
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        test::enqueue_completion(host, "alpha", kPeerSuffix, kPeerFull);
        test::require(pump_until([&] {
                          const auto* drv = server.drivers().session(alpha_sid);
                          const auto* sa = win_a.session_status(alpha_id);
                          const auto* sb = win_b.session_status(alpha_id);
                          const auto ba = win_a.banner_for(alpha_id);
                          const auto bb = win_b.banner_for(alpha_id);
                          const auto* ta = win_a.transcript(alpha_id);
                          const auto* tb = win_b.transcript(alpha_id);
                          return drv && drv->open_turn == 0 && !drv->credits.out() && !drv->driver_down &&
                                 sa && !sa->credits_out && !sa->driver_down && !sa->has_terminal_error &&
                                 sb && !sb->credits_out && !sb->driver_down && !sb->has_terminal_error &&
                                 (!ba.has_value() || !ba->active) &&
                                 (!bb.has_value() || !bb->active) &&
                                 win_a.cursor_look(alpha_id) == sync::CursorLook::Grey &&
                                 win_b.cursor_look(alpha_id) == sync::CursorLook::Grey &&
                                 ta && ta->streaming_text().empty() &&
                                 tb && tb->streaming_text().empty() &&
                                 !ta->committed_entries().empty() &&
                                 ta->committed_entries().back().text == kPeerFull &&
                                 tb->committed_entries().size() == ta->committed_entries().size();
                      }, 64),
                      "alpha cleared credits banner and settled deferred peer reply identically on BOTH windows");

        // Cross-check both alpha and beta tabs on both windows.
        win_b.select(alpha_b, [&] { pump_all(3); });
        win_a.select(beta_a, [&] { pump_all(3); });
        alpha_settled = snapshot_transcript(win_a.transcript(alpha_id));
        verify_transcript_matches(win_b.transcript(alpha_id), alpha_settled,
                                  "Window B alpha transcript matches Window A verbatim");
        const auto* ta_beta = win_a.transcript(beta_id);
        const auto* tb_beta = win_b.transcript(beta_id);
        const auto* sa_beta = win_a.session_status(beta_id);
        const auto* sb_beta = win_b.session_status(beta_id);
        test::require((!ta_beta || ta_beta->committed_entries().empty()) &&
                          (!tb_beta || tb_beta->committed_entries().empty()) &&
                          (!sa_beta || (!sa_beta->credits_out && !sa_beta->has_terminal_error)) &&
                          (!sb_beta || (!sb_beta->credits_out && !sb_beta->has_terminal_error)) &&
                          win_a.cursor_look(beta_id) == sync::CursorLook::Grey &&
                          win_b.cursor_look(beta_id) == sync::CursorLook::Grey &&
                          alpha_t1_sends == 1u && alpha_wake_sends == 1u &&
                          alpha_peer_sends == 1u && beta_sends == 0u &&
                          count_pending_outbox_rows(server.store()) == 0u,
                      "beta tab unaffected, exact single delivery per turn, and zero pending outbox rows");
        win_a.verify_render_clean();
        win_b.verify_render_clean();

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
                (void)server.tick_bus();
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
                          const auto* ta = win_a.transcript(alpha_id);
                          const auto* tb = win_b.transcript(alpha_id);
                          return ta && ta->committed_entries().size() == alpha_settled.size() &&
                                 tb && tb->committed_entries().size() == alpha_settled.size();
                      }),
                      "both reopened windows loaded full alpha transcript");

        verify_transcript_matches(win_a.transcript(alpha_id), alpha_settled,
                                  "reopened Window A alpha transcript matches verbatim");
        verify_transcript_matches(win_b.transcript(alpha_id), alpha_settled,
                                  "reopened Window B alpha transcript matches verbatim");

        const auto* sa_alpha = win_a.session_status(alpha_id);
        const auto* sb_alpha = win_b.session_status(alpha_id);
        const auto* ta_beta = win_a.transcript(beta_id);
        const auto* tb_beta = win_b.transcript(beta_id);
        test::require(sa_alpha && !sa_alpha->credits_out && !sa_alpha->has_terminal_error &&
                          sb_alpha && !sb_alpha->credits_out && !sb_alpha->has_terminal_error &&
                          (!ta_beta || ta_beta->committed_entries().empty()) &&
                          (!tb_beta || tb_beta->committed_entries().empty()) &&
                          host.spawned_specs().size() == spawns_before_reopen &&
                          alpha_t1_sends == 1u && alpha_wake_sends == 1u &&
                          alpha_peer_sends == 1u && beta_sends == 0u &&
                          count_pending_outbox_rows(server.store()) == 0u,
                      "reopened windows preserved cleared state with zero driver spawns or replay");
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        sync_b.stop();
        server.stop_sync_channel();
    }
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::cerr << "usage: app_engine_desktop_two_windows_peer_while_credits_out_test <repo_root>\n";
        return 2;
    }
    try {
        test_two_windows_peer_while_credits_out(argv[1]);
        std::cout << "app_engine_desktop_two_windows_peer_while_credits_out_test: PASS\n";
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "app_engine_desktop_two_windows_peer_while_credits_out_test: FAIL: " << e.what() << "\n";
        return 1;
    }
}
