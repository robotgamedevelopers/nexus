#include "desktop_test_harness.h"

#include <cstdint>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>
#include <vector>

namespace {

using namespace nexus::app;
namespace ci = nexus::core::interface;
using nexus::app::test::Desktop;
using nexus::app::test::PerSessionMockHost;
using nexus::app::test::Scratch;
using nexus::app::test::enqueue_completion;
using nexus::app::test::is_visible_stream_prefix;
using nexus::app::test::make_text_delta;
using nexus::app::test::require;
using nexus::app::test::wait_for_stream;
using nexus::app::test::write_roster_fixtures;

constexpr char kPrompt1[] = "Turn one before window handover.";
constexpr char kPartial1[] = "Turn one ";
constexpr char kTail1[] = "complete.";
constexpr char kAnswer1[] = "Turn one complete.";

constexpr char kPrompt2[] = "Turn two across live window handover.";
constexpr char kPartial2[] = "Turn two streaming ";
constexpr char kTail2[] = "across swap.";
constexpr char kAnswer2[] = "Turn two streaming across swap.";

constexpr char kPrompt3[] = "Turn three after window handover.";
constexpr char kPartial3[] = "Turn three ";
constexpr char kTail3[] = "settled.";
constexpr char kAnswer3[] = "Turn three settled.";

sync::ServerOptions make_sync_options() {
    sync::ServerOptions options;
    options.expose_kind = [](std::string_view kind) {
        return kind == "roster" || kind == sync::kKindSessionCursor ||
               kind == sync::kKindSessionStatus || kind == sync::kKindSessionTranscript ||
               kind == sync::kKindSessionPromptQueue || kind == sync::kKindSessionName;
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

    void pump(unsigned rounds = 8) {
        for (unsigned i = 0; i < rounds; ++i) {
            server_.pump_sync();
            require(window_.render_surface_rgba("scripts/sprint/dashboard.star", "build_sprint_dashboard",
                                                "", ++frame_, 640, 360, rgba_, 1.0f, nullptr, true)
                        .ok(),
                    "render handed-over desktop frame");
        }
    }

    const window::WindowShell& shell() const { return window_.shell(); }
    window::TabState tab(std::string_view title) const {
        for (const auto& t : window_.shell().tab_strip().tabs()) {
            if (t.group == window::TabGroup::Ai && t.title == title) return t;
        }
        throw std::runtime_error("configured AI tab did not appear after handover");
    }

    void type_and_submit(const window::TabState& t, std::string_view prompt) {
        auto& shell = window_.shell();
        require(shell.select_tab(t.tab_id, 0).is_ok(), "select AI tab after handover");
        pump();
        require(shell.focused_composer_session() == t.session_id, "composer owns focus after handover");
        ci::Input text;
        text.kind = ci::InputKind::text;
        text.text = std::string(prompt);
        window_.route_input(text);
        require(shell.draft_for_session(t.session_id).text == prompt, "typed text reached draft after handover");
        ci::Input enter;
        enter.kind = ci::InputKind::key_down;
        enter.key_sym = 13;
        nexus::app::test::send_with_enter(window_, enter);
        // The window sends a command only once its composer checkpoint thread has written it: wait for that write
        // (through the test hook) before each round, rather than on how fast eight rounds run.
        for (int round = 0; round < 8 && !shell.draft_for_session(t.session_id).text.empty(); ++round) {
            require(window_.flush_composer_checkpoint_for_test().ok(), "composer checkpoint written");
            pump(1);
        }
        pump();
        require(shell.draft_for_session(t.session_id).text.empty(), "accepted command cleared draft after handover");
    }

    const window::SessionTranscript* transcript(std::uint64_t id) const {
        return window_.shell().find_transcript_for_session(id);
    }

    void verify_render_clean() {
        const auto frame = window_.shell().render_active_frame(++frame_, window_.window_sync());
        require(!frame.arena_overflow && !frame.locked && !frame.content_blanked &&
                    frame.node_count > 0u && frame.cmd_count > 0u,
                "handed-over window rendered cleanly");
    }

private:
    engine::UnifiedServerEngine& server_;
    sync::MemoryChannelPair link_;
    engine::UnifiedWindowEngine window_;
    std::vector<std::uint8_t> rgba_;
    std::uint64_t frame_ = 0;
};

template <class Desk>
void require_settled_turns(const Desk& desktop,
                           std::uint64_t alpha_id,
                           std::size_t expected_turns,
                           const char* context) {
    const auto* view = desktop.transcript(alpha_id);
    require(view != nullptr && view->streaming_text().empty(), context);
    const auto& entries = view->committed_entries();
    require(entries.size() == expected_turns * 2, context);
    if (expected_turns >= 1) {
        require(entries[0].kind == window::TranscriptEntryKind::Person && entries[0].text == kPrompt1 &&
                    entries[1].kind == window::TranscriptEntryKind::Ai && entries[1].closed &&
                    entries[1].text == kAnswer1,
                context);
    }
    if (expected_turns >= 2) {
        require(entries[2].kind == window::TranscriptEntryKind::Person && entries[2].text == kPrompt2 &&
                    entries[3].kind == window::TranscriptEntryKind::Ai && entries[3].closed &&
                    entries[3].text == kAnswer2,
                context);
    }
    if (expected_turns >= 3) {
        require(entries[4].kind == window::TranscriptEntryKind::Person && entries[4].text == kPrompt3 &&
                    entries[5].kind == window::TranscriptEntryKind::Ai && entries[5].closed &&
                    entries[5].text == kAnswer3,
                context);
    }
}

void test_desktop_window_handover(const char* repo_root) {
    Scratch state("nexus-win-handover");
    (void)write_roster_fixtures(
        state.path,
        R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true}]})");

    unsigned sends = 0;
    PerSessionMockHost host([&](const std::string& seat, std::string_view line) -> std::vector<std::string> {
        if (seat != "alpha") return {};
        if (line.find(kPrompt1) != std::string_view::npos) {
            ++sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"ho-m1"}}})",
                make_text_delta(kPartial1),
            };
        }
        if (line.find(kPrompt2) != std::string_view::npos) {
            ++sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"ho-m2"}}})",
                make_text_delta(kPartial2),
            };
        }
        if (line.find(kPrompt3) != std::string_view::npos) {
            ++sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"ho-m3"}}})",
                make_text_delta(kPartial3),
            };
        }
        return {};
    });

    bus::ManualClock clock;
    clock.advance(1'700'000'000'000ULL);

    engine::EngineConfig config;
    config.state_dir = state.path.string();
    config.roster_selection_path = (state.path / "desktop-selection.bin").string();
    config.composer_checkpoint_path = (state.path / "composer-checkpoint.bin").string();
    config.sync_client_id = "desktop-handover-client";
    config.game_dir = repo_root;
    config.day1_bridge_nova_clis = false;
    config.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7ef";
    config.clock_override = &clock;
    config.driver_process_host_override = &host;
    config.local_roster_window = true;

    std::uint64_t alpha_id = 0;
    {
        engine::UnifiedServerEngine server(config);
        const auto opening = server.open();
        if (!opening.ok()) throw std::runtime_error("open server: " + opening.what);

        std::vector<std::uint8_t> window_handover_blob;
        {
            Desktop desktop1(server, config);
            const auto alpha = desktop1.tab("alpha");
            alpha_id = alpha.session_id;
            require(alpha_id != 0, "alpha primary session provisioned");

            // 1. Complete Turn 1 (2 entries).
            desktop1.type_and_submit(alpha, kPrompt1);
            require(sends == 1 && host.spawned_specs().size() == 1, "turn 1 launched alpha once");
            const auto* st1 = wait_for_stream(desktop1, alpha_id);
            require(st1 && is_visible_stream_prefix(st1->streaming_text(), kPartial1),
                    "turn 1 partial streamed");
            enqueue_completion(host, "alpha", kTail1, kAnswer1);
            desktop1.pump();
            require_settled_turns(desktop1, alpha_id, 1, "turn 1 settled before handover");

            // 2. Start Turn 2, observe partial stream, then save live window handover mid-turn.
            desktop1.type_and_submit(alpha, kPrompt2);
            require(sends == 2 && host.spawned_specs().size() == 1,
                    "turn 2 reused live driver before handover");
            const auto* st2 = wait_for_stream(desktop1, alpha_id);
            require(st2 && is_visible_stream_prefix(st2->streaming_text(), kPartial2),
                    "turn 2 partial streamed before handover");

            // Hide mode turned off since the next window read the file at its start.
            desktop1.shell().toggle_hide_mode();
            store::Bytes sync_blob;
            require(desktop1.window_sync()->save_handover(sync_blob, true).is_ok() && !sync_blob.empty(),
                    "WindowSync::save_handover serialized live replica state");
            require(desktop1.window().save_handover(window_handover_blob).ok() &&
                        !window_handover_blob.empty(),
                    "UnifiedWindowEngine::save_handover serialized live window state");
        }

        // Swap in handed-over Window 2 on the same live server while Turn 2 is still open.
        HandoverDesktop desktop2(server, config, window_handover_blob);
        desktop2.verify_render_clean();
        {
            std::ifstream in(state.path / "hide-mode.txt", std::ios::binary);
            const std::string kept{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
            require(!desktop2.shell().hide_mode() && kept == "nexus hide mode 1\nshow\n",
                    "hide mode is as the last window left it, and the file with it");
        }
        const auto alpha2 = desktop2.tab("alpha");
        require(alpha2.session_id == alpha_id, "handed-over window retained alpha session identity");
        const auto* st2_after = wait_for_stream(desktop2, alpha_id);
        require(st2_after && is_visible_stream_prefix(st2_after->streaming_text(), kPartial2),
                "handed-over window preserved live Turn 2 streaming state");
        require(sends == 2 && host.spawned_specs().size() == 1,
                "live window handover caused zero prompt replay");

        // Finish Turn 2 cleanly on Window 2.
        enqueue_completion(host, "alpha", kTail2, kAnswer2);
        desktop2.pump();
        require_settled_turns(desktop2, alpha_id, 2, "turn 2 settled cleanly on handed-over window");
        require(sends == 2, "turn 2 completion kept sends == 2");

        // 3. Submit Turn 3 after handover -> stream & settle cleanly (6 entries total).
        desktop2.type_and_submit(alpha2, kPrompt3);
        require(sends == 3 && host.spawned_specs().size() == 1,
                "turn 3 submitted cleanly after handover on same driver");
        const auto* st3 = wait_for_stream(desktop2, alpha_id);
        require(st3 && is_visible_stream_prefix(st3->streaming_text(), kPartial3),
                "turn 3 partial streamed after handover");
        enqueue_completion(host, "alpha", kTail3, kAnswer3);
        desktop2.pump();
        require_settled_turns(desktop2, alpha_id, 3, "turn 3 settled cleanly after handover");
    }

    // Full server + desktop reopen on same state_dir -> all 6 entries verbatim, zero replay.
    {
        engine::UnifiedServerEngine server(config);
        const auto opening = server.open();
        if (!opening.ok()) throw std::runtime_error("reopen server: " + opening.what);
        Desktop desktop(server, config);
        desktop.verify_render_clean();

        const auto alpha = desktop.tab("alpha");
        require(alpha.session_id == alpha_id, "reopened roster retained alpha session identity");
        require_settled_turns(desktop, alpha_id, 3, "reopened desktop preserved all 6 entries verbatim");
        require(sends == 3 && host.spawned_specs().size() == 1,
                "reopen caused zero duplicate sends or driver relaunches");
    }
}

// A live update of the window with a prompt on its way: the new window shows that AI at work from its first frame, until
// the state it hears has the prompt (app/window/pressed_prompts.h). A command on its way shows nothing of its own.
void test_press_over_handover(const char* repo_root) {
    Scratch state("nexus-win-press");
    (void)write_roster_fixtures(
        state.path,
        R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true},{"name":"beta","accounts":["fixture"]}]})");
    unsigned sends = 0;
    PerSessionMockHost host([&](const std::string& seat, std::string_view line) -> std::vector<std::string> {
        if (seat != "alpha" || line.find(kPrompt1) == std::string_view::npos) return {};
        ++sends;
        return {R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"p1"}}})",
                make_text_delta(kPartial1)};
    });
    bus::ManualClock clock;
    clock.advance(1'700'000'000'000ULL);
    engine::EngineConfig config;
    config.state_dir = state.path.string();
    config.sync_client_id = "desktop-press-client";
    config.game_dir = repo_root;
    config.day1_bridge_nova_clis = false;
    config.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7ee";
    config.clock_override = &clock;
    config.driver_process_host_override = &host;
    config.local_roster_window = true;
    engine::UnifiedServerEngine server(config);
    require(server.open().ok(), "open the server");

    std::vector<std::uint8_t> blob;
    std::uint64_t alpha = 0, beta = 0;
    {
        Desktop desktop(server, config);
        alpha = desktop.tab("alpha").session_id;
        beta = desktop.tab("beta").session_id;
        const auto enter = [&](const char* tab, const std::string& words) {
            desktop.select(desktop.tab(tab));
            ci::Input input;
            input.kind = ci::InputKind::text;
            input.text = words;
            desktop.window().route_input(input);
            input = {};
            input.kind = ci::InputKind::key_down;
            input.key_sym = 13;
            nexus::app::test::send_with_enter(desktop.window(), input);
        };
        // Beta's command is answered or not by the time alpha's prompt goes; alpha's is on its way: the server has not
        // run since.
        enter("beta", "/usage");
        require(desktop.shell().pressed_for_session(beta).empty(), "a command is no press");
        enter("alpha", kPrompt1);
        require(sends == 0 && !desktop.shell().pressed_for_session(alpha).empty(), "alpha's prompt is on its way");
        // And one of beta's behind it, so that both kinds cross.
        desktop.shell().draft_for_session(beta).text = "/usage";
        require(desktop.shell().select_tab(desktop.tab("beta").tab_id, 0).is_ok(), "select beta");
        ci::Input key;
        key.kind = ci::InputKind::key_down;
        key.key_sym = 13;
        desktop.window().route_input(key);
        require(desktop.window().save_handover(blob).ok(), "save the window");
    }

    sync::MemoryChannelPair link;
    engine::UnifiedWindowEngine window(config);
    require(server.start_sync_channel(link.server_side(), make_sync_options()).ok(), "a channel for the new window");
    require(window.open(&link.window_side(), /*await_handover=*/true).ok() && window.restore_handover(blob).ok(),
            "the new window takes over");
    const auto look = [&](std::uint64_t id) { return window.shell().cursor_for_session(id).state().look; };
    require(!window.shell().pressed_for_session(alpha).empty() && look(alpha) != sync::CursorLook::Grey,
            "alpha's prompt is on its way in the new window too, before it has heard anything");
    require(window.shell().pressed_for_session(beta).empty(), "beta's command is no press here either");
    std::vector<std::uint8_t> rgba;
    bool ended = false;
    for (std::uint64_t frame = 1; frame <= 48 && !ended; ++frame) {
        server.pump_sync();
        require(window.render_surface_rgba("scripts/sprint/dashboard.star", "build_sprint_dashboard", "", frame, 640, 360,
                                           rgba, 1.0f, nullptr, true).ok(), "a frame");
        require(look(alpha) != sync::CursorLook::Grey, "no frame is grey while the prompt is on its way");
        ended = window.shell().pressed_for_session(alpha).empty();
    }
    require(ended && sends == 1, "the prompt was sent once, and the state heard ends the press");
    require(look(alpha) == sync::CursorLook::Pulse, "with the AI at work on it");
    server.stop_sync_channel();
}

// In probation the candidate is already on screen. On an exit Core starts
// last_good with the same window transfer it gave the candidate. The durable
// composer file, however, now contains words typed since the switch.
void test_probation_draft(const char* root) {
    Scratch state("nexus-probation-draft");
    write_roster_fixtures(state.path,
        R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true}]})");
    bus::ManualClock clock;
    clock.set(1'700'000'000'000ULL);
    engine::EngineConfig cfg;
    cfg.state_dir = state.path.string();
    cfg.composer_checkpoint_path = (state.path / "composers.bin").string();
    cfg.game_dir = root;
    cfg.clock_override = &clock;
    cfg.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b709";
    cfg.local_roster_window = true;
    cfg.day1_bridge_nova_clis = false;
    PerSessionMockHost host([](const std::string&, std::string_view) { return std::vector<std::string>{}; });
    cfg.driver_process_host_override = &host;
    std::vector<std::uint8_t> server_blob, window_blob;
    std::uint64_t id = 0;
    auto type = [](Desktop& d, const std::string& words) {
        d.select(d.tab("alpha"));
        ci::Input k;
        k.kind = ci::InputKind::text;
        k.text = words;
        d.window().route_input(k);
        d.pump();
    };
    {
        engine::UnifiedServerEngine server(cfg);
        require(server.open().ok(), "old build starts");
        Desktop d(server, cfg);
        id = d.tab("alpha").session_id;
        type(d, "Please review");
        require(server.drain_for_upgrade(server_blob).ok() && d.window().save_handover(window_blob).ok(),
                "old build gives its draft");
    }
    auto start = [&](engine::UnifiedServerEngine& s) {
        require(s.open(true).ok() && s.restore_handover(server_blob).ok(), "restore server");
    };
    const std::string wanted = "Please review chapter seven";
    {
        engine::UnifiedServerEngine server(cfg);
        start(server);
        Desktop d(server, cfg, &window_blob);
        require(d.tab("alpha").session_id == id && d.shell().draft_for_session(id).text == "Please review",
                "candidate takes the draft");
        type(d, " chapter seven");
        require(d.shell().draft_for_session(id).text == wanted &&
                d.window().flush_composer_checkpoint_for_test().ok(), "candidate saved the longer draft");
    }
    engine::UnifiedServerEngine back(cfg);
    start(back);
    {
        auto cold = cfg;
        cold.composer_checkpoint_path += ".control";
        std::filesystem::copy_file(cfg.composer_checkpoint_path, cold.composer_checkpoint_path);
        Desktop d(back, cold);
        require(d.shell().draft_for_session(id).text == wanted, "ordinary reopen of the same checkpoint has all words");
    }
    Desktop d(back, cfg, &window_blob);
    const auto text = d.shell().draft_for_session(id).text;
    std::cerr << "draft after probation rollback [" << text << "]\\n";
    require(text == wanted, "returning to last good lost the words typed during probation");
}

}  // namespace

int main(int argc, char** argv) {
    try {
        require(argc == 2, "expected the Nexus source root");
        test_desktop_window_handover(argv[1]);
        test_press_over_handover(argv[1]);
        test_probation_draft(argv[1]);
        std::cout << "desktop live window handover, mid-turn swap, turn 3, and reopen passed\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
