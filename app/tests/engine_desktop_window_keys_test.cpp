// The session menu's keys in the real window engine come from the game's rules (scripts/views/window_rules.star), live:
//   1. as shipped: Command-Down opens the session menu, its own keys move and close it, a held chord opens nothing;
//   2. the person's layer rebinds them (window_keys), and the next press follows it; the old chord does nothing;
//   3. a layer whose keys cannot be read leaves the last good keys standing;
//   4. a key changed in the script on disk acts at the next press, with no restart; a broken script changes nothing;
//   5. with the Prax window's host in front (a painter that draws and takes nothing), the tab keys and hide mode go
//      through window.star event: a number selects its tab, a held key does nothing more, the layer rebinds them.
//   6. a font, a word, a width and a key of the layer are in the next frame and act at the next press, and a layer with one
//      bad value in it is not taken at all;
//   7. what is no layer (a dashboard's script, a damaged record) leaves the last good one, and one value v1 went on
//      without is put aside alone.
// It would catch: a chord table left in C++, a layer or a script read once at the start, and a bad layer that takes
// every key away. Real ServerSync, WindowSync and WindowShell; no driver runs and nothing waits on time.
#include "desktop_test_harness.h"

#include "app/engine/ui_layer_store.h"
#include "app/engine/window_painter.h"

#include <chrono>
#include <cstdint>
#include <fstream>
#include <iostream>
#include <iterator>
#include <memory>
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

// A window that draws the hand-drawn picture and takes no input of its own, so that every key reaches the game.
class Bystander final : public engine::WindowPainter {
public:
    std::string theme, view;   // the last the game made
    bool show(const std::string& of_theme, const std::string& of_view, std::string&) override {
        theme = of_theme;
        view = of_view;
        return true;
    }
    bool paint(const engine::WindowPaint& frame, Events&, std::string&) override {
        comfort = frame.comfort;
        *frame.rgba = std::vector<std::uint8_t>(frame.legacy.rgba,
                                                frame.legacy.rgba + std::size_t{frame.width_px} * frame.height_px * 4u);
        return true;
    }
    bool input(const ci::Input&, double, Events&) override { return false; }
    bool focused_input(const ci::Input&, double, Events&) override { return false; }
    bool holds_press() const override { return false; }
    void cancel(double, bool, bool) override {}
    void forget() override {}
    engine::WindowOutput output() const override { return {}; }
    bool wants_frame(double) const override { return false; }

    engine::WindowComfort comfort;
};

void test_live_keys(const char* repo_root) {
    Scratch state("nexus-window-keys");
    write_roster_fixtures(state.path, R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true},)"
        R"({"name":"beta","accounts":["fixture"]}]})");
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
    const auto painter = std::make_shared<Bystander>();
    config.window_painter = painter;
    config.window_comfort = [] { return engine::WindowComfort{true, true}; };
    engine::UnifiedServerEngine server(config);
    const auto opening = server.open();
    if (!opening.ok()) throw std::runtime_error("fresh server: " + opening.what);
    Desktop desktop(server, config);
    desktop.select(desktop.tab("alpha"));

    desktop.render_once();
    require(painter->comfort.reduced_motion && painter->comfort.saving_power, "what the system says of motion is drawn by");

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

    // 3. Keys that are no map: the last good ones stand.
    put_layer(server, desktop, R"({"version":1,"settings":{"window_keys":7}})");
    press(desktop, kDown, kCommand);
    require(!menu_open(desktop), "the shipped chord is not brought back over the person's");
    press(desktop, 'j', kCommand);
    require(menu_open(desktop), "a layer the rules cannot read leaves the last good keys");
    press(desktop, kEscape);
    put_layer(server, desktop, R"({"version":1,"settings":{"window_keys":{"Command+J":"next_session"},"find_keys":7}})");
    press(desktop, 'j', kCommand);
    require(menu_open(desktop), "nor does a part of it that only the whole answer reads take the keys away");
    press(desktop, kEscape);
    put_layer(server, desktop, R"({"version":1,"settings":{}})");

    // 4. The script itself, edited on disk while the window runs.
    const fs::path script = game / "scripts/views/window_config.star";
    std::string text = read_text(script);
    const std::string shipped = "\"Command+ArrowDown\": \"next_session\"";
    const auto where = text.find(shipped);
    require(where != std::string::npos, "the shipped key is in window_config.star");
    text.replace(where, shipped.size(), "\"Command+G\": \"next_session\"");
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
    press(desktop, kEscape);
    edit(script, text, 6);
    require(desktop.window().reload_starlark_if_changed(&changed).ok, "the script is whole again");

    // 5. The tab keys and hide mode, through the window's host.
    const auto selected = [&] { return desktop.shell().tab_strip().active_tab_id(); };
    const auto& tabs = desktop.shell().tab_strip().tabs();
    require(tabs.size() >= 2, "the window has two tabs");
    const auto first = tabs[0].tab_id, second = tabs[1].tab_id;
    press(desktop, '2', kCommand);
    require(selected() == second, "Command-2 selects the second tab");
    press(desktop, '1', kCommand);
    require(selected() == first, "Command-1 selects the first");
    press(desktop, '2', kCommand, true);
    require(selected() == first, "a held key's repeat selects nothing");
    press(desktop, 0xFF53u, kCommand);
    require(selected() == second, "Command-Right steps to the next tab");
    const bool hidden = desktop.shell().hide_mode_config().enabled;
    press(desktop, 'h', kCommand);
    require(desktop.shell().hide_mode_config().enabled != hidden, "Command-H turns hide mode");
    press(desktop, 'h', kCommand, true);
    require(desktop.shell().hide_mode_config().enabled != hidden, "and once a press");
    put_layer(server, desktop, R"({"version":1,"settings":{"window_keys":{"Command+9":"tab_1"}}})");
    desktop.render_once();
    press(desktop, '1', kCommand);
    require(selected() == second, "the layer's map has no Command-1");
    press(desktop, '9', kCommand);
    require(selected() == first, "and its Command-9 selects the first tab");
    put_layer(server, desktop, R"({"version":1,"settings":{"window_keys":{"Command+J":5}}})");
    desktop.render_once();
    press(desktop, 0xFF53u, kCommand);
    require(selected() == second, "a bad entry takes no tab key away");
    press(desktop, '9', kCommand);
    require(selected() == first, "and the last good layer's keys stand");

    // Typing, on an AI's tab.
    desktop.select(desktop.tab("alpha"));
    const auto asked = desktop.window().window_host()->event_calls();
    ci::Input typed;
    typed.kind = ci::InputKind::text;
    typed.text = "word";
    desktop.window().route_input(typed);
    for (const char c : std::string("word")) press(desktop, static_cast<std::uint32_t>(c));
    require(desktop.window().window_host()->event_calls() == asked, "typing asks the game nothing");
    require(desktop.shell().draft_for_session(desktop.tab("alpha").session_id).text == "word", "and the prompt has the text");

    // Hide mode unbound: the hand-drawn window's fixed key does nothing either.
    put_layer(server, desktop, R"({"version":1,"settings":{"hide_mode_keys":[]}})");
    desktop.render_once();
    const bool was = desktop.shell().hide_mode_config().enabled;
    press(desktop, 'h', kCommand);
    press(desktop, 'h', kCommand, true);
    require(desktop.shell().hide_mode_config().enabled == was, "an unbound Command-H does nothing");

    // A session key on that same chord is the session menu's.
    put_layer(server, desktop, R"({"version":1,"settings":{"window_keys":{"Control+H":"next_session"}}})");
    desktop.render_once();
    require(!menu_open(desktop), "no menu yet");
    press(desktop, 'h', ci::mod::control);
    require(menu_open(desktop), "a session key on a hand-drawn key's chord opens the menu");
    press(desktop, kEscape);

    // 6. A font, a word, a width and a key, set while the window runs: the next frame and the next press have them.
    const auto has = [](const std::string& where, const std::string& what) { return where.find(what) != std::string::npos; };
    put_layer(server, desktop, R"({"version":1,"settings":{"ui_fonts":{"mono":"Menlo"},"ui_text":{"show_details":"Look closer"},)"
                               R"("prompt_style":{"width":77},"find_keys":{"Command+J":"open"}}})");
    desktop.render_once();
    require(has(painter->theme, "Menlo"), "the layer's font is in the theme");
    require(has(painter->view, "Look closer"), "its word is in the view");
    require(has(painter->view, "\"width_percent\":77"), "and its width");
    press(desktop, 'j', kCommand);
    require((desktop.shell().transcript_control().find_open || desktop.shell().transcript_find_open()), "and its key opens the find bar");
    // One value the window cannot take: nothing of that layer is drawn, and the one before it stands.
    put_layer(server, desktop, R"({"version":1,"settings":{"ui_fonts":{"mono":"Courier"},"message_card":{"radius":65},)"
                               R"("window_keys":{"Command+Y":"next_session"}}})");
    desktop.render_once();
    press(desktop, 'y', kCommand);
    require(!menu_open(desktop), "nor do its keys act");
    require(has(painter->theme, "Menlo") && !has(painter->theme, "Courier"), "a layer v1 refused is not taken at all");

    // 7. What the store holds is not always what nexus_ui wrote. A dashboard's script, and a record that is damaged or of
    //    another version, are no layer: the last good one stands, its keys too.
    for (const char* document : {R"({"version":1,"settings":{"ui_fonts":{"mono":"Courier"},"window_keys":{"Command+Y":"next_session"},)"
                                 R"("dashboards":{"sprint":{"script":"globalThis.x = 1"}}}})",
                                 R"({"version":2,"settings":{"ui_fonts":{"mono":"Courier"}}})", R"({"version":1,"settings":[]})", "not json"}) {
        put_layer(server, desktop, document);
        desktop.render_once();
        require(has(painter->theme, "Menlo") && !has(painter->theme, "Courier"), "no layer: the last good font stands");
        require(!has(desktop.window().window_layer(), "script"), "and no script comes with one");
    }
    //    A value v1 took and went on without is put aside alone.
    put_layer(server, desktop, R"({"version":1,"settings":{"ui_fonts":{"mono":"Courier"},"lock_idle_minutes":241}})");
    desktop.render_once();
    require(has(painter->theme, "Courier") && !has(desktop.window().window_layer(), "241"), "the rest of the layer loads");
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
