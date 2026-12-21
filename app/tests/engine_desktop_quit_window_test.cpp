// /quit belongs to a single desktop. Disconnecting the client must leave
// a live reply running, and the next window must recover the unsent draft.
#include "desktop_test_harness.h"
#include "app/drivers/json.h"

#include <iostream>

namespace {
using namespace nexus::app;
using test::require;
namespace ci = nexus::core::interface;

void submit(test::Desktop& desk, const char* text, std::uint32_t modifiers = 0) {
    ci::Input input;
    input.kind = ci::InputKind::text;
    input.text = text;
    desk.window().route_input(input);
    ci::Input enter;
    enter.kind = ci::InputKind::key_down;
    enter.key_sym = 13;
    enter.modifiers = modifiers;
    desk.window().route_input(enter);
}

void run(const char* root) {
    test::Scratch state("nexus-quit-window");
    test::write_roster_fixtures(state.path,
        R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true}]})");
    unsigned sends = 0;
    test::PerSessionMockHost host([&](const std::string&, std::string_view line) -> std::vector<std::string> {
        drivers::JsonValue message;
        require(drivers::parse_json(line, message).is_ok(), "parse driver frame");
        if (message.get_str("type") != "user") return {};
        ++sends;
        return {
            R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"reply"}}})",
            test::make_text_delta("first part")};
    });
    bus::ManualClock clock;
    engine::EngineConfig cfg;
    cfg.state_dir = state.path.string();
    cfg.game_dir = root;
    cfg.local_roster_window = true;
    cfg.hold_on_enter = true;
    cfg.composer_checkpoint_path = (state.path / "composers.bin").string();
    cfg.day1_bridge_nova_clis = false;
    cfg.clock_override = &clock;
    cfg.driver_process_host_override = &host;
    engine::UnifiedServerEngine server(cfg);
    require(server.open().ok(), "open desktop server");
    {
        test::Desktop desk(server, cfg);
        const auto tab = desk.tab("alpha");
        desk.select(tab);
        const auto last = desk.window_sync()->command_checkpoint_range().last_sequence;
        submit(desk, "/quit");
        require(!desk.window().quit_requested() &&
                desk.window_sync()->command_checkpoint_range().last_sequence == last &&
                desk.shell().composer_drafts().at(tab.session_id).text.empty(),
                "a host without independent window exit must consume /quit locally");
    }
    cfg.allow_window_quit = true;
    std::uint64_t sid = 0;
    for (const std::uint32_t key : {0u, ci::mod::super, ci::mod::super | ci::mod::shift}) {
        test::Desktop desk(server, cfg);
        const auto tab = desk.tab("alpha");
        desk.select(tab);
        require(!desk.window().quit_requested(), "quit request leaked to the next window");
        if (!sid) {
            sid = tab.session_id;
            submit(desk, "start", ci::mod::super);
            require(desk.pump_until([&] {
                const auto* view = desk.transcript(sid);
                return view && test::is_visible_stream_prefix(view->streaming_text(), "first part")
                    && !desk.window_sync()->pending_command_count();
            }), "provider did not start replying");
            submit(desk, "keep this");
        }
        auto& draft = desk.shell().draft_for_session(sid);
        require(tab.session_id == sid && draft.held_text == "keep this" && draft.text.empty(),
                "window lost the held draft or restored a consumed command");
        const auto last = desk.window_sync()->command_checkpoint_range().last_sequence;
        submit(desk, "/quit now", key);
        require(!desk.window().quit_requested() && draft.text == "/quit now", "invalid quit must remain editable");
        draft.text.clear();
        draft.caret = draft.selection_anchor = 0;
        submit(desk, " /quit ", key);
        require(desk.window().quit_requested() && draft.text.empty() && draft.held_text == "keep this",
                "quit must consume only its own command");
        require(desk.window_sync()->command_checkpoint_range().last_sequence == last,
                "quit sent a command to the server");
    }
    require(host.seat_alive("alpha") && !host.terminate_count() && host.spawned_specs().size() == 1 && sends == 1,
            "closing the window interrupted the running provider");
    test::Desktop next(server, cfg);
    test::enqueue_completion(host, "alpha", " two", "first part two");
    require(next.pump_until([&] {
        const auto* view = next.transcript(sid);
        if (!view || !view->streaming_text().empty()) return false;
        const auto& entries = view->committed_entries();
        return entries.size() == 2 && entries.front().text == "start" && entries.back().text == "first part two";
    }), "provider could not complete the original turn after quit");
}
}  // namespace

int main(int argc, char** argv) {
    try {
        require(argc == 2, "expected the Nexus source root");
        run(argv[1]);
        std::cout << "desktop window quit passed\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
