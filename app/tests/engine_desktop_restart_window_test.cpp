// The typed v1 /restart command belongs to the window, even during a live reply.
#include "desktop_test_harness.h"
#include "app/drivers/json.h"

#include <iostream>

namespace {
using namespace nexus::app;
using test::require;
namespace ci = nexus::core::interface;

void type(test::Desktop& desk, std::string text) {
    ci::Input input;
    input.kind = ci::InputKind::text;
    input.text = std::move(text);
    desk.window().route_input(input);
}

void enter(test::Desktop& desk, std::uint32_t modifiers = 0) {
    ci::Input input;
    input.kind = ci::InputKind::key_down;
    input.key_sym = 13;
    input.modifiers = modifiers;
    desk.window().route_input(input);
}

void run(const char* root) {
    test::Scratch state("nexus-restart-window");
    test::write_roster_fixtures(state.path,
        R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true},{"name":"beta","accounts":["fixture"],"admin":true}]})");
    unsigned sends = 0;
    test::PerSessionMockHost host([&](const std::string& seat, std::string_view line) -> std::vector<std::string> {
        drivers::JsonValue message;
        require(drivers::parse_json(line, message).is_ok(), "parse driver frame");
        if (message.get_str("type") != "user") return {};
        require(seat == "beta", "unexpected driver");
        ++sends;
        return {
            R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"reply"}}})",
            test::make_text_delta("first part")};
    });
    bus::ManualClock clock;
    engine::EngineConfig config;
    config.state_dir = state.path.string();
    config.game_dir = root;
    config.local_roster_window = true;
    config.hold_on_enter = true;
    config.day1_bridge_nova_clis = false;
    config.clock_override = &clock;
    config.driver_process_host_override = &host;
    engine::UnifiedServerEngine server(config);
    require(server.open().ok(), "open desktop server");
    test::Desktop desk(server, config);
    const auto alpha = desk.tab("alpha");
    const auto beta = desk.tab("beta");
    desk.select(alpha);
    type(desk, "another draft");
    desk.select(beta);
    const auto epoch = desk.window_sync()->client_epoch();
    const auto sid = std::to_string(beta.session_id);

    // The same frame contains a send and a local restart. Preserve the next
    // editable draft as well as the previous request's pending acknowledgment.
    type(desk, "start");
    enter(desk, ci::mod::super);
    require(desk.window_sync()->pending_command_count() == 1, "prompt missing before restart");
    desk.shell().draft_for_session(beta.session_id) = window::DraftState{};
    type(desk, " /restart ");
    enter(desk);
    require(desk.shell().composer_drafts().at(beta.session_id).text.empty(), "local command not consumed");
    type(desk, "keep this");
    require(desk.pump_until([&] {
        const auto* view = desk.transcript(beta.session_id);
        return view && test::is_visible_stream_prefix(view->streaming_text(), "first part") && !desk.window_sync()->pending_command_count();
    }), "first prompt did not survive window restart");
    require(desk.shell().composer_drafts().at(beta.session_id).text == "keep this", "later edit lost on ack");
    enter(desk); // hold it locally while the driver is busy
    const auto* session = server.drivers().session(sid);
    require(session && session->open_turn != 0, "missing open turn");
    const auto turn = session->open_turn;
    const auto sequence = desk.window_sync()->command_checkpoint_range().last_sequence;
    const auto arena_size = desk.shell().renderer().arena().capacity_bytes();
    for (const std::uint32_t key : {ci::mod::super, ci::mod::super | ci::mod::shift}) {
        // A larger arena distinguishes replacement from a no-op or repaint.
        desk.shell().renderer() = window::WidgetRenderer(arena_size * 2);
        desk.pump();
        require(desk.selected_session() == beta.session_id, "focus before restart");
        type(desk, "/restart");
        enter(desk, key);
        desk.pump();
        require(desk.shell().renderer().arena().capacity_bytes() == arena_size, "renderer was not replaced");
        require(desk.window_sync()->client_epoch() == epoch &&
                desk.window_sync()->command_checkpoint_range().last_sequence == sequence,
                "window restart touched the command channel");
        require(desk.selected_session() == beta.session_id, "restart changed focused session");
        const auto& drafts = desk.shell().composer_drafts();
        require(drafts.at(alpha.session_id).text == "another draft" &&
                drafts.at(beta.session_id).text.empty() && drafts.at(beta.session_id).held_text == "keep this",
                "restart lost held or editable text");
        const auto* active = server.drivers().session(sid);
        require(active && active->open_turn == turn && host.seat_alive("beta") && host.terminate_count() == 0 &&
                host.spawned_specs().size() == 1 && sends == 1, "restart touched the running provider");
        desk.verify_render_clean();
    }
    test::enqueue_completion(host, "beta", " two", "first part two");
    require(desk.pump_until([&] {
        const auto* view = desk.transcript(beta.session_id);
        if (!view || !view->streaming_text().empty()) return false;
        const auto& entries = view->committed_entries();
        return entries.size() == 2 && entries.front().text == "start" && entries.back().text == "first part two";
    }), "reply failed to finish exactly once after restart");
    const auto last = desk.window_sync()->command_checkpoint_range().last_sequence;
    type(desk, "/restart now");
    enter(desk);
    desk.pump();
    require(desk.window_sync()->command_checkpoint_range().last_sequence == last &&
            desk.shell().composer_drafts().at(beta.session_id).text == "/restart now",
            "bad restart arguments must stay local and editable");
}
}  // namespace

int main(int argc, char** argv) {
    try {
        require(argc == 2, "expected the Nexus source root");
        run(argv[1]);
        std::cout << "desktop window restart passed\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
