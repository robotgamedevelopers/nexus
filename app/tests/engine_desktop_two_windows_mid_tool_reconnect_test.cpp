#include "app/tests/spoken_entries.h"
#include "desktop_test_harness.h"

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {

using namespace nexus::app;
namespace ci = nexus::core::interface;
namespace test = nexus::app::test;

constexpr char kTurn1Prompt[] = "Turn 1 from Window A: run a tool call across Window A disconnect.";
constexpr char kPreToolText[] = "Running tool check before Window A drops ";
constexpr char kPostToolPartial[] = "Post-tool progress streamed while Window A was offline ";
constexpr char kPostToolSuffix[] = "and finished after reconnect.";
constexpr char kPostToolFull[] =
    "Post-tool progress streamed while Window A was offline and finished after reconnect.";

constexpr char kTurn2Prompt[] = "Turn 2 from Window A after mid-tool reconnect.";
constexpr char kTurn2Partial[] = "Turn 2 live stream after reconnect ";
constexpr char kTurn2Suffix[] = "settled cleanly.";
constexpr char kTurn2Full[] = "Turn 2 live stream after reconnect settled cleanly.";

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
    out.reserve(nexus::app::test::spoken(*tx).size());
    for (const auto& entry : nexus::app::test::spoken(*tx)) {
        out.push_back(TranscriptSnapshot{entry.kind, entry.closed, entry.text});
    }
    return out;
}

void verify_transcript_matches(const window::SessionTranscript* tx,
                               const std::vector<TranscriptSnapshot>& expected,
                               const char* label) {
    test::require(tx != nullptr && tx->streaming_text().empty(), label);
    const auto& entries = nexus::app::test::spoken(*tx);
    test::require(entries.size() == expected.size(), label);
    for (std::size_t i = 0; i < expected.size(); ++i) {
        test::require(entries[i].kind == expected[i].kind &&
                          entries[i].closed == expected[i].closed &&
                          entries[i].text == expected[i].text,
                      label);
    }
}

void test_two_windows_mid_tool_reconnect(const char* repo_root) {
    test::Scratch state("nexus-2w-mtr");
    test::write_roster_fixtures(
        state.path,
        R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true}]})");

    unsigned turn1_sends = 0;
    unsigned turn2_sends = 0;
    test::PerSessionMockHost host([&](const std::string& seat, std::string_view line) -> std::vector<std::string> {
        if (seat != "alpha") return {};
        if (line.find(kTurn1Prompt) != std::string_view::npos) {
            ++turn1_sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"2wmtr-m1"}}})",
                test::make_text_delta(kPreToolText),
            };
        }
        if (line.find(kTurn2Prompt) != std::string_view::npos) {
            ++turn2_sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"2wmtr-m3"}}})",
                test::make_text_delta(kTurn2Partial),
            };
        }
        return {};
    });

    bus::ManualClock clock;
    engine::EngineConfig server_cfg;
    server_cfg.state_dir = state.path.string();
    server_cfg.game_dir = repo_root;
    server_cfg.day1_bridge_nova_clis = false;
    server_cfg.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b995";
    server_cfg.clock_override = &clock;
    server_cfg.driver_process_host_override = &host;
    server_cfg.local_roster_window = true;

    std::uint64_t alpha_id = 0;
    std::vector<TranscriptSnapshot> settled_transcript;

    // Phases 1-4 (pre-reopen): Two simultaneous windows on alpha across mid-tool Window A disconnect/reconnect + Turn 2.
    {
        engine::UnifiedServerEngine server(server_cfg);
        test::require(server.open().ok(), "open UnifiedServerEngine");

        engine::EngineConfig cfg_a = server_cfg;
        cfg_a.sync_client_id = "window-a";
        cfg_a.roster_selection_path = (state.path / "selection-a.bin").string();

        engine::EngineConfig cfg_b = server_cfg;
        cfg_b.sync_client_id = "window-b";
        cfg_b.roster_selection_path = (state.path / "selection-b.bin").string();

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

        std::unique_ptr<sync::MemoryChannelPair> link_a;
        std::unique_ptr<WindowPeer> win_a;

        auto pump_all = [&](unsigned rounds = 8) {
            for (unsigned r = 0; r < rounds; ++r) {
                server.pump_sync();
                test::require(sync_b.tick().is_ok(), "tick Window B ServerSync");
                if (win_a) win_a->render_frame();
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

        auto connect_win_a = [&]() {
            link_a = std::make_unique<sync::MemoryChannelPair>();
            test::require(server.start_sync_channel(link_a->server_side(), make_server_options()).ok(),
                          "connect Window A sync channel");
            win_a = std::make_unique<WindowPeer>(cfg_a);
            win_a->open(link_a->window_side());
            pump_all();
            test::require(win_a->ready(), "Window A became ready");
        };

        auto disconnect_win_a = [&]() {
            server.stop_sync_channel();
            win_a.reset();
            link_a.reset();
            test::require(server.server_sync() == nullptr, "Window A disconnected cleanly");
        };

        // Phase 1: Boot both windows viewing alpha, clean baseline.
        connect_win_a();
        test::require(pump_until([&] { return win_b.ready(); }), "Window B became ready");

        const auto alpha_a = win_a->tab("alpha");
        const auto alpha_b = win_b.tab("alpha");
        test::require(alpha_a.session_id != 0 && alpha_a.session_id == alpha_b.session_id,
                      "both windows bound to identical alpha session_id");
        alpha_id = alpha_a.session_id;
        const std::string alpha_sid = std::to_string(alpha_id);

        win_a->select(alpha_a, [&] { pump_all(3); });
        win_b.select(alpha_b, [&] { pump_all(3); });
        test::require(win_a->cursor_look(alpha_id) == sync::CursorLook::Grey &&
                          win_b.cursor_look(alpha_id) == sync::CursorLook::Grey,
                      "clean baseline cursors on both windows");
        win_a->verify_render_clean();
        win_b.verify_render_clean();

        // Phase 2: Window A submits Turn 1 -> pre-tool text + tool_use -> both observe live progress -> disconnect A.
        win_a->type_and_submit(alpha_a, kTurn1Prompt, [&] { pump_all(4); });
        test::require(pump_until([&] {
                          const auto* drv = server.drivers().session(alpha_sid);
                          const auto* ta = win_a->transcript(alpha_id);
                          const auto* tb = win_b.transcript(alpha_id);
                          return turn1_sends == 1u && drv && drv->open_turn == 1 &&
                                 win_a->cursor_look(alpha_id) == sync::CursorLook::Pulse &&
                                 win_b.cursor_look(alpha_id) == sync::CursorLook::Pulse &&
                                 ta && test::is_visible_stream_prefix(ta->streaming_text(), kPreToolText) &&
                                 tb && test::is_visible_stream_prefix(tb->streaming_text(), kPreToolText);
                      }),
                      "BOTH windows observed pre-tool live stream and Pulse cursor");
        win_a->verify_render_clean();
        win_b.verify_render_clean();

        host.enqueue_stdout(
            "alpha",
            R"({"type":"assistant","message":{"id":"2wmtr-tool","content":[{"type":"tool_use","id":"toolu_2wmtr_1","name":"Bash","input":{"command":"git status"}}]}})");
        test::require(pump_until([&] {
                          const auto* drv = server.drivers().session(alpha_sid);
                          const auto* ta = win_a->transcript(alpha_id);
                          const auto* tb = win_b.transcript(alpha_id);
                          return drv && drv->open_turn == 1 &&
                                 win_a->cursor_look(alpha_id) == sync::CursorLook::Pulse &&
                                 win_b.cursor_look(alpha_id) == sync::CursorLook::Pulse &&
                                 ta && ta->streaming_text().empty() && nexus::app::test::spoken(*ta).size() == 2u &&
                                 tb && tb->streaming_text().empty() && nexus::app::test::spoken(*tb).size() == 2u &&
                                 nexus::app::test::spoken(*ta)[1].text == kPreToolText &&
                                 nexus::app::test::spoken(*tb)[1].text == kPreToolText;
                      }),
                      "BOTH windows observed tool_use sealing pre-tool text with open_turn == 1");
        win_a->verify_render_clean();
        win_b.verify_render_clean();

        // Disconnect Window A mid-tool-call while Window B stays continuously connected.
        disconnect_win_a();
        pump_all(4);

        // Phase 3: Emit tool_result + post-tool chunk while Window A is offline -> Window B sees live stream ->
        // reconnect Window A mid-stream -> finish Turn 1 -> both converge identically with spawned_specs == 1.
        host.enqueue_stdout(
            "alpha",
            R"({"type":"user","message":{"content":[{"type":"tool_result","tool_use_id":"toolu_2wmtr_1","is_error":false,"content":"clean"}]}})");
        host.enqueue_stdout(
            "alpha",
            R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"2wmtr-m2"}}})");
        host.enqueue_stdout("alpha", test::make_text_delta(kPostToolPartial));
        test::require(pump_until([&] {
                          const auto* drv = server.drivers().session(alpha_sid);
                          const auto* tb = win_b.transcript(alpha_id);
                          return drv && drv->open_turn == 1 &&
                                 win_b.cursor_look(alpha_id) == sync::CursorLook::Pulse &&
                                 tb && test::is_visible_stream_prefix(tb->streaming_text(), kPostToolPartial);
                      }),
                      "Window B observed post-tool live stream while Window A was disconnected");
        win_b.verify_render_clean();

        // Reconnect Window A mid-stream.
        connect_win_a();
        const auto alpha_a2 = win_a->tab("alpha");
        test::require(alpha_a2.session_id == alpha_id, "reconnected Window A preserved alpha session_id");
        win_a->select(alpha_a2, [&] { pump_all(3); });
        test::require(pump_until([&] {
                          const auto* ta = win_a->transcript(alpha_id);
                          return win_a->cursor_look(alpha_id) == sync::CursorLook::Pulse &&
                                 ta && test::is_visible_stream_prefix(ta->streaming_text(), kPostToolPartial);
                      }),
                      "reconnected Window A caught up to live post-tool stream mid-turn");
        win_a->verify_render_clean();
        win_b.verify_render_clean();

        // Finish Turn 1 -> BOTH windows converge identically.
        test::enqueue_completion(host, "alpha", kPostToolSuffix, kPostToolFull);
        test::require(pump_until([&] {
                          const auto* drv = server.drivers().session(alpha_sid);
                          const auto* ta = win_a->transcript(alpha_id);
                          const auto* tb = win_b.transcript(alpha_id);
                          return drv && drv->open_turn == 0 && drv->next_turn == 2 &&
                                 win_a->cursor_look(alpha_id) == sync::CursorLook::Grey &&
                                 win_b.cursor_look(alpha_id) == sync::CursorLook::Grey &&
                                 ta && ta->streaming_text().empty() && nexus::app::test::spoken(*ta).size() == 3u &&
                                 tb && tb->streaming_text().empty() && nexus::app::test::spoken(*tb).size() == 3u &&
                                 nexus::app::test::spoken(*ta)[0].text == kTurn1Prompt &&
                                 nexus::app::test::spoken(*ta)[1].text == kPreToolText &&
                                 nexus::app::test::spoken(*ta)[2].text == kPostToolFull &&
                                 nexus::app::test::spoken(*tb)[2].text == kPostToolFull;
                      }),
                      "BOTH windows converged identically on Turn 1 settlement after mid-tool reconnect");
        test::require(host.spawned_specs().size() == 1u && turn1_sends == 1u &&
                          count_pending_outbox_rows(server.store()) == 0u,
                      "single driver spawn and zero pending outbox rows after Turn 1");
        win_a->verify_render_clean();
        win_b.verify_render_clean();

        // Phase 4 (live): Window A submits Turn 2 -> BOTH windows stream and settle identically (spawned_specs == 1).
        win_a->type_and_submit(alpha_a2, kTurn2Prompt, [&] { pump_all(4); });
        test::require(pump_until([&] {
                          const auto* drv = server.drivers().session(alpha_sid);
                          const auto* ta = win_a->transcript(alpha_id);
                          const auto* tb = win_b.transcript(alpha_id);
                          return turn2_sends == 1u && drv && drv->open_turn == 2 &&
                                 win_a->cursor_look(alpha_id) == sync::CursorLook::Pulse &&
                                 win_b.cursor_look(alpha_id) == sync::CursorLook::Pulse &&
                                 ta && test::is_visible_stream_prefix(ta->streaming_text(), kTurn2Partial) &&
                                 tb && test::is_visible_stream_prefix(tb->streaming_text(), kTurn2Partial);
                      }),
                      "BOTH windows observed Turn 2 live stream");
        win_a->verify_render_clean();
        win_b.verify_render_clean();

        test::enqueue_completion(host, "alpha", kTurn2Suffix, kTurn2Full);
        test::require(pump_until([&] {
                          const auto* drv = server.drivers().session(alpha_sid);
                          const auto* ta = win_a->transcript(alpha_id);
                          const auto* tb = win_b.transcript(alpha_id);
                          return drv && drv->open_turn == 0 && drv->next_turn == 3 &&
                                 win_a->cursor_look(alpha_id) == sync::CursorLook::Grey &&
                                 win_b.cursor_look(alpha_id) == sync::CursorLook::Grey &&
                                 ta && ta->streaming_text().empty() && nexus::app::test::spoken(*ta).size() == 5u &&
                                 tb && tb->streaming_text().empty() && nexus::app::test::spoken(*tb).size() == 5u &&
                                 nexus::app::test::spoken(*ta)[3].text == kTurn2Prompt &&
                                 nexus::app::test::spoken(*ta)[4].text == kTurn2Full;
                      }),
                      "BOTH windows settled Turn 2 identically");

        settled_transcript = snapshot_transcript(win_a->transcript(alpha_id));
        verify_transcript_matches(win_b.transcript(alpha_id), settled_transcript,
                                  "Window B transcript matches Window A verbatim");
        test::require(host.spawned_specs().size() == 1u && turn1_sends == 1u && turn2_sends == 1u &&
                          count_pending_outbox_rows(server.store()) == 0u,
                      "single driver spawn and exact single delivery for Turn 1 and Turn 2");
        win_a->verify_render_clean();
        win_b.verify_render_clean();

        sync_b.stop();
        server.stop_sync_channel();
    }

    // Phase 4 (reopen): Full server + both-window reopen preserves all entries verbatim with zero spawns/replay.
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

        auto pump_until = [&](auto&& pred, unsigned max_rounds = 48) {
            for (unsigned i = 0; i < max_rounds; ++i) {
                if (pred()) return true;
                pump_all(2);
            }
            return pred();
        };

        test::require(pump_until([&] { return win_a.ready() && win_b.ready(); }),
                      "both reopened windows reached ready state");

        const auto alpha_a = win_a.tab("alpha");
        const auto alpha_b = win_b.tab("alpha");
        test::require(alpha_a.session_id == alpha_id && alpha_b.session_id == alpha_id,
                      "reopened windows preserved alpha session_id");

        win_a.select(alpha_a, [&] { pump_all(3); });
        win_b.select(alpha_b, [&] { pump_all(3); });

        test::require(pump_until([&] {
                          const auto* ta = win_a.transcript(alpha_id);
                          const auto* tb = win_b.transcript(alpha_id);
                          return ta && nexus::app::test::spoken(*ta).size() == settled_transcript.size() &&
                                 tb && nexus::app::test::spoken(*tb).size() == settled_transcript.size();
                      }),
                      "both reopened windows loaded full settled transcript");

        verify_transcript_matches(win_a.transcript(alpha_id), settled_transcript,
                                  "reopened Window A transcript matches verbatim");
        verify_transcript_matches(win_b.transcript(alpha_id), settled_transcript,
                                  "reopened Window B transcript matches verbatim");
        test::require(host.spawned_specs().size() == spawns_before_reopen &&
                          turn1_sends == 1u && turn2_sends == 1u &&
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
        std::cerr << "usage: app_engine_desktop_two_windows_mid_tool_reconnect_test <repo_root>\n";
        return 2;
    }
    try {
        test_two_windows_mid_tool_reconnect(argv[1]);
        std::cout << "app_engine_desktop_two_windows_mid_tool_reconnect_test: PASS\n";
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "app_engine_desktop_two_windows_mid_tool_reconnect_test: FAIL: " << e.what() << "\n";
        return 1;
    }
}
