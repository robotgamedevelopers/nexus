#include "desktop_test_harness.h"

#include <iostream>
#include <string>
#include <string_view>
#include <vector>

namespace {

using namespace nexus::app;
using namespace nexus::app::test;

constexpr char kTurn1Prompt[] = "Turn 1: live window handover while ToolCall is in flight.";
constexpr char kPreToolText[] = "Running tool before window handover ";
constexpr char kPostToolPartial[] = "Tool completed after handover ";
constexpr char kPostToolSuffix[] = "cleanly.";
constexpr char kPostToolFull[] = "Tool completed after handover cleanly.";

sync::ServerOptions make_sync_options() {
    sync::ServerOptions options;
    options.expose_kind = [](std::string_view kind) {
        return kind == "roster" || kind == sync::kKindSessionCursor ||
               kind == sync::kKindSessionStatus || kind == sync::kKindSessionTranscript ||
               kind == sync::kKindSessionPromptQueue || kind == sync::kKindSessionName ||
               kind == sync::kKindSessionAgents || kind == sync::kKindSessionMeter ||
               kind == sync::kKindSessionWaits;
    };
    return options;
}

class HandoverDesktop {
public:
    HandoverDesktop(engine::UnifiedServerEngine& server,
                    const engine::EngineConfig& config,
                    const std::vector<std::uint8_t>& handover_blob)
        : server_(server), window_(config) {
        require(server_.start_sync_channel(link_.server_side(), make_sync_options()).ok(),
                "restart local WindowSync server for handed-over window");
        require(window_.open(&link_.window_side(), /*await_handover=*/true).ok(),
                "open handed-over desktop window awaiting handover");
        require(window_.restore_handover(handover_blob).ok(),
                "restore window handover blob");
        pump();
        require(window_.window_sync() && window_.window_sync()->ready(),
                "handed-over desktop WindowSync became ready");
    }
    ~HandoverDesktop() { server_.stop_sync_channel(); }

    void render_once() {
        require(window_.render_surface_rgba("game/sprint/dashboard.star", "build_sprint_dashboard",
                                            "", ++frame_, 640, 360, rgba_, 1.0f, nullptr, true)
                    .ok(),
                "render handed-over desktop frame");
    }

    void pump(unsigned rounds = 8) {
        for (unsigned i = 0; i < rounds; ++i) {
            server_.pump_sync();
            render_once();
        }
    }

    template <class Pred>
    bool pump_until(Pred&& pred, unsigned max_rounds = 48) {
        for (unsigned i = 0; i < max_rounds; ++i) {
            if (pred()) return true;
            server_.pump_sync();
            render_once();
        }
        return pred();
    }

    window::TabState tab(std::string_view title) const {
        for (const auto& t : window_.shell().tab_strip().tabs()) {
            if (t.group == window::TabGroup::Ai && t.title == title) return t;
        }
        throw std::runtime_error("configured AI tab did not appear in handed-over window");
    }

    void verify_render_clean() {
        const auto frame = window_.shell().render_active_frame(++frame_, window_.window_sync());
        require(!frame.arena_overflow && !frame.locked && !frame.content_blanked &&
                    frame.node_count > 0u && frame.cmd_count > 0u,
                "handed-over render_active_frame clean");
    }

    window::WindowShell& shell() { return window_.shell(); }
    const window::SessionTranscript* transcript(std::uint64_t id) const {
        return window_.shell().find_transcript_for_session(id);
    }

private:
    engine::UnifiedServerEngine& server_;
    sync::MemoryChannelPair link_;
    engine::UnifiedWindowEngine window_;
    std::vector<std::uint8_t> rgba_;
    std::uint64_t frame_ = 0;
};

void test_live_window_handover_mid_tool_call(const char* repo_root) {
    Scratch state("nexus-tcho");
    write_roster_fixtures(
        state.path,
        R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true}]})");

    unsigned sends = 0;
    PerSessionMockHost host([&](const std::string& seat, std::string_view line) -> std::vector<std::string> {
        if (seat == "alpha" && line.find(kTurn1Prompt) != std::string_view::npos) {
            ++sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"tcho-m1"}}})",
                make_text_delta(kPreToolText),
            };
        }
        return {};
    });

    bus::ManualClock clock;
    engine::EngineConfig config;
    config.state_dir = state.path.string();
    config.game_dir = repo_root;
    config.day1_bridge_nova_clis = false;
    config.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b818";
    config.clock_override = &clock;
    config.driver_process_host_override = &host;
    config.local_roster_window = true;

    std::uint64_t alpha_id = 0;
    {
        engine::UnifiedServerEngine server(config);
        const auto opening = server.open();
        if (!opening.ok()) throw std::runtime_error("fresh server: " + opening.what);

        std::vector<std::uint8_t> window_handover_blob;
        // 1 & 2. Boot Window 1, submit Turn 1, emit ToolCall, save handover while ToolCall is in flight.
        {
            Desktop desktop1(server, config);
            const auto alpha = desktop1.tab("alpha");
            alpha_id = alpha.session_id;
            const std::string alpha_sid = std::to_string(alpha_id);
            require(alpha_id != 0, "alpha has a valid primary session");
            desktop1.select(alpha);
            desktop1.verify_render_clean();

            desktop1.type_and_submit(alpha, kTurn1Prompt);
            const auto* pre = wait_for_stream(desktop1, alpha_id);
            require(sends == 1u && pre && is_visible_stream_prefix(pre->streaming_text(), kPreToolText),
                    "turn 1 displayed pre-tool streaming prefix");

            host.enqueue_stdout(
                "alpha",
                R"({"type":"assistant","message":{"id":"tcho-tool","content":[{"type":"tool_use","id":"toolu_ho","name":"Bash","input":{"command":"ctest"}}]}})");
            require(desktop1.pump_until([&] {
                        const auto* drv = server.drivers().session(alpha_sid);
                        const auto cs = desktop1.shell().cursor_for_session(alpha_id).state();
                        const auto* view = desktop1.transcript(alpha_id);
                        return drv && drv->open_turn == 1 && cs.look == sync::CursorLook::Pulse &&
                               view && view->streaming_text().empty() &&
                               view->committed_entries().size() == 2 &&
                               view->committed_entries()[1].text == kPreToolText;
                    }),
                    "ToolCall sealed pre-tool text while keeping turn 1 open and Pulse");
            desktop1.verify_render_clean();

            store::Bytes sync_blob;
            require(desktop1.window_sync()->save_handover(sync_blob, true).is_ok() && !sync_blob.empty(),
                    "WindowSync::save_handover serialized live replica mid-ToolCall");
            require(desktop1.window().save_handover(window_handover_blob).ok() &&
                        !window_handover_blob.empty(),
                    "UnifiedWindowEngine::save_handover serialized live window mid-ToolCall");
        }
        // Window 1 torn down; restore into Window 2 on the same live server while ToolCall is still in flight.
        const std::string alpha_sid = std::to_string(alpha_id);
        {
            HandoverDesktop desktop2(server, config, window_handover_blob);
            const auto alpha2 = desktop2.tab("alpha");
            require(alpha2.session_id == alpha_id, "handed-over Window 2 retained alpha session identity");
            require(desktop2.pump_until([&] {
                        const auto* drv = server.drivers().session(alpha_sid);
                        const auto cs = desktop2.shell().cursor_for_session(alpha_id).state();
                        const auto* view = desktop2.transcript(alpha_id);
                        return drv && drv->open_turn == 1 && cs.look == sync::CursorLook::Pulse &&
                               view && view->streaming_text().empty() &&
                               view->committed_entries().size() == 2 &&
                               view->committed_entries()[0].text == kTurn1Prompt &&
                               view->committed_entries()[1].text == kPreToolText;
                    }),
                    "handed-over Window 2 preserved open_turn == 1, Pulse, and pre-tool text");
            desktop2.verify_render_clean();
            require(sends == 1u && host.spawned_specs().size() == 1u,
                    "live handover mid-ToolCall did not replay Turn 1");

            // 3. Emit ToolResult + post-tool text + Done -> Window 2 settles Turn 1 cleanly.
            host.enqueue_stdout(
                "alpha",
                R"({"type":"user","message":{"content":[{"type":"tool_result","tool_use_id":"toolu_ho","is_error":false,"content":"ok"}]}})");
            host.enqueue_stdout(
                "alpha",
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"tcho-m2"}}})");
            host.enqueue_stdout("alpha", make_text_delta(kPostToolPartial));
            const auto* post = wait_for_stream(desktop2, alpha_id);
            require(post && is_visible_stream_prefix(post->streaming_text(), kPostToolPartial),
                    "Window 2 received post-tool streaming prefix");
            desktop2.verify_render_clean();

            enqueue_completion(host, "alpha", kPostToolSuffix, kPostToolFull);
            require(desktop2.pump_until([&] {
                        const auto* drv = server.drivers().session(alpha_sid);
                        const auto cs = desktop2.shell().cursor_for_session(alpha_id).state();
                        const auto* view = desktop2.transcript(alpha_id);
                        return drv && drv->open_turn == 0 && drv->next_turn == 2 &&
                               cs.look == sync::CursorLook::Grey &&
                               view && view->streaming_text().empty() &&
                               view->committed_entries().size() == 3 &&
                               view->committed_entries()[0].text == kTurn1Prompt &&
                               view->committed_entries()[1].text == kPreToolText &&
                               view->committed_entries()[2].text == kPostToolFull;
                    }),
                    "Window 2 settled Turn 1 cleanly (3 entries, Grey) with zero duplicates");
            desktop2.verify_render_clean();
        }
    }

    // 4. Full server + desktop reopen: preserves all 3 entries verbatim with zero replay.
    {
        engine::UnifiedServerEngine server(config);
        const auto opening = server.open();
        if (!opening.ok()) throw std::runtime_error("reopened server: " + opening.what);
        Desktop desktop(server, config);

        const auto alpha = desktop.tab("alpha");
        require(alpha.session_id == alpha_id, "reopened roster retained alpha session identity");
        desktop.select(alpha);

        const auto* view = desktop.transcript(alpha_id);
        require(view && view->streaming_text().empty() && view->committed_entries().size() == 3 &&
                    view->committed_entries()[0].text == kTurn1Prompt &&
                    view->committed_entries()[1].text == kPreToolText &&
                    view->committed_entries()[2].text == kPostToolFull,
                "reopened desktop window preserved all 3 entries verbatim");
        desktop.verify_render_clean();
        require(sends == 1u && host.spawned_specs().size() == 1u,
                "reopen did not replay Turn 1");
    }
}

}  // namespace

int main(int argc, char** argv) {
    try {
        require(argc == 2, "expected the Nexus source root");
        test_live_window_handover_mid_tool_call(argv[1]);
        std::cout << "desktop live window handover mid-tool-call: 4/4 phases passed\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
