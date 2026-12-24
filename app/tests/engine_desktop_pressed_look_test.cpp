// A press is never grey (roadmap row 4.6; app/window/pressed_prompts.h), through the real desktop engine and server: from
// Enter on a prompt to the end of its turn the AI is shown at work in every frame, the ones before the server has heard
// of it included, and it is grey again once the turn is over. A command that is no prompt shows nothing of its own. The
// same in the window's state, which the game's bar is made of (app/engine/window_sections/cursor.cpp), and in the session
// menu. A prompt the server refuses is grey again, and says so.
#include "app/engine/window_state.h"
#include "desktop_test_harness.h"

#include <iostream>

namespace {

using namespace nexus::app;
using namespace nexus::app::test;
namespace ci = nexus::core::interface;

void enter(Desktop& desktop, const std::string& text) {
    ci::Input input;
    input.kind = ci::InputKind::text;
    input.text = text;
    desktop.window().route_input(input);
    input = {};
    input.kind = ci::InputKind::key_down;
    input.key_sym = 13;
    send_with_enter(desktop.window(), input);
}

void run(const char* repo_root) {
    Scratch state("nexus-pressed");
    write_roster_fixtures(state.path,
        R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true},{"name":"beta","accounts":["fixture"]}]})");
    bool asked = false;
    PerSessionMockHost host([&](const std::string&, std::string_view line) -> std::vector<std::string> {
        if (line.find("Read the notes.") == std::string_view::npos) return {};
        asked = true;
        return {R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"m1"}}})",
                make_text_delta("They say ")};
    });
    bus::ManualClock clock;
    clock.advance(1'700'000'000'000ULL);
    engine::EngineConfig config;
    config.state_dir = state.path.string();
    config.game_dir = repo_root;
    config.day1_bridge_nova_clis = false;
    config.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7ab";
    config.clock_override = &clock;
    config.driver_process_host_override = &host;
    config.local_roster_window = true;
    bool allowed = true;
    config.allow_window_prompt = [&allowed](const std::string&, const std::string&) { return allowed; };
    engine::UnifiedServerEngine server(config);
    require(server.open().ok(), "open the server");
    Desktop desktop(server, config);
    const auto alpha = desktop.tab("alpha");
    desktop.select(alpha);
    const auto look = [&] { return desktop.shell().cursor_for_session(alpha.session_id).state().look; };
    const auto section = [&](const std::string& what) {
        return engine::window_state_json({desktop.shell(), desktop.window_sync(), 640, 360}).find(what) != std::string::npos;
    };
    const std::string id = std::to_string(alpha.session_id);
    require(desktop.pump_until([&] { return look() == sync::CursorLook::Grey; }), "alpha is idle, and grey");
    require(section("\"cursor\":{\"session\":\"" + id + "\",\"look\":\"grey\",\"agents\":1,\"nudges\":0"), "and so in the state");

    enter(desktop, "/usage");
    require(look() == sync::CursorLook::Grey, "a command shows nothing of its own");
    desktop.pump();

    enter(desktop, "Not for you.");
    require(look() == sync::CursorLook::Pulse, "at work on the press of a prompt the server will refuse");
    allowed = false;
    require(desktop.pump_until([&] { return desktop.shell().pressed_for_session(alpha.session_id).empty(); }),
            "the refusal ends the press");
    desktop.render_once();
    require(look() == sync::CursorLook::Grey, "and the AI is shown stopped, as it is");
    allowed = true;
    require(desktop.shell().draft_for_session(alpha.session_id).held_text == "Not for you.", "the words refused are held again");
    desktop.shell().draft_for_session(alpha.session_id) = window::DraftState{};
    desktop.pump();

    enter(desktop, "Read the notes.");
    require(look() == sync::CursorLook::Pulse, "at work on the press, before the server has heard of it");
    require(section("\"look\":\"pulse\""), "in the state too");
    require(desktop.shell().open_tab_menu(alpha.tab_id, window::TabMenuKind::SessionMenu).is_ok(), "open the session menu");
    desktop.render_once();
    const auto& rows = desktop.shell().session_menu().rows;
    require(rows.size() == 1 && rows[0].selected && rows[0].cursor == sync::CursorLook::Pulse,
            "in the session menu too, for the session that shows");
    desktop.shell().close_tab_menu(alpha.tab_id);
    const auto version = [&](const char* kind) {
        const auto record = server.store().get(kind, id);
        return record ? record->version : 0;
    };
    const auto applied_before = version(sync::kKindSessionPromptsApplied);
    bool applied = false;
    bool answered = false;
    for (int round = 0; round < 60; ++round) {
        // One step at a time, the server's and the window's apart, so that every state between them is drawn.
        server.pump_sync();
        if (!applied && version(sync::kKindSessionPromptsApplied) != applied_before) {
            applied = true;
            require(version(sync::kKindSessionCursor) < version(sync::kKindSessionPromptsApplied),
                    "the AI's cursor is published before its prompt is said to be applied");
        }
        require(look() == sync::CursorLook::Pulse, "grey while the prompt was on its way");
        desktop.render_once();
        require(look() == sync::CursorLook::Pulse, "grey in a frame while the prompt was on its way");
        const auto* transcript = desktop.transcript(alpha.session_id);
        answered = asked && transcript != nullptr && transcript->streaming_text().find("They say") != std::string::npos;
        if (answered && round > 20) break;
    }
    require(answered && applied, "the reply grows");
    require(desktop.shell().pressed_for_session(alpha.session_id).empty(), "the state holds the prompt: the press is over");
    desktop.shell().nudge_scanner(alpha.session_id);
    require(section("\"nudges\":1"), "a nudge is counted in the state");
    enqueue_completion(host, "alpha", "all is well.", "They say all is well.");
    require(desktop.pump_until([&] { return look() == sync::CursorLook::Grey; }), "grey once the turn is over");
}

}  // namespace

int main(int argc, char** argv) {
    try {
        require(argc == 2, "expected the source root");
        run(argv[1]);
        std::cout << "desktop pressed look passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "desktop pressed look: " << error.what() << '\n';
        return 1;
    }
}
