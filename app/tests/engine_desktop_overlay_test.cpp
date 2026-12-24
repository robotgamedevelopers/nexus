// The overlay's side in the window child, through the real desktop engine (roadmap row 4.8; app/engine/window_overlay.h).
// The test is core: it asks, reads what the window sends as core would, and says what happened.
//
//   1. nothing is said before core asks; then v1's shipped settings, once;
//   2. live: the settings layer, then the script, each one message; a setting out of its range, and a script that
//      breaks, leave the last good ones;
//   3. Escape hides the overlay: on the page, on the lock screen, never while a card is open, never on its repeat;
//   4. what core says is heard: launched, shown, hidden, and over the lock screen too;
//   5. a message cut short, too long or out of range is refused.
#include "app/engine/overlay_channel.h"
#include "app/engine/ui_layer_store.h"
#include "app/engine/window_overlay.h"
#include "app/engine/window_painter.h"
#include "app/engine/window_sounds.h"
#include "app/window_audio/tests/ui_audio_steps.h"
#include "desktop_test_harness.h"

#include <iostream>
#include <sstream>
#include <utility>

namespace {

using namespace nexus::app;
using namespace nexus::app::test;
namespace fs = std::filesystem;
namespace ci = nexus::core::interface;
namespace oc = engine::overlay_channel;
namespace wa = window_audio;

// A window that draws, and takes no input of its own: every key goes to the game's rules.
class Page final : public engine::WindowPainter {
public:
    bool show(const std::string&, const std::string&, std::string&) override { return true; }
    bool paint(const engine::WindowPaint& f, Events&, std::string&) override {
        f.rgba->assign(static_cast<std::size_t>(f.width_px) * f.height_px * 4u, 7);
        return true;
    }
    bool input(const ci::Input&, double, Events&) override { return false; }
    bool focused_input(const ci::Input&, double, Events&) override { return false; }
    bool holds_press() const override { return false; }
    void cancel(double, bool, bool) override {}
    void forget() override {}
    engine::WindowOutput output() const override { return {}; }
    bool wants_frame(double) const override { return false; }
};

struct Said { oc::ToCore what{}; oc::OverlaySettings settings; };

std::vector<Said> said(Desktop& desktop) {
    std::vector<Said> out;
    for (const auto& channel : desktop.window().overlay().take()) {
        Said each;
        require(oc::decode(channel, each.what, each.settings), "core reads what the window sends");
        out.push_back(each);
    }
    return out;
}

void settle(Desktop& desktop) {
    desktop.pump();
    desktop.window().refresh_overlay(true);
}

oc::OverlaySettings one_settings(Desktop& desktop, const char* why) {
    settle(desktop);
    const auto all = said(desktop);
    require(all.size() == 1 && all[0].what == oc::ToCore::settings, why);
    return all[0].settings;
}

void set_layer(engine::UnifiedServerEngine& server, Desktop& desktop, const std::string& settings) {
    const auto version = [&] {
        return desktop.window_sync()->record_version(engine::ui_layer_store::kLayerKind, engine::ui_layer_store::kLayerKey);
    };
    const auto before = version();
    store::AdditiveRecordBuilder record;
    record.add_str("{\"settings\":" + settings + ",\"version\":1}").add_u64(2);
    auto tx = server.store().begin();
    require(tx->put(engine::ui_layer_store::kLayerKind, engine::ui_layer_store::kLayerKey, record.finish()).is_ok() &&
                tx->commit().is_ok(), "save the layer");
    require(desktop.pump_until([&] { return version() != before; }),
            "the window holds the layer");
}

std::vector<Said> escape(Desktop& desktop, bool repeated = false) {
    ci::Input input;
    input.kind = ci::InputKind::key_down;
    input.key_sym = 27;
    input.repeated = repeated;
    desktop.window().route_input(input);
    return said(desktop);
}

bool one_hide(const std::vector<Said>& all) { return all.size() == 1 && all[0].what == oc::ToCore::hide; }

void refusals() {
    oc::OverlaySettings settings, out;
    settings.hide_when_apps_open = {"com.example.One", "com.example.Two"};
    settings.timing.show_seconds = 0;
    oc::ToCore what{};
    const auto good = oc::data(oc::kToCore, oc::payload_of(settings));
    require(oc::decode(good, what, out) && what == oc::ToCore::settings && out.timing.show_seconds == 0 &&
                out.hide_when_apps_open == settings.hide_when_apps_open && out.hotkey_code == "Backquote" &&
                oc::payload_of(out) == good.payload, "settings come back as they went");
    for (std::size_t n = 0; n < good.payload.size(); ++n) {
        auto cut = good;
        cut.payload.resize(n);
        require(!oc::decode(cut, what, out), "a message cut short");
    }
    auto longer = good;
    longer.payload.push_back(0);
    require(!oc::decode(longer, what, out), "a message with more behind it");
    settings.timing.hide_seconds = 2;
    require(!oc::decode(oc::data(oc::kToCore, oc::payload_of(settings)), what, out), "a fade of two seconds");
    settings.timing.hide_seconds = 0.12;
    settings.hotkey_modifiers = 0;
    require(!oc::decode(oc::data(oc::kToCore, oc::payload_of(settings)), what, out), "a hotkey with no modifier");
    settings.hotkey_modifiers = ci::mod::super;
    settings.hide_when_apps_open.assign(65, "com.example.App");
    require(!oc::decode(oc::data(oc::kToCore, oc::payload_of(settings)), what, out), "65 apps");
    oc::FromCore heard{};
    require(!oc::decode(oc::data(oc::kFromCore, {5}), heard) && !oc::decode(oc::data(oc::kFromCore, {}), heard),
            "a word core does not have");
}

void run(const fs::path& repo_root) {
    refusals();
    Scratch state("nexus-desktop-overlay");
    write_roster_fixtures(state.path, R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true}]})");
    fs::create_directories(state.path / "game");
    fs::copy(repo_root / "scripts", state.path / "game" / "scripts", fs::copy_options::recursive);
    PerSessionMockHost host([](const std::string&, std::string_view) { return std::vector<std::string>{}; });
    bus::ManualClock clock;
    engine::EngineConfig config;
    config.state_dir = state.path.string();
    config.game_dir = (state.path / "game").string();
    config.day1_bridge_nova_clis = false;
    config.clock_override = &clock;
    config.driver_process_host_override = &host;
    config.local_roster_window = true;
    engine::UnifiedServerEngine server(config);
    require(server.open().ok(), "open the server");
    auto tape = std::make_shared<wa::Tape>();
    config.window_sound_output = wa::silentOutput(tape);
    config.window_sound_thread = false;
    config.window_painter = std::make_shared<Page>();
    std::string opened;
    bool no_browser = false;
    config.open_url = [&](const std::string& url) {
        opened = url;
        return url.rfind("https://", 0) == 0;
    };
    config.url_not_opened = [&] { return std::exchange(no_browser, false); };
    Desktop desktop(server, config);
    const auto alpha = desktop.tab("alpha");
    desktop.select(alpha);

    {
        // Asked before the server's first word: its layer may name other settings, so nothing is said yet.
        sync::MemoryChannelPair link;
        engine::UnifiedWindowEngine early(config);
        require(early.open(&link.window_side()).ok(), "open a window with no server yet");
        require(early.overlay_heard(oc::encode(oc::FromCore::ask)), "core asks it");
        early.refresh_overlay(true);
        require(!early.window_sync()->ready() && early.overlay().take().empty(), "it waits for the server's layer");
    }
    settle(desktop);
    require(escape(desktop).empty(), "a window core never asked says nothing");
    const auto hear = [&](oc::FromCore word) { require(desktop.window().overlay_heard(oc::encode(word)), "core's word"); };
    hear(oc::FromCore::ask);
    const auto shipped = one_settings(desktop, "asked, it sends its settings once");
    require(shipped.timing.show_seconds == 0.12 && shipped.timing.hide_seconds == 0.12 && shipped.timing.scale_from == 0.98 &&
                shipped.key_check_seconds == 0.5 && shipped.protect_focus && shipped.foreground_priority && shipped.accessory &&
                shipped.hotkey_code == "Backquote" && shipped.hotkey_modifiers == ci::mod::super &&
                shipped.hide_when_apps_open == std::vector<std::string>{"com.blacktree.Quicksilver"}, "v1's shipped overlay");
    settle(desktop);
    require(said(desktop).empty(), "nothing changed, nothing sent");

    set_layer(server, desktop, R"({"hide_when_apps_open":["com.example.Launcher"],"ui_style":{"overlay_show_seconds":0}})");
    const auto mine = one_settings(desktop, "the layer is live");
    require(mine.timing.show_seconds == 0 && mine.timing.hide_seconds == 0.12 &&
                mine.hide_when_apps_open == std::vector<std::string>{"com.example.Launcher"}, "the layer's settings");
    set_layer(server, desktop, R"({"ui_style":{"overlay_show_seconds":5}})");
    settle(desktop);
    require(said(desktop).empty(), "a show of five seconds leaves the last good settings");
    set_layer(server, desktop, R"({})");
    require(one_settings(desktop, "the layer is gone").timing.show_seconds == 0.12, "back to the shipped ones");

    // The script: another hotkey, taken while the window runs; then one that does not compile.
    const fs::path script = state.path / "game" / engine::kWindowOverlayModule;
    std::ifstream in(script);
    std::ostringstream text;
    text << in.rdbuf();
    auto edited = text.str();
    const std::string from = "config[\"overlay_hotkey\"][\"modifiers\"],", to = "\"Command+Shift\",";
    require(edited.find(from) != std::string::npos, "the script's line");
    edited.replace(edited.find(from), from.size(), to);
    edited.resize(edited.find("def test_settings_follow_the_layer"));  // its own test holds the shipped hotkey
    const auto was = fs::last_write_time(script);
    const auto write = [&](const std::string& body, int later) {
        write_fixture(script, body);
        fs::last_write_time(script, was + std::chrono::seconds(later));
    };
    write(edited, 2);
    require(one_settings(desktop, "the script is live").hotkey_modifiers == (ci::mod::super | ci::mod::shift), "the new hotkey");
    write("def settings(layer = {}:\n", 4);
    settle(desktop);
    require(said(desktop).empty(), "a broken script leaves the last good settings");
    write(text.str(), 6);
    require(one_settings(desktop, "the script mended").hotkey_modifiers == ci::mod::super, "the shipped hotkey again");

    require(one_hide(escape(desktop)), "Escape hides the overlay");
    require(escape(desktop, true).empty(), "a held Escape does nothing more");
    desktop.window().overlay().hide(true);
    const auto handed = said(desktop);
    require(handed.size() == 1 && handed[0].what == oc::ToCore::hide_hand_off, "a hand-off is said as one");
    require(!desktop.window().open_url()("file:///x") && said(desktop).empty(), "an address that is refused hides nothing");
    require(desktop.window().open_url()("https://example.com/a") && opened == "https://example.com/a", "a link is opened");
    const auto linked = said(desktop);
    require(linked.size() == 1 && linked[0].what == oc::ToCore::hide_hand_off, "and the overlay gives the browser the screen");
    no_browser = true;
    settle(desktop);
    const auto again = said(desktop);
    require(again.size() == 1 && again[0].what == oc::ToCore::show, "with no browser it shows again, once");

    // Hidden, the window draws nothing, and an edited script still counts as new for the next frame that is drawn.
    const fs::path theme = state.path / "game" / "scripts/views/theme.star";
    set_layer(server, desktop, R"({"tab_style":{"selected_opacity":0.25}})");
    settle(desktop);
    (void)said(desktop);
    std::ifstream theme_in(theme);
    std::ostringstream theme_text;
    theme_text << theme_in.rdbuf();
    const auto changes = desktop.window().script_changes();
    write_fixture(theme, theme_text.str() + "\n# edited\n");
    fs::last_write_time(theme, fs::last_write_time(theme) + std::chrono::seconds(8));
    (void)desktop.window().reload_starlark_if_changed();  // the look a heartbeat makes
    require(desktop.window().script_changes() > changes && !desktop.window().scripts_drawn(), "found between frames");
    desktop.pump();
    require(desktop.window().scripts_drawn(), "and drawn by the next");

    wa::UiAudioSteps voice{desktop.window().sounds().voice()};
    auto tickets = voice.tickets();
    const auto heard = [&](oc::FromCore word, const char* why) {
        hear(word);
        require(voice.tickets() == ++tickets, why);
    };
    heard(oc::FromCore::launched, "the launch is heard");
    heard(oc::FromCore::shown, "a show is heard");
    heard(oc::FromCore::hidden, "a hide is heard");

    auto& lock = desktop.shell().client_lock();
    lock = window::ClientLock(600.0, true);  // on, and locked as it opens
    require(!lock.draws_content(), "locked");
    require(one_hide(escape(desktop)), "Escape on the lock screen hides the overlay");
    require(!lock.draws_content(), "and unlocks nothing");
    // A password typed blindly is told to no script: one that would hide the overlay on any key hides it on none of it.
    auto greedy = text.str();
    const std::string rule = "return chord == normal_chord(ui_keys(client_config(layer), platform).get(\"dismiss\", \"\"), platform)";
    require(greedy.find(rule) != std::string::npos, "the lock's rule");
    greedy.replace(greedy.find(rule), rule.size(), "return True");
    greedy.resize(greedy.find("def test_settings_follow_the_layer"));
    write(greedy, 8);
    settle(desktop);
    (void)said(desktop);
    for (const std::uint32_t sym : {'h', 'U', '7', ' ', '!'}) {
        ci::Input key;
        key.kind = ci::InputKind::key_down;
        key.key_sym = key.key_code = sym;
        desktop.window().route_input(key);
        require(said(desktop).empty(), "a key that types is told to no script while locked");
    }
    require(one_hide(escape(desktop)), "and Escape still is");
    heard(oc::FromCore::shown, "a show is heard over the lock screen");
}

}  // namespace

int main(int argc, char** argv) {
    try {
        require(argc == 2, "expected the source root");
        run(argv[1]);
        std::cout << "desktop overlay passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "desktop overlay: " << error.what() << '\n';
        return 1;
    }
}
