#include "desktop_test_harness.h"

#include <iostream>

namespace {

using namespace nexus::app;
using test::require;
namespace ci = nexus::core::interface;

void press(test::Desktop& desktop, const std::string& text, std::uint32_t modifiers = 0) {
    ci::Input input;
    input.kind = ci::InputKind::text;
    input.text = text;
    desktop.window().route_input(input);
    ci::Input enter;
    enter.kind = ci::InputKind::key_down;
    enter.key_sym = 13;
    enter.modifiers = modifiers;
    desktop.window().route_input(enter);
    require(desktop.window_sync()->pending_command_count() == 0, "sound command reached sync");
}

void run(const char* root) {
    test::Scratch state("nexus-quiet");
    test::write_roster_fixtures(state.path,
        R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true},{"name":"beta","accounts":["fixture"],"admin":true}]})");
    test::PerSessionMockHost host([](const std::string&, std::string_view) {
        return std::vector<std::string>{};
    });
    bus::ManualClock clock;
    engine::EngineConfig cfg;
    cfg.state_dir = state.path.string();
    cfg.game_dir = root;
    cfg.day1_bridge_nova_clis = false;
    cfg.local_roster_window = true;
    cfg.hold_on_enter = true;
    cfg.driver_process_host_override = &host;
    cfg.clock_override = &clock;
    engine::UnifiedServerEngine server(cfg);
    require(server.open().ok(), "open server");

    {
        test::Desktop desktop(server, cfg);
        const auto alpha = desktop.tab("alpha");
        desktop.select(alpha);
        auto& audio = desktop.shell().audio();
        unsigned cues = 0;
        audio.set_sink([&](window::CueSlot, const window::SynthesizedCue&) { ++cues; });
        press(desktop, "keep this");
        const auto before = cues;
        press(desktop, "/quiet");
        const auto& draft = desktop.shell().composer_drafts().at(alpha.session_id);
        require(draft.text.empty() && draft.held_text == "keep this", "hold survives local command");
        require(audio.conversation_quiet(), "quiet did not mute alpha");
        require(!audio.play(window::CueSlot::Send, true, 1.0) && cues == before, "a quiet conversation emitted sound");
        desktop.select(desktop.tab("beta"));
        require(cues > before && !audio.conversation_quiet(), "beta inherited alpha's mute");
        const auto other = cues;
        desktop.select(alpha);
        require(cues == other, "switch to quiet conversation must suppress its own cue");
        press(desktop, "/quiet off", ci::mod::super);
        require(!audio.conversation_quiet() && cues == other, "quiet off should unmute silently");
        press(desktop, "/quiet on", ci::mod::super | ci::mod::shift);
        require(audio.conversation_quiet(), "quiet on with force chord");
        audio.set_sink({});
    }
    {
        test::Desktop desktop(server, cfg);
        desktop.select(desktop.tab("alpha"));
        auto& audio = desktop.shell().audio();
        require(audio.conversation_quiet(), "quiet choice lost across reopen");
        press(desktop, "/loud");
        require(audio.play(window::CueSlot::Send, true, 1.0), "loud did not restore cues");
        press(desktop, "/quiet nonsense");
        require(!audio.conversation_quiet(), "invalid quiet command changed sound");
    }
    {
        test::Desktop desktop(server, cfg);
        desktop.select(desktop.tab("alpha"));
        require(!desktop.shell().audio().conversation_quiet(), "loud did not persist");
    }
    test::write_fixture(state.path / "quiet.txt", "on\n");
    {
        test::Desktop desktop(server, cfg);
        desktop.select(desktop.tab("beta"));
        require(desktop.shell().audio().conversation_quiet(), "default quiet ignored");
        press(desktop, "/loud");
    }
    {
        test::Desktop desktop(server, cfg);
        desktop.select(desktop.tab("beta"));
        require(!desktop.shell().audio().conversation_quiet(), "lost loud override");
        desktop.select(desktop.tab("alpha"));
        require(desktop.shell().audio().conversation_quiet(), "loud override leaked");
    }
    require(host.spawned_specs().empty(), "sound preferences opened a driver");
}

}  // namespace

int main(int argc, char** argv) {
    try {
        require(argc == 2, "expected the Nexus source root");
        run(argv[1]);
        std::cout << "desktop quiet commands passed\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
