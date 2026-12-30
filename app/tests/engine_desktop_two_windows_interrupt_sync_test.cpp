#include "desktop_test_harness.h"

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

constexpr char kTurn1Prompt[] = "Turn 1 from Window A: long stream interrupted by Window B.";
constexpr char kTurn1Partial[] = "Partial answer before Window B interrupt. ";

constexpr char kTurn2Prompt[] = "Turn 2 from Window A: clean follow-up after interrupt.";
constexpr char kTurn2Partial[] = "Clean follow-up ";
constexpr char kTurn2Suffix[] = "completed.";
constexpr char kTurn2Full[] = "Clean follow-up completed.";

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

void run_two_windows_interrupt_sync_test(const char* repo_root) {
    test::Scratch state("nexus-2w-int");
    test::write_roster_fixtures(
        state.path,
        R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true}]})");

    unsigned turn1_sends = 0;
    unsigned turn2_sends = 0;
    unsigned interrupt_requests = 0;
    test::PerSessionMockHost host([&](const std::string& seat, std::string_view line) -> std::vector<std::string> {
        if (seat != "alpha") return {};
        if (line.find(kTurn1Prompt) != std::string_view::npos) {
            ++turn1_sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"2wi-t1"}}})",
                test::make_text_delta(kTurn1Partial),
            };
        }
        if (line.find("control_request") != std::string_view::npos &&
            line.find("interrupt") != std::string_view::npos) {
            ++interrupt_requests;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"content_block_stop","index":0}})",
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_stop"}})",
                std::string(R"({"type":"result","subtype":"success","is_error":false,"result":")") +
                    kTurn1Partial + R"("})",
            };
        }
        if (line.find(kTurn2Prompt) != std::string_view::npos) {
            ++turn2_sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"2wi-t2"}}})",
                test::make_text_delta(kTurn2Partial),
            };
        }
        return {};
    });

    bus::ManualClock clock(1'700'000'000'000ULL);
    engine::EngineConfig server_cfg;
    server_cfg.state_dir = state.path.string();
    server_cfg.game_dir = repo_root;
    server_cfg.day1_bridge_nova_clis = false;
    server_cfg.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b83d";
    server_cfg.clock_override = &clock;
    server_cfg.driver_process_host_override = &host;
    server_cfg.local_roster_window = true;

    std::uint64_t alpha_id = 0;
    std::vector<TranscriptSnapshot> settled_transcript;

    // Phases 1-4 (live): Boot 2 windows, Window A submits Turn 1, Window B interrupts Turn 1 mid-stream,
    // Window A submits Turn 2 -> both settle identically.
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
        auto pump_until = [&](auto&& pred, unsigned max_rounds = 48) {
            for (unsigned i = 0; i < max_rounds; ++i) {
                if (pred()) return true;
                pump_all(2);
            }
            return pred();
        };

        // Phase 1: Initial clean state on both windows.
        pump_all();
        test::require(win_a.ready() && win_b.ready(), "both windows became ready");
        const auto alpha_a = win_a.tab("alpha");
        const auto alpha_b = win_b.tab("alpha");
        test::require(alpha_a.session_id != 0 && alpha_a.session_id == alpha_b.session_id,
                      "both windows bound to same alpha session_id");
        alpha_id = alpha_a.session_id;
        const std::string alpha_sid = std::to_string(alpha_id);
        win_a.select(alpha_a, pump_all);
        win_b.select(alpha_b, pump_all);
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        // Phase 2: Window A submits Turn 1 -> BOTH windows observe open stream (open_turn == 1, Pulse).
        win_a.type_and_submit(alpha_a, kTurn1Prompt, pump_all);
        test::require(pump_until([&] {
                          const auto* drv = server.drivers().session(alpha_sid);
                          const auto* ta = win_a.transcript(alpha_id);
                          const auto* tb = win_b.transcript(alpha_id);
                          return turn1_sends == 1u && drv && drv->open_turn == 1 &&
                                 win_a.cursor_look(alpha_id) == sync::CursorLook::Pulse &&
                                 win_b.cursor_look(alpha_id) == sync::CursorLook::Pulse &&
                                 ta && test::is_visible_stream_prefix(ta->streaming_text(), kTurn1Partial) &&
                                 tb && test::is_visible_stream_prefix(tb->streaming_text(), kTurn1Partial);
                      }),
                      "BOTH windows observed open Turn 1 stream with Pulse cursor");
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        // Phase 3: Window B interrupts Turn 1 mid-stream via /stop -> driver receives interrupt cleanly
        // without crashing, BOTH windows settle identically (open_turn == 0, Grey, 0 outbox rows).
        win_b.type_and_submit(alpha_b, "/stop", pump_all);
        test::require(pump_until([&] {
                          const auto* drv = server.drivers().session(alpha_sid);
                          const auto* ta = win_a.transcript(alpha_id);
                          const auto* tb = win_b.transcript(alpha_id);
                          return interrupt_requests == 1u && drv && drv->open_turn == 0 && !drv->driver_down &&
                                 win_a.cursor_look(alpha_id) == sync::CursorLook::Grey &&
                                 win_b.cursor_look(alpha_id) == sync::CursorLook::Grey &&
                                 ta && ta->streaming_text().empty() && ta->committed_entries().size() == 2 &&
                                 tb && tb->streaming_text().empty() && tb->committed_entries().size() == 2 &&
                                 ta->committed_entries()[0].text == kTurn1Prompt &&
                                 ta->committed_entries()[1].text == kTurn1Partial &&
                                 tb->committed_entries()[0].text == kTurn1Prompt &&
                                 tb->committed_entries()[1].text == kTurn1Partial;
                      }),
                      "BOTH windows settled identically after Window B mid-stream interrupt");
        test::require(turn1_sends == 1u && interrupt_requests == 1u &&
                          host.spawned_specs().size() == 1u &&
                          count_pending_outbox_rows(server.store()) == 0u,
                      "interrupt caused zero crash/respawn, zero replay, and 0 pending outbox rows");
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        // Phase 4 (live): Window A submits Turn 2 -> BOTH windows observe stream and settle identically.
        win_a.type_and_submit(alpha_a, kTurn2Prompt, pump_all);
        test::require(pump_until([&] {
                          const auto* ta = win_a.transcript(alpha_id);
                          const auto* tb = win_b.transcript(alpha_id);
                          return turn2_sends == 1u && ta && tb &&
                                 win_a.cursor_look(alpha_id) == sync::CursorLook::Pulse &&
                                 win_b.cursor_look(alpha_id) == sync::CursorLook::Pulse &&
                                 test::is_visible_stream_prefix(ta->streaming_text(), kTurn2Partial) &&
                                 test::is_visible_stream_prefix(tb->streaming_text(), kTurn2Partial);
                      }),
                      "BOTH windows observed Turn 2 live stream after interrupt");
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        test::enqueue_completion(host, "alpha", kTurn2Suffix, kTurn2Full);
        test::require(pump_until([&] {
                          const auto* drv = server.drivers().session(alpha_sid);
                          const auto* ta = win_a.transcript(alpha_id);
                          const auto* tb = win_b.transcript(alpha_id);
                          return drv && drv->open_turn == 0 && drv->next_turn == 3 &&
                                 win_a.cursor_look(alpha_id) == sync::CursorLook::Grey &&
                                 win_b.cursor_look(alpha_id) == sync::CursorLook::Grey &&
                                 ta && ta->streaming_text().empty() && ta->committed_entries().size() == 4 &&
                                 tb && tb->streaming_text().empty() && tb->committed_entries().size() == 4 &&
                                 ta->committed_entries()[2].text == kTurn2Prompt &&
                                 ta->committed_entries()[3].text == kTurn2Full &&
                                 tb->committed_entries()[2].text == kTurn2Prompt &&
                                 tb->committed_entries()[3].text == kTurn2Full;
                      }),
                      "BOTH windows settled Turn 2 identically");

        settled_transcript = snapshot_transcript(win_a.transcript(alpha_id));
        verify_transcript_matches(win_b.transcript(alpha_id), settled_transcript,
                                  "Window B transcript matches Window A verbatim");
        test::require(turn1_sends == 1u && turn2_sends == 1u && interrupt_requests == 1u &&
                          host.spawned_specs().size() == 2u &&
                          count_pending_outbox_rows(server.store()) == 0u,
                      "one fresh driver after the stop, single interrupt, and 0 pending outbox rows");
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        sync_b.stop();
        server.stop_sync_channel();
    }

    // Reopen: Full server + both-window reopen preserves all 4 entries verbatim on BOTH windows
    // with zero driver spawns and zero replay.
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
                      "reopen Window A sync channel");
        WindowPeer win_a(cfg_a);
        win_a.open(link_a.window_side());

        sync::MemoryChannelPair link_b;
        sync::ServerSync sync_b(server.store(), link_b.server_side(), make_server_options());
        sync_b.set_active_connection(2);
        test::require(sync_b.start().is_ok(), "reopen Window B ServerSync");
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
        pump_all();
        test::require(win_a.ready() && win_b.ready(), "both reopened windows became ready");
        const auto alpha_a = win_a.tab("alpha");
        const auto alpha_b = win_b.tab("alpha");
        test::require(alpha_a.session_id == alpha_id && alpha_b.session_id == alpha_id,
                      "reopen preserved alpha session identity on both windows");
        win_a.select(alpha_a, pump_all);
        win_b.select(alpha_b, pump_all);
        pump_all(4);

        verify_transcript_matches(win_a.transcript(alpha_id), settled_transcript,
                                  "reopened Window A preserved all 4 entries verbatim");
        verify_transcript_matches(win_b.transcript(alpha_id), settled_transcript,
                                  "reopened Window B preserved all 4 entries verbatim");
        test::require(turn1_sends == 1u && turn2_sends == 1u && interrupt_requests == 1u &&
                          host.spawned_specs().size() == spawns_before_reopen &&
                          count_pending_outbox_rows(server.store()) == 0u,
                      "reopen had zero driver spawns, zero replay, and 0 pending outbox rows");
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        sync_b.stop();
        server.stop_sync_channel();
    }

    std::cout << "desktop two-windows interrupt sync: 4/4 phases passed\n";
}

}  // namespace

int main(int argc, char** argv) {
    try {
        if (argc < 2) {
            std::cerr << "expected the Nexus source root\n";
            return 2;
        }
        run_two_windows_interrupt_sync_test(argv[1]);
        return 0;
    } catch (const std::exception& ex) {
        std::cerr << "FAIL: " << ex.what() << "\n";
        return 1;
    }
}
