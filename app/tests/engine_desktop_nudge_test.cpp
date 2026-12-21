#include "desktop_test_harness.h"
#include "app/drivers/json.h"

#include <iostream>

namespace {

using namespace nexus::app;
using test::Desktop;
using test::require;
namespace ci = nexus::core::interface;

void type(Desktop& desk, const char* text) {
    ci::Input input;
    input.kind = ci::InputKind::text;
    input.text = text;
    desk.window().route_input(input);
}

void enter(Desktop& desk, std::uint32_t modifiers = 0, bool repeat = false) {
    ci::Input input;
    input.kind = ci::InputKind::key_down;
    input.key_sym = 13;
    input.modifiers = modifiers;
    input.repeated = repeat;
    desk.window().route_input(input);
}

void run(const char* root) {
    test::Scratch state("nexus-desktop-nudge");
    test::write_roster_fixtures(state.path,
        R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true},{"name":"beta","accounts":["fixture"],"admin":true},{"name":"gamma","accounts":["fixture"],"admin":true}]})");

    // Decode the actual Claude input, so a duplicate send, wrong seat, or
    // changed paragraph boundary cannot be hidden by the window's rendering.
    using Sends = std::vector<std::pair<std::string, std::string>>;
    Sends sends;
    unsigned interrupts = 0;
    test::PerSessionMockHost host([&](const std::string& seat, std::string_view line) -> std::vector<std::string> {
        drivers::JsonValue envelope;
        require(drivers::parse_json(line, envelope).is_ok(), "driver wrote a malformed Claude frame");
        if (envelope.get_str("type") == "control_request" &&
            line.find("interrupt") != std::string_view::npos) ++interrupts;
        if (envelope.get_str("type") != "user") return {};
        const auto* message = envelope.get("message");
        require(message && message->get_str("content").has_value(), "Claude user frame missing prompt");
        require(seat == "alpha", "prompt sent to wrong AI");
        sends.emplace_back(seat, *message->get_str("content"));
        if (sends.size() > 1) {
            const auto uuid = envelope.get_str("uuid");
            require(uuid && !uuid->empty(), "queued prompt started another turn");
            return {std::string(R"({"type":"command_lifecycle","state":"completed","command_uuid":")") + *uuid + R"("})"};
        }
        return {
            R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"held"}}})",
            test::make_text_delta("Received")};
    });

    bus::ManualClock clock;
    engine::EngineConfig config;
    config.state_dir = state.path.string();
    config.composer_checkpoint_path = (state.path / "composers.bin").string();
    config.game_dir = root;
    config.day1_bridge_nova_clis = false;
    config.local_roster_window = true;
    config.hold_on_enter = true;
    config.clock_override = &clock;
    config.driver_process_host_override = &host;
    engine::UnifiedServerEngine server(config);
    require(server.open().ok(), "open desktop server");

    Desktop desk(server, config);
    const auto tab = desk.tab("alpha");
    desk.select(tab);
    const auto sid = std::to_string(tab.session_id);
    const auto current = [&]() -> const drivers::SessionSnapshot& {
        const auto* snapshot = server.drivers().session(sid);
        require(snapshot != nullptr, "missing driver session");
        return *snapshot;
    };
    const auto idle = [&]() {
        return desk.window_sync()->pending_command_count() == 0;
    };
    const auto settled = [&]() {
        const auto& drafts = desk.shell().composer_drafts();
        const auto found = drafts.find(tab.session_id);
        return idle() && (found == drafts.end() || (found->second.text.empty() && found->second.held_text.empty()));
    };
    constexpr auto cmd = ci::mod::super;
    constexpr auto force = ci::mod::super | ci::mod::shift;
    enter(desk);
    require(idle() && desk.shell().cursor_for_session(tab.session_id).state().nudge_flash > 0,
            "empty Enter should flash locally");
    type(desk, "start");
    enter(desk, cmd);
    require(desk.pump_until([&] { return settled() && sends.size() == 1 && current().open_turn != 0; }),
            "start turn");
    const auto turn = current().open_turn;

    // A fresh Command-Enter and an ordinary release both wait until an explicit nudge.
    type(desk, "first");
    enter(desk, cmd);
    require(desk.pump_until([&] { return settled() && current().queue.size() == 1; }),
            "fresh Command-Enter interrupted");
    type(desk, "second");
    enter(desk);
    enter(desk);
    require(desk.pump_until([&] { return settled() && current().queue.size() == 2 &&
                                      desk.shell().has_unread_prompts(tab.session_id); }), "ordinary release interrupted");
    require(sends.size() == 1, "queued text reached provider too early");
    enter(desk);
    enter(desk, 0, true);
    require(desk.pump_until([&] { return idle() && sends.size() == 2 && current().queue.empty(); }),
            "empty Enter did not take queue");
    require(sends.back().second == "first\n\nsecond", "queue join/order");
    require(!current().transcript.empty() && current().transcript.back().text == sends.back().second,
            "taken message missing from transcript");

    type(desk, "held");
    enter(desk);
    type(desk, "last");
    enter(desk, cmd);
    require(desk.pump_until([&] { return settled() && sends.size() == 3; }), "full send");
    require(sends.back().second == "held\n\nlast", "draft did not follow hold");
    type(desk, "forced");
    enter(desk, force);
    require(desk.pump_until([&] { return settled() && sends.size() == 4; }), "force send");
    require(sends.back().second == "forced", "force send content");

    type(desk, "in flight");
    enter(desk);
    enter(desk);
    enter(desk, cmd); // No pump between presses. Take follows release exactly once.
    require(desk.pump_until([&] { return settled() && sends.size() == 5; }), "nudge before echo");
    require(sends.back().second == "in flight" && current().open_turn == turn && current().queue.empty(),
            "wrong in-flight takeover or changed active turn");
    desk.pump();
    enter(desk);
    require(idle(), "cosmetic nudge reached server");
    test::enqueue_completion(host, "alpha", "", "Received");
    require(desk.pump_until([&] { return current().open_turn == 0; }), "turn never ended");
    desk.pump();
    require(sends.size() == 5 && current().queue.empty() && interrupts == 0 && host.spawned_specs().size() == 1,
            "nudge replayed a prompt or stopped the driver");
}

}  // namespace

int main(int argc, char** argv) {
    try {
        require(argc == 2, "expected the Nexus source root");
        run(argv[1]);
        std::cout << "desktop prompt nudge passed\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
