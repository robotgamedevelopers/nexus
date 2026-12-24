// The session menu's keys in the real window engine come from the game's rules (scripts/views/window_rules.star), live:
//   1. as shipped: Command-Down opens the session menu, its own keys move and close it, a held chord opens nothing;
//   2. the person's layer rebinds them (window_keys), and the next press follows it; the old chord does nothing;
//   3. a layer whose keys cannot be read leaves the shipped keys standing;
//   4. a key changed in the script on disk acts at the next press, with no restart; a broken script changes nothing.
// It would catch: a chord table left in C++, a layer or a script read once at the start, and a bad layer that takes
// every key away. Real ServerSync, WindowSync and WindowShell; no driver runs and nothing waits on time.
#include "desktop_test_harness.h"

#include "app/engine/ui_layer_store.h"

#include <chrono>
#include <cstdint>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>
#include <string_view>
#include <vector>

namespace {

using namespace nexus::app;
using namespace nexus::app::test;
namespace ci = nexus::core::interface;
namespace fs = std::filesystem;

#if defined(__APPLE__)
constexpr std::uint32_t kCommand = ci::mod::super;
#else
constexpr std::uint32_t kCommand = ci::mod::alt;
#endif
constexpr std::uint32_t kDown = 0xFF54u, kEscape = 27u;

void press(Desktop& desktop, std::uint32_t sym, std::uint32_t modifiers = 0, bool repeated = false) {
    ci::Input key;
    key.kind = ci::InputKind::key_down;
    key.key_sym = sym;
    key.modifiers = modifiers;
    key.repeated = repeated;
    desktop.window().route_input(key);
}

bool menu_open(Desktop& desktop) {
    return desktop.shell().active_tab_menu() == window::TabMenuKind::SessionMenu;
}

void put_layer(engine::UnifiedServerEngine& server, Desktop& desktop, std::string_view document) {
    namespace layer = engine::ui_layer_store;
    const auto held = [&] { return desktop.window_sync()->get(layer::kLayerKind, layer::kLayerKey); };
    const auto before = held();
    store::AdditiveRecordBuilder record;
    record.add_str(std::string(document)).add_u64(2);
    auto tx = server.store().begin();
    require(tx->put(layer::kLayerKind, layer::kLayerKey, record.finish()).is_ok(), "put the layer");
    require(tx->commit().is_ok(), "commit the layer");
    require(desktop.pump_until([&] {
                const auto now = held();
                return now && (!before || now->version != before->version);
            }),
            "the window holds the new layer");
}

std::string read_text(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    require(static_cast<bool>(in), "read a script");
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

void edit(const fs::path& path, const std::string& text, int seconds) {
    const auto was = fs::last_write_time(path);
    write_fixture(path, text);
    fs::last_write_time(path, was + std::chrono::seconds(seconds));
}

void test_live_keys(const char* repo_root) {
    Scratch state("nexus-window-keys");
    write_roster_fixtures(state.path, R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true}]})");
    const fs::path game = state.path / "game";
    fs::create_directories(game);
    fs::copy(fs::path(repo_root) / "scripts", game / "scripts", fs::copy_options::recursive);

    PerSessionMockHost host([](const std::string&, std::string_view) { return std::vector<std::string>{}; });
    bus::ManualClock clock;
    engine::EngineConfig config;
    config.state_dir = state.path.string();
    config.game_dir = game.string();
    config.day1_bridge_nova_clis = false;
    config.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b9a1";
    config.clock_override = &clock;
    config.driver_process_host_override = &host;
    config.local_roster_window = true;
    engine::UnifiedServerEngine server(config);
    const auto opening = server.open();
    if (!opening.ok()) throw std::runtime_error("fresh server: " + opening.what);
    Desktop desktop(server, config);
    desktop.select(desktop.tab("alpha"));

    // 1. As shipped.
    press(desktop, kDown, kCommand, true);
    require(!menu_open(desktop), "a held chord alone opens nothing");
    press(desktop, kDown, kCommand);
    require(menu_open(desktop), "Command-Down opens the session menu");
    press(desktop, kDown);
    require(menu_open(desktop), "Down is the open menu's");
    press(desktop, kEscape);
    require(!menu_open(desktop), "Escape closes the menu");

    // 2. The person's layer rebinds the keys, the whole map.
    put_layer(server, desktop, R"({"version":1,"settings":{"window_keys":{"Command+J":"next_session"}}})");
    press(desktop, kDown, kCommand);
    require(!menu_open(desktop), "the old chord is bound to nothing");
    press(desktop, 'j', kCommand);
    require(menu_open(desktop), "the layer's chord opens the menu at the next press");
    press(desktop, kEscape, kCommand);
    require(!menu_open(desktop), "Escape closes the menu with Command held too");

    // 3. Keys that are no map: the shipped ones stand.
    put_layer(server, desktop, R"({"version":1,"settings":{"window_keys":7}})");
    press(desktop, kDown, kCommand);
    require(menu_open(desktop), "a layer the rules cannot read leaves the shipped keys");
    press(desktop, kEscape);
    put_layer(server, desktop, R"({"version":1,"settings":{}})");

    // 4. The script itself, edited on disk while the window runs.
    const fs::path script = game / "scripts/views/window_config.star";
    std::string text = read_text(script);
    const std::string shipped = "\"Command+ArrowDown\": \"next_session\"";
    const auto where = text.find(shipped);
    require(where != std::string::npos, "the shipped key is in window_config.star");
    // Its own test of the shipped keys is in window_rules.star; a person who rebinds a key edits that too.
    fs::path rules = game / "scripts/views/window_rules.star";
    std::string rules_text = read_text(rules);
    for (std::size_t at = rules_text.find("def test_"); at != std::string::npos; at = rules_text.find("def test_", at)) {
        rules_text.replace(at, 9, "def off_");
    }
    text.replace(where, shipped.size(), "\"Command+G\": \"next_session\"");
    edit(rules, rules_text, 2);
    edit(script, text, 2);
    bool changed = false;
    const auto reload = desktop.window().reload_starlark_if_changed(&changed);
    if (!reload.ok) throw std::runtime_error("the edited script: " + reload.error);
    require(changed, "the edited script loaded with no restart");
    press(desktop, kDown, kCommand);
    require(!menu_open(desktop), "the script's old chord is bound to nothing");
    press(desktop, 'g', kCommand);
    require(menu_open(desktop), "the script's new chord opens the menu at the next press");
    press(desktop, kEscape);

    edit(script, text + "\ndef broken(:\n", 4);
    require(!desktop.window().reload_starlark_if_changed(&changed).ok, "a broken script is refused");
    press(desktop, 'g', kCommand);
    require(menu_open(desktop), "and the last good keys stand");
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::cerr << "usage: engine_desktop_window_keys_test <repo>\n";
        return 2;
    }
    try {
        test_live_keys(argv[1]);
    } catch (const std::exception& e) {
        std::cerr << "FAIL engine_desktop_window_keys: " << e.what() << "\n";
        return 1;
    }
    std::cout << "PASS engine_desktop_window_keys\n";
    return 0;
}
