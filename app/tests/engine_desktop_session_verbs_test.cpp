// Session verbs stay local to their originating conversation, even with a held prompt.
#include "desktop_test_harness.h"
#include "app/sync/prompt_outbox.h"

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
    test::Scratch state("nexus-session-verbs");
    test::write_roster_fixtures(state.path,
        R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true},{"name":"beta","accounts":["fixture"],"admin":true},{"name":"gamma","accounts":["fixture"],"admin":true}]})");

    test::PerSessionMockHost host([](const std::string&, std::string_view) {
        return std::vector<std::string>{};
    });

    bus::ManualClock clock;
    engine::EngineConfig config;
    config.state_dir = state.path.string();
    config.game_dir = root;
    config.day1_bridge_nova_clis = false;
    config.local_roster_window = true;
    config.hold_on_enter = true;
    config.clock_override = &clock;
    config.driver_process_host_override = &host;
    engine::UnifiedServerEngine server(config);
    require(server.open().ok(), "open desktop server");

    std::uint64_t named = 0;
    {
        Desktop desk(server, config);
        const auto alpha = desk.tab("alpha");
        desk.select(alpha);
        type(desk, "unsent");
        enter(desk);
        type(desk, "/new  Two   Words");
        enter(desk, ci::mod::super | ci::mod::shift);
        enter(desk, 0, true);
        require(desk.pump_until([&] { return desk.selected_session() != alpha.session_id; }), "named creation");
        const auto fresh = desk.tab("alpha");
        named = fresh.session_id;
        require(fresh.tab_id == alpha.tab_id && named != 0 && named != alpha.session_id, "same AI, new session");
        auto name = [&] { return sync::read_replicated_session_name(*desk.window_sync(), named); };
        require(name() == "Two Words", "session appears with its name");
        const auto& old = desk.shell().draft_for_session(alpha.session_id);
        require(old.held_text == "unsent" && old.text.empty(), "typed command leaves held text alone");

        desk.type_and_submit(fresh, "/name Renamed");
        require(name() == "Renamed", "rename session");
        desk.type_and_submit(fresh, "/name");
        const auto* transcript = desk.transcript(named);
        require(transcript && !transcript->committed_entries().empty() &&
                transcript->committed_entries().back().text == "**Name**\nRenamed", "local name answer");
        desk.type_and_submit(fresh, "/name clear");
        require(name().empty(), "remove session name");
        desk.type_and_submit(fresh, "/name To reopen");

        type(desk, "draft");
        ci::Input key;
        key.kind = ci::InputKind::key_down;
        key.key_sym = 'n';
#if defined(__APPLE__)
        key.modifiers = ci::mod::super;
#else
        key.modifiers = ci::mod::alt;
#endif
        desk.window().route_input(key);
        key.repeated = true;
        desk.window().route_input(key);
        require(desk.pump_until([&] { return desk.selected_session() != named; }), "shortcut creates session");
        require(desk.shell().draft_for_session(named).text == "draft", "shortcut preserves draft");
        const auto next = desk.tab("alpha");
        desk.type_and_submit(next, "/new");
        require(desk.pump_until([&] { return desk.selected_session() != next.session_id; }), "bare new");
        require(sync::read_replicated_session_name(*desk.window_sync(), desk.selected_session()).empty(),
                "bare new does not inherit a name");
        const auto* ids = desk.shell().tab_sessions(alpha.tab_id);
        require(ids && ids->size() == 4, "one new session per action");
    }
    {
        Desktop reopened(server, config);
        require(sync::read_replicated_session_name(*reopened.window_sync(), named) == "To reopen",
                "new window receives session name");
        require(host.spawned_specs().empty(), "commands never reached a provider");
    }
    require(server.bus().archive_session(named).ok, "archive a named session");
    server.close();
    require(server.open().ok(), "reopen with an archived session");
    {
        Desktop desk(server, config);
        const auto alpha = desk.tab("alpha");
        desk.select(alpha);
        type(desk, "keep while loading");
        enter(desk);
        type(desk, "/load");
        enter(desk);
        require(desk.shell().session_loader_open(), "load opens the archive picker");
        enter(desk);
        require(desk.pump_until([&] { return desk.selected_session() == named; }), "restore selected session");
        require(sync::read_replicated_session_name(*desk.window_sync(), named) == "To reopen", "restore name");
        require(!desk.window_sync()->get("roster", "archived:" + std::to_string(named)), "clear archive listing");
        require(desk.shell().draft_for_session(alpha.session_id).held_text == "keep while loading", "keep hold");
        require(host.spawned_specs().empty(), "loading a session starts no turn");

        const auto restored = desk.tab("alpha");
        require(restored.session_id == named, "loaded the intended session");
        desk.type_and_submit(restored, "/close confirm");
        require(desk.selected_session() == named &&
                !desk.window_sync()->get("roster", "archived:" + std::to_string(named)),
                "retired argument never archives a conversation");
        desk.type_and_submit(restored, "/close");
        require(desk.pump_until([&] {
            return desk.selected_session() != named &&
                   desk.window_sync()->get("roster", "archived:" + std::to_string(named)).has_value();
        }), "close archives only the selected session and moves away");
        require(host.spawned_specs().empty(), "closing an idle session starts no provider");
    }
}

}  // namespace

int main(int argc, char** argv) {
    try {
        require(argc == 2, "expected the Nexus source root");
        run(argv[1]);
        std::cout << "desktop session verbs passed\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
