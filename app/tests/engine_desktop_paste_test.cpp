// v1.0.80 src/frame_host.cpp stages a paste of 4096 bytes or more before considering
// paste_as_quote. Send synthetic paste events through the window without reading a clipboard.
#include "desktop_test_harness.h"

#include <iostream>
#include <string>

namespace {
using namespace nexus::app;
using namespace nexus::app::test;
namespace ci = nexus::core::interface;

bool run(const char* root) {
    Scratch state("nexus-paste");
    write_roster_fixtures(state.path,
        R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true}]})");
    PerSessionMockHost host([](const std::string&, std::string_view) -> std::vector<std::string> { return {}; });
    bus::ManualClock clock;
    engine::EngineConfig config;
    config.state_dir = state.path.string();
    config.game_dir = root;
    config.day1_bridge_nova_clis = false;
    config.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7ab";
    config.clock_override = &clock;
    config.driver_process_host_override = &host;
    config.local_roster_window = true;
    engine::UnifiedServerEngine server(config);
    require(server.open().ok(), "open the fixture server");
    Desktop desktop(server, config);
    const auto alpha = desktop.tab("alpha");
    desktop.select(alpha);
    bool ok = true;
    const auto paste = [&](const std::string& text, const std::string& expected, const char* reason) {
        desktop.shell().draft_for_session(alpha.session_id) = window::DraftState{};
        ci::Input input;
        input.kind = ci::InputKind::paste;
        input.text = text;
        desktop.window().route_input(input);
        const auto& actual = desktop.shell().draft_for_session(alpha.session_id).text;
        if (actual != expected) {
            std::cerr << reason << ": expected " << expected.size() << " draft bytes, got " << actual.size() << '\n';
            ok = false;
        }
    };
    paste("> already quoted", "> already quoted", "focus control: already quoted text stays literal");
    paste("Blue moon", "> Blue moon\n\n", "default paste_as_quote");
    const std::string below = ">" + std::string(4094, 'a');
    paste(below, below, "4095-byte prequoted paste stays inline");
    paste(std::string(4096, 'a'), "", "4096-byte paste belongs in pasted.txt");
    return ok;
}
}  // namespace

int main(int argc, char** argv) {
    try {
        nexus::app::test::require(argc == 2, "expected the source root");
        return run(argv[1]) ? 0 : 1;
    } catch (const std::exception& error) {
        std::cerr << "desktop paste: " << error.what() << '\n';
        return 1;
    }
}
