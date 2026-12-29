// Standalone behavioral acceptance test: Mock Desktop Two Simultaneous Windows
// Running /info, /usage, and Malformed Slash Commands -> Identical Notice Sync
// on Both Windows + Turn Continuity & Reopen Fixture.
// Verifies end-to-end (mock-only via EngineConfig::driver_process_host_override):
//   1. Boot 1 UnifiedServerEngine + 2 simultaneous desktop windows (window-a, window-b)
//      both viewing alpha via desktop_test_harness.h.
//   2. Window A completes Turn 1 (with token/cost usage + quota reading) -> both
//      windows see Turn 1 settled (sends == 1, spawned_specs == 1).
//   3. Window A submits /info, Window B submits /usage, Window A submits malformed
//      /model a b c -> BOTH Window A and Window B display all 3 notices in identical
//      order verbatim (sends == 1, zero unintended driver spawns, verify_render_clean()).
//   4. Window B submits Turn 2 -> both windows observe stream & settle cleanly
//      (sends == 2, spawned_specs == 1), and full server + desktop reopen preserves
//      all turns & notices verbatim with zero replay (sends == 2, spawned_specs == 1).
#include "desktop_test_harness.h"

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {

using namespace nexus::app;
namespace ci = nexus::core::interface;
namespace test = nexus::app::test;

int g_checks = 0;

void check(bool ok, const char* message) {
    ++g_checks;
    test::require(ok, message);
}

sync::ServerOptions make_server_options() {
    sync::ServerOptions options;
    options.expose_kind = [](std::string_view kind) {
        return kind == "roster" || kind == sync::kKindSessionCursor ||
               kind == sync::kKindSessionStatus || kind == sync::kKindSessionTranscript ||
               kind == sync::kKindSessionPromptQueue || kind == sync::kKindSessionName ||
               kind == sync::kKindSessionMeter;
    };
    return options;
}

class WindowPeer {
public:
    explicit WindowPeer(const engine::EngineConfig& config) : window_(config) {}

    template <class Channel>
    void open(Channel& channel) {
        check(window_.open(&channel).ok(), "open UnifiedWindowEngine peer");
    }

    bool ready() {
        return window_.window_sync() && window_.window_sync()->ready();
    }

    void render_frame() {
        check(window_.render_surface_rgba("scripts/sprint/dashboard.star", "build_sprint_dashboard",
                                          "", ++frame_, 640, 360, rgba_, 1.0f, nullptr, true).ok(),
              "render window peer RGBA frame");
    }

    void verify_render_clean() {
        const auto frame = window_.shell().render_active_frame(++frame_, window_.window_sync());
        check(!frame.arena_overflow, "render_active_frame must not overflow arena");
        check(!frame.locked, "render_active_frame must not be locked");
        check(!frame.content_blanked, "render_active_frame must not blank content");
        check(frame.node_count > 0u, "render_active_frame produced layout nodes");
        check(frame.cmd_count > 0u, "render_active_frame produced draw commands");
    }

    window::TabState tab(std::string_view title) const {
        for (const auto& t : window_.shell().tab_strip().tabs()) {
            if (t.group == window::TabGroup::Ai && t.title == title) return t;
        }
        throw std::runtime_error("configured AI tab did not appear: " + std::string(title));
    }

    template <class PumpFn>
    void select(const window::TabState& t, PumpFn&& pump_all) {
        check(window_.shell().select_tab(t.tab_id, 0).is_ok(), "select AI tab on window peer");
        pump_all();
        check(window_.shell().focused_composer_session() == t.session_id,
              "selected AI tab composer owns focus on window peer");
    }

    void type_and_enter(const window::TabState& t, std::string_view prompt) {
        ci::Input text;
        text.kind = ci::InputKind::text;
        text.text = std::string(prompt);
        window_.route_input(text);
        check(window_.shell().draft_for_session(t.session_id).text == prompt,
              "typed text reached window peer draft");
        ci::Input enter;
        enter.kind = ci::InputKind::key_down;
        enter.key_sym = 13u;
        nexus::app::test::send_with_enter(window_, enter);
    }

    const window::SessionTranscript* transcript(std::uint64_t sid) const {
        return window_.shell().find_transcript_for_session(sid);
    }

    const window::DraftState& draft(std::uint64_t sid) {
        return window_.shell().draft_for_session(sid);
    }

private:
    engine::UnifiedWindowEngine window_;
    std::vector<std::uint8_t> rgba_;
    std::uint64_t frame_ = 0;
};

struct EntrySnapshot {
    window::TranscriptEntryKind kind;
    bool closed = false;
    std::string text;
};

std::vector<EntrySnapshot> snapshot_entries(const window::SessionTranscript* tx) {
    check(tx != nullptr, "transcript exists");
    check(tx->streaming_text().empty(), "streaming text empty when snapshotting");
    std::vector<EntrySnapshot> out;
    out.reserve(tx->committed_entries().size());
    for (const auto& e : tx->committed_entries()) {
        out.push_back(EntrySnapshot{e.kind, e.closed, e.text});
    }
    return out;
}

void verify_entries_match(const window::SessionTranscript* tx,
                          const std::vector<EntrySnapshot>& expected,
                          const char* label) {
    check(tx != nullptr, label);
    check(tx->streaming_text().empty(), label);
    const auto& entries = tx->committed_entries();
    check(entries.size() == expected.size(), label);
    for (std::size_t i = 0; i < expected.size(); ++i) {
        check(entries[i].kind == expected[i].kind &&
                  entries[i].closed == expected[i].closed &&
                  entries[i].text == expected[i].text,
              label);
    }
}

void run_two_windows_slash_sync_test(const char* repo_root) {
    test::Scratch state("nexus-two-win-slash-sync");
    test::write_roster_fixtures(
        state.path,
        R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true}]})");

    const std::string p1 = "Turn 1 from Window A with token and cost usage.";
    const std::string r1_part = "Turn 1 answer ";
    const std::string r1_tail = "with metered tokens and cost.";
    const std::string r1_full = r1_part + r1_tail;

    const std::string p2 = "Turn 2 from Window B after cross-window slash suite.";
    const std::string r2_part = "Turn 2 answer ";
    const std::string r2_tail = "settled cleanly after all 3 notices.";
    const std::string r2_full = r2_part + r2_tail;

    unsigned sends = 0;
    test::PerSessionMockHost host([&](const std::string& seat, std::string_view line) -> std::vector<std::string> {
        if (seat != "alpha") return {};
        if (line.find(p1) != std::string_view::npos) {
            ++sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"ms-1"}}})",
                test::make_text_delta(r1_part),
            };
        }
        if (line.find(p2) != std::string_view::npos) {
            ++sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"ms-2"}}})",
                test::make_text_delta(r2_part),
            };
        }
        return {};
    });

    bus::ManualClock clock;
    engine::EngineConfig server_cfg;
    server_cfg.state_dir = state.path.string();
    server_cfg.game_dir = repo_root;
    server_cfg.repo_root = repo_root;
    server_cfg.day1_bridge_nova_clis = false;
    server_cfg.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b817";
    server_cfg.clock_override = &clock;
    server_cfg.driver_process_host_override = &host;
    server_cfg.local_roster_window = true;

    std::uint64_t alpha_sid = 0;
    std::vector<EntrySnapshot> final_transcript;

    // --- Phase 1: Turn 1 (metered) -> /info (A) -> /usage (B) -> /model a b c (A) -> Turn 2 (B) ---
    {
        engine::UnifiedServerEngine server(server_cfg);
        check(server.open().ok(), "open UnifiedServerEngine");

        engine::EngineConfig cfg_a = server_cfg;
        cfg_a.sync_client_id = "window-a";
        cfg_a.roster_selection_path = (state.path / "selection-a.bin").string();

        engine::EngineConfig cfg_b = server_cfg;
        cfg_b.sync_client_id = "window-b";
        cfg_b.roster_selection_path = (state.path / "selection-b.bin").string();

        // Window A via UnifiedServerEngine::start_sync_channel
        sync::MemoryChannelPair link_a;
        check(server.start_sync_channel(link_a.server_side(), make_server_options()).ok(),
              "start Window A sync channel");
        WindowPeer win_a(cfg_a);
        win_a.open(link_a.window_side());

        // Window B via concurrent ServerSync on server.store()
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
        check(sync_b.start().is_ok(), "start Window B ServerSync");
        WindowPeer win_b(cfg_b);
        win_b.open(link_b.window_side());

        auto pump_all = [&](unsigned rounds = 10) {
            for (unsigned r = 0; r < rounds; ++r) {
                server.pump_sync();
                check(sync_b.tick().is_ok(), "tick Window B ServerSync");
                win_a.render_frame();
                win_b.render_frame();
            }
        };

        auto pump_until = [&](auto&& pred, unsigned max_rounds = 48) {
            for (unsigned i = 0; i < max_rounds; ++i) {
                if (pred()) return true;
                pump_all(2);
            }
            return pred();
        };

        pump_all();
        check(win_a.ready() && win_b.ready(), "both desktop windows became ready");

        const auto alpha_a = win_a.tab("alpha");
        const auto alpha_b = win_b.tab("alpha");
        alpha_sid = alpha_a.session_id;
        const std::string alpha_sid_str = std::to_string(alpha_sid);
        check(alpha_sid != 0u && alpha_b.session_id == alpha_sid,
              "both windows share the same alpha session_id");

        win_a.select(alpha_a, pump_all);
        win_b.select(alpha_b, pump_all);
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        // 1. Window A completes Turn 1 with token/cost usage -> both windows settle (sends == 1).
        win_a.type_and_enter(alpha_a, p1);
        check(pump_until([&]() { return sends == 1u; }), "Turn 1 prompt reached mock driver");
        check(host.spawned_specs().size() == 1u, "alpha driver spawned once");
        check(win_a.draft(alpha_sid).text.empty(), "Window A draft cleared after Turn 1 submit");
        check(pump_until([&]() {
            const auto* ta = win_a.transcript(alpha_sid);
            const auto* tb = win_b.transcript(alpha_sid);
            return ta && tb &&
                   test::is_visible_stream_prefix(ta->streaming_text(), r1_part) &&
                   test::is_visible_stream_prefix(tb->streaming_text(), r1_part);
        }), "both windows observed Turn 1 open stream");

        host.enqueue_stdout("alpha", test::make_text_delta(r1_tail));
        host.enqueue_stdout(
            "alpha", R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"content_block_stop","index":0}})");
        host.enqueue_stdout(
            "alpha", R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_stop"}})");
        host.enqueue_stdout(
            "alpha",
            std::string(R"({"type":"result","subtype":"success","is_error":false,"result":")") + r1_full +
                R"(","total_cost_usd":0.0125,"usage":{"input_tokens":1200,"output_tokens":300,"cache_read_input_tokens":400}})");

        check(pump_until([&]() {
            const auto* drv = server.drivers().session(alpha_sid_str);
            const auto* ta = win_a.transcript(alpha_sid);
            const auto* tb = win_b.transcript(alpha_sid);
            return drv && drv->open_turn == 0 && drv->meter.has_value() &&
                   drv->meter->tokens.has_value() && drv->meter->tokens->input == 1200 &&
                   ta && ta->streaming_text().empty() && ta->committed_entries().size() == 2u &&
                   ta->committed_entries()[1].text == r1_full &&
                   tb && tb->streaming_text().empty() && tb->committed_entries().size() == 2u &&
                   tb->committed_entries()[1].text == r1_full;
        }), "both windows settled Turn 1 with metered tokens and cost");

        {
            const auto& m = *server.drivers().session(alpha_sid_str)->meter;
            check(m.tokens->input == 1200 && m.tokens->output == 300 &&
                      m.tokens->cached_read == 400 && m.cost_usd.has_value() &&
                      std::fabs(*m.cost_usd - 0.0125) < 1e-6,
                  "Turn 1 recorded exact token and cost usage");
        }
        // Supply a weekly quota reading so /usage emits a visible usage notice card.
        check(server.drivers()
                  .apply_antigravity_quota_json(
                      alpha_sid_str,
                      R"({"models":[{"modelId":"","remainingFraction":0.6,"windowDurationMins":10080}]})",
                      clock.now_ms())
                  .is_ok(),
              "applied weekly quota reading for /usage notice");

        // 2. Window A submits /info -> both windows observe Notice #1 identically.
        win_a.type_and_enter(alpha_a, "/info");
        check(pump_until([&]() {
            const auto* ta = win_a.transcript(alpha_sid);
            const auto* tb = win_b.transcript(alpha_sid);
            return ta && tb &&
                   ta->committed_entries().size() == 3u && tb->committed_entries().size() == 3u &&
                   ta->committed_entries()[2].kind == window::TranscriptEntryKind::Notice &&
                   tb->committed_entries()[2].kind == window::TranscriptEntryKind::Notice &&
                   ta->committed_entries()[2].text.find("alpha") != std::string::npos &&
                   ta->committed_entries()[2].text == tb->committed_entries()[2].text;
        }), "both windows observed identical /info notice");
        check(win_a.draft(alpha_sid).text.empty(), "Window A draft cleared after /info");

        // 3. Window B submits /usage -> both windows observe Notice #2 identically.
        win_b.type_and_enter(alpha_b, "/usage");
        check(pump_until([&]() {
            const auto* ta = win_a.transcript(alpha_sid);
            const auto* tb = win_b.transcript(alpha_sid);
            return ta && tb &&
                   ta->committed_entries().size() == 4u && tb->committed_entries().size() == 4u &&
                   ta->committed_entries()[3].kind == window::TranscriptEntryKind::Notice &&
                   tb->committed_entries()[3].kind == window::TranscriptEntryKind::Notice &&
                   ta->committed_entries()[3].text.find("**Usage**") != std::string::npos &&
                   ta->committed_entries()[3].text.find("Weekly 40% used") != std::string::npos &&
                   ta->committed_entries()[3].text == tb->committed_entries()[3].text;
        }), "both windows observed identical /usage notice");
        check(win_b.draft(alpha_sid).text.empty(), "Window B draft cleared after /usage");

        // 4. Window A submits malformed /model a b c -> both windows observe Notice #3 identically.
        win_a.type_and_enter(alpha_a, "/model a b c");
        check(pump_until([&]() {
            const auto* ta = win_a.transcript(alpha_sid);
            const auto* tb = win_b.transcript(alpha_sid);
            return ta && tb &&
                   ta->committed_entries().size() == 5u && tb->committed_entries().size() == 5u &&
                   ta->committed_entries()[4].kind == window::TranscriptEntryKind::Notice &&
                   tb->committed_entries()[4].kind == window::TranscriptEntryKind::Notice &&
                   ta->committed_entries()[4].text.find("Use /model [model [effort]]") != std::string::npos &&
                   ta->committed_entries()[4].text == tb->committed_entries()[4].text;
        }), "both windows observed identical malformed /model usage notice");
        check(win_a.draft(alpha_sid).text.empty(), "Window A draft cleared after malformed /model");

        const auto after_notices = snapshot_entries(win_a.transcript(alpha_sid));
        verify_entries_match(win_b.transcript(alpha_sid), after_notices,
                             "both windows display all 3 notices in identical order verbatim");
        check(sends == 1u && host.spawned_specs().size() == 1u,
              "slash commands caused zero prompt sends and zero unintended driver spawns");
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        // 5. Window B submits Turn 2 -> both windows observe stream & settle cleanly (7 entries).
        win_b.type_and_enter(alpha_b, p2);
        check(pump_until([&]() { return sends == 2u; }), "Window B Turn 2 reached mock driver");
        check(host.spawned_specs().size() == 1u, "Turn 2 reused single live alpha driver");
        check(win_b.draft(alpha_sid).text.empty(), "Window B draft cleared after Turn 2 submit");
        check(pump_until([&]() {
            const auto* ta = win_a.transcript(alpha_sid);
            const auto* tb = win_b.transcript(alpha_sid);
            return ta && tb &&
                   test::is_visible_stream_prefix(ta->streaming_text(), r2_part) &&
                   test::is_visible_stream_prefix(tb->streaming_text(), r2_part);
        }), "both windows observed Turn 2 open stream");

        test::enqueue_completion(host, "alpha", r2_tail, r2_full);
        check(pump_until([&]() {
            const auto* drv = server.drivers().session(alpha_sid_str);
            const auto* ta = win_a.transcript(alpha_sid);
            const auto* tb = win_b.transcript(alpha_sid);
            return drv && drv->open_turn == 0 && drv->next_turn == 3 &&
                   ta && ta->streaming_text().empty() && ta->committed_entries().size() == 7u &&
                   ta->committed_entries()[5].text == p2 && ta->committed_entries()[6].text == r2_full &&
                   tb && tb->streaming_text().empty() && tb->committed_entries().size() == 7u &&
                   tb->committed_entries()[5].text == p2 && tb->committed_entries()[6].text == r2_full;
        }), "both windows settled Turn 2 cleanly (7 total entries)");

        // 6. A usage card its lookup writes again changes where it stands in both windows, entries after it as they were.
        std::uint64_t card = 0;
        check(server.drivers().show_usage(alpha_sid_str, card).is_ok() && card != 0, "a usage card is drawn at once");
        check(server.drivers().append_answer(alpha_sid_str, "said after the card").is_ok(), "an entry after the card");
        const auto both_say = [&](const char* usage) {
            for (const auto* t : {win_a.transcript(alpha_sid), win_b.transcript(alpha_sid)}) {
                if (t == nullptr || t->committed_entries().size() != 9u ||
                    t->committed_entries()[7].text != std::string("**Usage**\n") + usage ||
                    t->committed_entries()[8].text != "said after the card") {
                    return false;
                }
            }
            return true;
        };
        check(pump_until([&]() { return both_say("Weekly 40% used"); }), "both windows show the card with what was known");
        check(server.drivers()
                  .apply_antigravity_quota_json(
                      alpha_sid_str,
                      R"({"models":[{"modelId":"","remainingFraction":0.25,"windowDurationMins":10080}]})",
                      clock.now_ms())
                  .is_ok(),
              "a new weekly reading");
        const std::string alpha_account = server.drivers().session(alpha_sid_str)->config.account;
        check(server.drivers().update_usage(alpha_sid_str, card, alpha_account).is_ok(), "the card is written again");
        check(pump_until([&]() { return both_say("Weekly 75% used"); }), "both windows show the same card with the new figures");

        final_transcript = snapshot_entries(win_a.transcript(alpha_sid));
        check(final_transcript.size() == 9u, "exact 9 committed entries (Turn 1 + 3 notices + Turn 2 + card + answer)");
        verify_entries_match(win_b.transcript(alpha_sid), final_transcript,
                             "Window B final transcript matches Window A verbatim");
        win_a.verify_render_clean();
        win_b.verify_render_clean();
        check(sends == 2u && host.spawned_specs().size() == 1u,
              "exact sends == 2 and spawned_specs == 1 after Turn 2 settle");

        server.stop_sync_channel();
    }

    // --- Phase 2: Full server + desktop reopen preserves all turns & notices verbatim with zero replay ---
    {
        unsigned reopened_sends = 0;
        test::PerSessionMockHost reopened_host([&](const std::string&, std::string_view) -> std::vector<std::string> {
            ++reopened_sends;
            return {};
        });
        engine::EngineConfig reopened_cfg = server_cfg;
        reopened_cfg.driver_process_host_override = &reopened_host;

        engine::UnifiedServerEngine reopened_server(reopened_cfg);
        check(reopened_server.open().ok(), "reopen UnifiedServerEngine");

        test::Desktop reopened(reopened_server, reopened_cfg);
        const auto alpha = reopened.tab("alpha");
        check(alpha.session_id == alpha_sid, "reopened alpha preserved session_id");
        reopened.select(alpha);

        verify_entries_match(reopened.transcript(alpha_sid), final_transcript,
                             "reopened desktop transcript matches all turns and 3 notices verbatim");
        const auto* durable = reopened_server.drivers().session(std::to_string(alpha_sid));
        check(durable && durable->open_turn == 0 && durable->next_turn == 3 &&
                  durable->transcript.size() == 9u,
              "reopened driver store preserved all 9 transcript items");
        reopened.verify_render_clean();

        check(reopened_sends == 0u && reopened_host.spawned_specs().empty(),
              "full reopen must not replay prompts, slash commands, or respawn driver");
        check(sends == 2u && host.spawned_specs().size() == 1u,
              "exact sends == 2 and spawned_specs == 1 across full session + reopen");
    }
}

}  // namespace

int main(int argc, char** argv) {
    try {
        check(argc == 2, "expected the Nexus source root");
        run_two_windows_slash_sync_test(argv[1]);
        std::cout << "app_engine_desktop_two_windows_slash_sync_test: PASS (" << g_checks << " checks)\n";
        return 0;
    } catch (const std::exception& ex) {
        std::cerr << "app_engine_desktop_two_windows_slash_sync_test: FAIL: " << ex.what() << "\n";
        return 1;
    }
}
