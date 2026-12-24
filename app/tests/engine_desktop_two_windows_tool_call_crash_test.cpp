#include "app/tests/spoken_entries.h"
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

constexpr char kTurn1Prompt[] = "Turn 1 from window-a: start tool call that crashes mid-flight.";
constexpr char kTurn1PreTool[] = "Turn 1 inspecting before tool ";

constexpr char kTurn2Prompt[] = "Turn 2 recovery from window-b: clean tool call + reply.";
constexpr char kTurn2PreTool[] = "Turn 2 running clean tool ";
constexpr char kTurn2FinalPartial[] = "Turn 2 recovery complete ";
constexpr char kTurn2FinalTail[] = "after clean tool result.";
constexpr char kTurn2FinalFull[] = "Turn 2 recovery complete after clean tool result.";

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

sync::ServerSync::CommandHandler make_submit_handler() {
    return sync::make_submit_prompt_command_handler(
        [](const sync::SyncCommand&, const sync::SubmitPromptRequest& req, store::Transaction& tx) {
            if (!tx.get(drivers::DriverSessionManager::kSessionKind, req.session_id)) {
                return sync::Status::make(sync::Code::NotFound, "unknown session");
            }
            return sync::Status::ok();
        });
}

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

bool transcripts_equal(const std::vector<TranscriptSnapshot>& a, const std::vector<TranscriptSnapshot>& b) {
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (a[i].kind != b[i].kind || a[i].closed != b[i].closed || a[i].text != b[i].text) {
            return false;
        }
    }
    return true;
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

    const sync::SessionStatusRecord* session_status(std::uint64_t sid) const {
        return window_.shell().session_status_for(sid);
    }

    std::optional<window::SessionStatusBanner> status_banner(std::uint64_t sid) const {
        return window_.shell().session_status_banner_for(sid);
    }

private:
    engine::UnifiedWindowEngine window_;
    std::uint64_t frame_ = 0;
    std::vector<std::uint8_t> rgba_;
};

void test_desktop_two_windows_tool_call_crash(const char* repo_root) {
    test::Scratch state("nexus-two-windows-tool-call-crash");
    (void)test::write_roster_fixtures(
        state.path,
        R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true}]})");

    unsigned sends = 0;
    test::PerSessionMockHost host([&](const std::string& seat, std::string_view line) -> std::vector<std::string> {
        if (seat != "alpha") return {};
        if (line.find(kTurn1Prompt) != std::string_view::npos) {
            ++sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"2wtcc-t1"}}})",
                test::make_text_delta(kTurn1PreTool),
            };
        }
        if (line.find(kTurn2Prompt) != std::string_view::npos) {
            ++sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"2wtcc-t2"}}})",
                test::make_text_delta(kTurn2PreTool),
            };
        }
        return {};
    });

    bus::ManualClock clock(1'700'000'000'000ULL);

    engine::EngineConfig server_cfg;
    server_cfg.state_dir = state.path.string();
    server_cfg.game_dir = repo_root;
    server_cfg.day1_bridge_nova_clis = false;
    server_cfg.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b8ff";
    server_cfg.clock_override = &clock;
    server_cfg.driver_process_host_override = &host;
    server_cfg.local_roster_window = true;

    engine::EngineConfig cfg_a = server_cfg;
    cfg_a.sync_client_id = "window-a";
    cfg_a.roster_selection_path = (state.path / "selection-a.bin").string();

    engine::EngineConfig cfg_b = server_cfg;
    cfg_b.sync_client_id = "window-b";
    cfg_b.roster_selection_path = (state.path / "selection-b.bin").string();

    std::uint64_t alpha_id = 0;
    std::vector<TranscriptSnapshot> expected_recovered;

    // Phases 1-3: Boot 2 windows, mid-tool crash on Turn 1, clean recovery Turn 2 from Window B.
    {
        engine::UnifiedServerEngine server(server_cfg);
        test::require(server.open().ok(), "open UnifiedServerEngine");

        sync::MemoryChannelPair link_a;
        sync::MemoryChannelPair link_b;
        test::require(server.start_sync_channel(link_a.server_side(), make_server_options()).ok(),
                      "start sync channel for window-a");

        sync::ServerSync sync_b(server.store(), link_b.server_side(), make_server_options());
        sync_b.set_active_connection(2);
        sync_b.set_command_handler(make_submit_handler());
        test::require(sync_b.start().is_ok(), "start ServerSync for window-b");

        WindowPeer win_a(cfg_a);
        WindowPeer win_b(cfg_b);
        win_a.open(link_a.window_side());
        win_b.open(link_b.window_side());

        auto pump_all = [&](unsigned rounds = 12) {
            for (unsigned i = 0; i < rounds; ++i) {
                (void)server.tick_bus();
                server.pump_sync();
                test::require(sync_b.tick().is_ok(), "tick Window B ServerSync");
                win_a.render_frame();
                win_b.render_frame();
            }
        };

        for (unsigned i = 0; i < 64 && (!win_a.ready() || !win_b.ready()); ++i) {
            pump_all(1);
        }
        test::require(win_a.ready() && win_b.ready(), "Phase 1: both desktop windows synchronized");

        // Phase 1: Both windows view alpha in clean baseline state.
        const auto alpha_a = win_a.tab("alpha");
        const auto alpha_b = win_b.tab("alpha");
        test::require(alpha_a.session_id != 0 && alpha_a.session_id == alpha_b.session_id,
                      "Phase 1: both windows resolved identical alpha session_id");
        alpha_id = alpha_a.session_id;
        const std::string alpha_sid = std::to_string(alpha_id);
        win_a.select(alpha_a, [&] { pump_all(); });
        win_b.select(alpha_b, [&] { pump_all(); });
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        auto wait_both_stream = [&](std::string_view expected_prefix, const char* label) {
            for (unsigned i = 0; i < 64; ++i) {
                pump_all(1);
                const auto* va = win_a.transcript(alpha_id);
                const auto* vb = win_b.transcript(alpha_id);
                if (va && vb &&
                    test::is_visible_stream_prefix(va->streaming_text(), expected_prefix) &&
                    test::is_visible_stream_prefix(vb->streaming_text(), expected_prefix) &&
                    win_a.cursor_look(alpha_id) == sync::CursorLook::Pulse &&
                    win_b.cursor_look(alpha_id) == sync::CursorLook::Pulse) {
                    return;
                }
            }
            throw std::runtime_error(label);
        };

        // Phase 2: Window A submits Turn 1 -> pre-tool text + tool_use -> inject crash (exit 137) mid-tool.
        win_a.type_and_submit(alpha_a, kTurn1Prompt, [&] { pump_all(4); });
        wait_both_stream(kTurn1PreTool, "Phase 2: Turn 1 pre-tool text streamed on both windows");
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        host.enqueue_stdout(
            "alpha",
            R"({"type":"assistant","message":{"id":"2wtcc-a1","content":[{"type":"tool_use","id":"toolu_crash_1","name":"Bash","input":{"command":"sleep 999"}}]}})");
        for (unsigned i = 0; i < 64; ++i) {
            pump_all(1);
            const auto* va = win_a.transcript(alpha_id);
            const auto* vb = win_b.transcript(alpha_id);
            if (va && vb && va->streaming_text().empty() && vb->streaming_text().empty() &&
                nexus::app::test::spoken(*va).size() == 2u && nexus::app::test::spoken(*vb).size() == 2u &&
                nexus::app::test::spoken(*va).back().text == kTurn1PreTool &&
                nexus::app::test::spoken(*vb).back().text == kTurn1PreTool) {
                break;
            }
        }
        test::require(server.drivers().session(alpha_sid)->open_turn == 1 &&
                          win_a.cursor_look(alpha_id) == sync::CursorLook::Pulse &&
                          win_b.cursor_look(alpha_id) == sync::CursorLook::Pulse,
                      "Phase 2: tool_use in flight on both windows before crash");
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        // Inject driver crash mid-tool-call (before tool_result).
        host.inject_exit("alpha", 137);
        for (unsigned i = 0; i < 64; ++i) {
            pump_all(1);
            const auto* sta = win_a.session_status(alpha_id);
            const auto* stb = win_b.session_status(alpha_id);
            if (sta && stb && sta->driver_down && sta->has_terminal_error &&
                stb->driver_down && stb->has_terminal_error &&
                sta->last_exit_status.value_or(0) == 137 &&
                stb->last_exit_status.value_or(0) == 137) {
                break;
            }
        }
        {
            const auto* sta = win_a.session_status(alpha_id);
            const auto* stb = win_b.session_status(alpha_id);
            const auto ba = win_a.status_banner(alpha_id);
            const auto bb = win_b.status_banner(alpha_id);
            test::require(sta && stb && sta->driver_down && sta->has_terminal_error &&
                              stb->driver_down && stb->has_terminal_error &&
                              sta->last_exit_status.value_or(0) == 137 &&
                              stb->last_exit_status.value_or(0) == 137 &&
                              ba.has_value() && ba->active && bb.has_value() && bb->active,
                          "Phase 2: both windows synchronously reflected exit-137 crash + active banner");
            test::require(win_a.cursor_look(alpha_id) != sync::CursorLook::Pulse &&
                              win_b.cursor_look(alpha_id) != sync::CursorLook::Pulse &&
                              count_pending_outbox_rows(server.store()) == 0 &&
                              host.spawned_specs().size() == 1u,
                          "Phase 2: both windows settled cursor (!= Pulse), 0 outbox rows, 1 spawn");
        }
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        // Phase 3: Window B submits recovery Turn 2 (clean tool_use + tool_result + reply) -> fresh driver #2.
        const std::size_t before_t2 = nexus::app::test::spoken(*win_a.transcript(alpha_id)).size();
        win_b.type_and_submit(alpha_b, kTurn2Prompt, [&] { pump_all(4); });
        test::require(sends == 2u && host.spawned_specs().size() == 2u,
                      "Phase 3: recovery Turn 2 spawned fresh driver #2");
        wait_both_stream(kTurn2PreTool, "Phase 3: Turn 2 pre-tool text streamed on both windows");

        host.enqueue_stdout(
            "alpha",
            R"({"type":"assistant","message":{"id":"2wtcc-a2","content":[{"type":"tool_use","id":"toolu_ok_2","name":"Bash","input":{"command":"echo ok"}}]}})");
        for (unsigned i = 0; i < 64; ++i) {
            pump_all(1);
            const auto* va = win_a.transcript(alpha_id);
            const auto* vb = win_b.transcript(alpha_id);
            if (va && vb && va->streaming_text().empty() && vb->streaming_text().empty() &&
                nexus::app::test::spoken(*va).size() == before_t2 + 2u &&
                nexus::app::test::spoken(*vb).size() == before_t2 + 2u &&
                nexus::app::test::spoken(*va).back().text == kTurn2PreTool &&
                nexus::app::test::spoken(*vb).back().text == kTurn2PreTool) {
                break;
            }
        }
        host.enqueue_stdout(
            "alpha",
            R"({"type":"user","message":{"content":[{"type":"tool_result","tool_use_id":"toolu_ok_2","is_error":false,"content":"ok"}]}})");
        host.enqueue_stdout(
            "alpha",
            R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"2wtcc-t2m2"}}})");
        host.enqueue_stdout("alpha", test::make_text_delta(kTurn2FinalPartial));
        wait_both_stream(kTurn2FinalPartial, "Phase 3: Turn 2 final reply streamed on both windows");
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        test::enqueue_completion(host, "alpha", kTurn2FinalTail, kTurn2FinalFull);
        pump_all();

        {
            const auto* sta = win_a.session_status(alpha_id);
            const auto* stb = win_b.session_status(alpha_id);
            const auto ba = win_a.status_banner(alpha_id);
            const auto bb = win_b.status_banner(alpha_id);
            test::require(sta && stb && !sta->driver_down && !sta->has_terminal_error &&
                              !stb->driver_down && !stb->has_terminal_error &&
                              (!ba.has_value() || !ba->active) && (!bb.has_value() || !bb->active) &&
                              win_a.cursor_look(alpha_id) == sync::CursorLook::Grey &&
                              win_b.cursor_look(alpha_id) == sync::CursorLook::Grey &&
                              count_pending_outbox_rows(server.store()) == 0,
                          "Phase 3: both windows cleared crash banner and settled cleanly (Grey, 0 outbox)");
        }
        const auto snap_a = snapshot_transcript(win_a.transcript(alpha_id));
        const auto snap_b = snapshot_transcript(win_b.transcript(alpha_id));
        test::require(transcripts_equal(snap_a, snap_b) &&
                          snap_a.size() == before_t2 + 3u &&
                          snap_a[0].text == kTurn1Prompt &&
                          snap_a[before_t2].text == kTurn2Prompt &&
                          snap_a[before_t2 + 1].text == kTurn2PreTool &&
                          snap_a.back().text == kTurn2FinalFull && snap_a.back().closed,
                      "Phase 3: both windows hold identical recovered transcript");
        expected_recovered = snap_a;
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        sync_b.stop();
        server.stop_sync_channel();
    }

    // Phase 4: Full server + both-window reopen preserves recovered transcript & cleared error state verbatim.
    {
        engine::UnifiedServerEngine server(server_cfg);
        test::require(server.open().ok(), "Phase 4: reopen UnifiedServerEngine");

        sync::MemoryChannelPair link_a;
        sync::MemoryChannelPair link_b;
        test::require(server.start_sync_channel(link_a.server_side(), make_server_options()).ok(),
                      "Phase 4: restart sync channel for window-a");

        sync::ServerSync sync_b(server.store(), link_b.server_side(), make_server_options());
        sync_b.set_active_connection(3);
        sync_b.set_command_handler(make_submit_handler());
        test::require(sync_b.start().is_ok(), "Phase 4: restart ServerSync for window-b");

        WindowPeer win_a(cfg_a);
        WindowPeer win_b(cfg_b);
        win_a.open(link_a.window_side());
        win_b.open(link_b.window_side());

        auto pump_all = [&](unsigned rounds = 12) {
            for (unsigned i = 0; i < rounds; ++i) {
                (void)server.tick_bus();
                server.pump_sync();
                test::require(sync_b.tick().is_ok(), "Phase 4: tick Window B ServerSync");
                win_a.render_frame();
                win_b.render_frame();
            }
        };

        for (unsigned i = 0; i < 64 && (!win_a.ready() || !win_b.ready()); ++i) {
            pump_all(1);
        }
        test::require(win_a.ready() && win_b.ready(), "Phase 4: both reopened windows synchronized");

        const auto alpha_a = win_a.tab("alpha");
        const auto alpha_b = win_b.tab("alpha");
        test::require(alpha_a.session_id == alpha_id && alpha_b.session_id == alpha_id,
                      "Phase 4: both reopened windows resolved identical alpha session_id");
        win_a.select(alpha_a, [&] { pump_all(); });
        win_b.select(alpha_b, [&] { pump_all(); });

        test::require(transcripts_equal(snapshot_transcript(win_a.transcript(alpha_id)), expected_recovered) &&
                          transcripts_equal(snapshot_transcript(win_b.transcript(alpha_id)), expected_recovered),
                      "Phase 4: both reopened windows preserved recovered transcript verbatim");
        const auto* sta = win_a.session_status(alpha_id);
        const auto* stb = win_b.session_status(alpha_id);
        test::require((!sta || !sta->has_terminal_error) &&
                          (!stb || !stb->has_terminal_error),
                      "Phase 4: cleared terminal error state preserved on both reopened windows");
        test::require(sends == 2u && host.spawned_specs().size() == 2u,
                      "Phase 4: zero duplicate driver spawns or prompt replay");
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        sync_b.stop();
        server.stop_sync_channel();
    }
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::cerr << "usage: " << argv[0] << " <repo-root>\n";
        return 2;
    }
    try {
        test_desktop_two_windows_tool_call_crash(argv[1]);
    } catch (const std::exception& ex) {
        std::cerr << "FAIL: " << ex.what() << "\n";
        return 1;
    }
    std::cout << "PASS: app_engine_desktop_two_windows_tool_call_crash_test\n";
    return 0;
}
