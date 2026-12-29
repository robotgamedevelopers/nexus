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

#include "app/engine/secret_service.h"
#include "app/engine/terminals_file.h"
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

double held_seconds = 100;      // the time of the frames and the input in test_typed_early

// Typed into a window that has drawn a frame and knows no tab, nor which was the last: the first roster names it.
int test_typed_with_no_tab(engine::UnifiedServerEngine& server, engine::EngineConfig config) {
    enum class Then { Roster, Late, Card, Lock, Terminal };
    int failed = 0, n = 0;
    for (const Then then : {Then::Roster, Then::Late, Then::Card, Then::Lock, Then::Terminal}) {
        ++n;
        const auto file = [&](const char* name) { return config.state_dir + "/no-tab-" + std::to_string(n) + name; };
        config.composer_checkpoint_path = file("-composers.bin");
        config.roster_selection_path = file("-selection.bin");
        if (then == Then::Terminal) {
            // The last window was on a terminal: its tab comes on a channel of its own, after the server's tabs, and what is
            // typed is the shell's. No AI's draft has it.
            const auto home = std::filesystem::path(config.state_dir) / "on-a-terminal";
            std::filesystem::create_directories(home);
            config.composer_checkpoint_path = (home / "composers.bin").string();
            config.roster_selection_path = (home / "selection.bin").string();
            engine::WindowTerminals::Kept kept;
            kept.tab = engine::WindowTerminals::kFirstTab;
            kept.terminal = 7;
            kept.selected = true;
            require(engine::TerminalsFile((home / "terminals.json").string()).flush({kept}).ok(), "the last window's terminal");
        }
        sync::MemoryChannelPair link;
        if (then == Then::Terminal) link.hold_window_to_server(terminals::kChannelTerminals, true);     // the tabs are first
        engine::UnifiedWindowEngine window(config);
        sync::ServerOptions options;
        options.expose_kind = engine::local_window_record_kind;
        require(server.start_sync_channel(link.server_side(), std::move(options)).ok(), "a server for it");
        require(window.open(&link.window_side(), false).ok(), "a window with nothing kept");
        std::uint64_t frame = 0;
        std::vector<std::uint8_t> rgba;
        const auto draw = [&] {
            require(window.render_surface_rgba("scripts/sprint/dashboard.star", "build_sprint_dashboard", "", ++frame, 640, 360,
                                               rgba, 1.0f, nullptr, true).ok(), "a frame");
        };
        const auto send = [&](ci::InputKind kind, const std::string& text, std::uint32_t sym = 0) {
            ci::Input input;
            input.kind = kind;
            input.text = text;
            input.key_sym = sym;
            window.route_input(input);
        };
        draw();
        send(ci::InputKind::text, "first wordz");
        send(ci::InputKind::key_down, "", 8);
        send(ci::InputKind::text, "s");
        send(ci::InputKind::key_down, "", 13);
        send(ci::InputKind::text, "and more");
        draw();
        require(window.flush_composer_checkpoint_for_test().ok(), "what is kept is on the disk");
        std::ifstream kept(config.composer_checkpoint_path, std::ios::binary);
        const std::string bytes((std::istreambuf_iterator<char>(kept)), std::istreambuf_iterator<char>());
        bool ok = bytes.find("first word") == std::string::npos;     // in memory only, until it has a tab
        if (then == Then::Late) held_seconds += 6;
        if (then == Then::Card) {
            require(window.shell().open_ai_vault_prompt(0, "beta", "fixture", "EXAMPLE_KEY", "ask-1", "a made-up reason").is_ok(),
                    "a card over all of it");
            draw();
            (void)window.shell().cancel_secret_dialog();
        }
        if (then == Then::Lock) {
            auto& lock = window.shell().client_lock();
            lock = window::ClientLock(60, true);
            draw();
            require(lock.answer(lock.prompt(), window::LockAnswer::Granted, held_seconds), "locked, and unlocked");
        }
        for (int i = 0; i < 8; ++i) {
            server.pump_sync();
            // The tabs are in the strip and not drawn, and the terminal is still to come.
            if (then == Then::Terminal) send(ci::InputKind::text, "typed on");
            draw();
            if (then == Then::Terminal && window.shell().tab_strip().active_tab() != nullptr) break;
        }
        std::string all;
        for (const auto& tab : window.shell().tab_strip().tabs()) {
            if (tab.session_id != 0) all += window.shell().draft_for_session(tab.session_id).text;
        }
        const auto* tab = window.shell().tab_strip().active_tab();
        require(tab != nullptr && (tab->session_id != 0 || then == Then::Terminal), "the roster names a tab");
        const std::string want = then == Then::Roster ? "first words\nand more" : "";
        ok = ok && all == want && window.shell().draft_for_session(tab->session_id).text == want;
        if (then == Then::Terminal) {
            // Should the terminal never come, the prompt that shows is typed into as ever.
            draw();
            send(ci::InputKind::text, "as ever");
            ok = ok && tab->session_id != 0 && window.shell().draft_for_session(tab->session_id).text == "as ever";
        }
        if (!ok) std::cerr << "FAIL typed with no tab, case " << n << ": '" << all << "'\n";
        failed += !ok;
        server.stop_sync_channel();
    }
    return failed;
}

// What is typed for a prompt that is only coming (UnifiedWindowEngine::take_early): the words are in that tab's draft at
// once, Enter is not pressed for him, and nothing is kept anywhere else. Each case is judged by itself.
int test_typed_early(const char* repo_root) {
    constexpr std::uint32_t kBackspace = 8, kEnter = 13;
    Scratch state("nexus-typed-early");
    write_roster_fixtures(state.path, R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true},)"
        R"({"name":"beta","accounts":["fixture"]}]})");
    PerSessionMockHost host([](const std::string&, std::string_view) { return std::vector<std::string>{}; });
    bus::ManualClock clock;
    engine::EngineConfig config;
    config.state_dir = state.path.string();
    config.repo_root = repo_root;
    config.day1_bridge_nova_clis = false;
    config.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b9a1";
    config.clock_override = &clock;
    config.driver_process_host_override = &host;
    config.local_roster_window = true;
    config.composer_checkpoint_path = (state.path / "composers.bin").string();
    config.roster_selection_path = (state.path / "selection.bin").string();
    config.frame_time_override = [](std::uint64_t) {
        return std::chrono::steady_clock::time_point(
            std::chrono::duration_cast<std::chrono::steady_clock::duration>(std::chrono::duration<double>(held_seconds)));
    };
    engine::UnifiedServerEngine server(config);
    const auto opening = server.open();
    if (!opening.ok()) throw std::runtime_error("fresh server: " + opening.what);
    const auto type = [](engine::UnifiedWindowEngine& window, std::string_view text) {
        ci::Input input;
        input.kind = ci::InputKind::text;
        input.text = std::string(text);
        window.route_input(input);
    };
    const auto key = [](engine::UnifiedWindowEngine& window, std::uint32_t sym) {
        ci::Input input;
        input.kind = ci::InputKind::key_down;
        input.key_sym = sym;
        window.route_input(input);
        input.kind = ci::InputKind::key_up;
        window.route_input(input);
    };
    std::ofstream(state.path / "notes.txt", std::ios::binary) << "the notes";
    ci::Input pasted_file;
    pasted_file.kind = ci::InputKind::paste;
    pasted_file.files = {(state.path / "notes.txt").string()};
    pasted_file.text = pasted_file.files[0];
    int failed = 0;
    const auto check = [&failed](bool ok, const std::string& what) {
        if (ok) return;
        ++failed;
        std::cerr << "FAIL typed early: " << what << "\n";
    };
    std::uint64_t beta_session = 0;
    std::vector<std::uint8_t> handover;
    {
        Desktop desktop(server, config);
        auto& shell = desktop.shell();
        auto& window = desktop.window();
        const auto alpha = desktop.tab("alpha"), beta = desktop.tab("beta");
        beta_session = beta.session_id;
        const auto draft = [&](const window::TabState& t) { return shell.draft_for_session(t.session_id).text; };
        const auto choose = [&](const window::TabState& t) {
            require(shell.select_tab(t.tab_id, 0).is_ok(), "choose a tab");
            require(shell.focused_composer_session() == 0, "its composer is not there yet");
        };
        const auto wipe = [&](const window::TabState& t) { shell.draft_for_session(t.session_id) = {}; };

        // Its own tab's, whichever is chosen after it, and back again.
        desktop.select(alpha);
        choose(beta);
        type(window, "wordz");
        key(window, kBackspace);
        type(window, "s");
        choose(alpha);
        key(window, 'o');       // a key that writes comes before its text, as the system sends them
        type(window, "others");
        desktop.render_once();
        check(draft(beta) == "words" && draft(alpha) == "others",
              "each tab has what was typed for it: '" + draft(beta) + "' and '" + draft(alpha) + "'");
        wipe(alpha);
        wipe(beta);

        // Enter too early sends nothing, least of all words from before that he has not seen; pressed again it does.
        choose(beta);
        shell.draft_for_session(beta.session_id).text = "delete the old branch ";
        shell.draft_for_session(beta.session_id).caret = shell.draft_for_session(beta.session_id).selection_anchor = 22;
        type(window, "ok");
        key(window, kEnter);
        desktop.pump();
        check(draft(beta) == "delete the old branch ok", "an early Enter does not send an old draft: '" + draft(beta) + "'");
        key(window, kEnter);
        check(draft(beta).empty(), "once the composer is there Enter is Enter: '" + draft(beta) + "'");
        desktop.pump();
        wipe(beta);

        // A secret card comes with the first frame, or is open and not drawn yet: the words are the tab's, not the secret's.
        const auto& card = shell.secret_dialog();
        choose(alpha);
        choose(beta);
        type(window, "fix the tests");
        key(window, kEnter);
        type(window, "and the docs");
        require(shell.open_secret_prompt(beta.tab_id, "beta", "fixture", "EXAMPLE_KEY").is_ok(), "an AI asks for a secret");
        type(window, " too");
        key(window, kEnter);
        check(card.is_open() && card.card().pill.secret_bytes.empty(), "a card nobody has seen has nothing of what is typed");
        desktop.render_once();
        check(card.is_open() && card.card().pill.secret_bytes.empty(), "nor when it is drawn");
        check(draft(beta) == "fix the tests\nand the docs too", "it is the tab's draft: '" + draft(beta) + "'");
        type(window, "x");
        check(card.card().pill.secret_bytes.size() == 1, "typed at the drawn card it is the card's");
        (void)shell.cancel_secret_dialog();
        desktop.pump();
        wipe(beta);
        // The same in a tab whose composer is there.
        desktop.select(beta);
        require(shell.open_secret_prompt(beta.tab_id, "beta", "fixture", "EXAMPLE_KEY").is_ok(), "another ask");
        type(window, "still mine");
        check(card.card().pill.secret_bytes.empty() && draft(beta) == "still mine", "typed as a card opens: '" + draft(beta) + "'");
        // Another card in its place, with no frame between: this one he has not seen.
        (void)shell.cancel_secret_dialog();
        wipe(beta);
        require(shell.open_secret_prompt(beta.tab_id, "beta", "fixture", "SECOND_KEY").is_ok(), "a second ask");
        desktop.render_once();
        (void)shell.cancel_secret_dialog();
        require(shell.open_secret_prompt(beta.tab_id, "beta", "fixture", "THIRD_KEY").is_ok(), "and a third");
        type(window, "for the prompt");
        check(card.card().pill.secret_bytes.empty() && draft(beta) == "for the prompt", "a second card is as unseen as the first");
        // A window is not replaced while a card is up: core would hold the rest of the secret for the next window's prompt.
        check(window.card_takes_keys(), "the window says that a card has the keys, and is not replaced");
        (void)shell.cancel_secret_dialog();
        check(!window.card_takes_keys(), "it does no more once the card is gone");
        // And core is told before it asks the server, which ends with its answer.
        (void)window.take_update_hold();
        require(shell.open_secret_prompt(beta.tab_id, "beta", "fixture", "FOURTH_KEY").is_ok(), "a fourth");
        const auto holds = window.take_update_hold();
        check(holds && holds->name == ci::kWindowHoldsChannel && holds->payload == std::vector<std::uint8_t>{1}, "an update waits for the card");
        (void)shell.cancel_secret_dialog();
        const auto over = window.take_update_hold();
        check(over && over->payload == std::vector<std::uint8_t>{0}, "and no longer");
        desktop.pump();
        wipe(beta);

        // The card goes by itself while he types: the rest of the secret is no draft. A moment later he types as ever.
        require(server.secrets() != nullptr && server.secrets()->ask_vault(beta.session_id, "EXAMPLE_KEY",
                    [](const signin::SecretReply&) {}, false).empty(), "an AI asks, through the server");
        desktop.pump();
        require(card.is_open(), "its card is up");
        type(window, "MADE_UP_");
        clock.advance(11 * 60 * 1000);
        (void)server.tick_bus();
        desktop.pump();
        require(!card.is_open(), "the ask has ended");
        // Slowly, from paper: the second is a quiet one, and starts again with each key that is dropped.
        for (const char* part : {"SEC", "RET", "_VAL", "UE"}) {
            type(window, part);
            held_seconds += 0.6;
        }
        check(draft(beta).empty(), "the rest of the secret is in no draft: '" + draft(beta) + "'");
        wipe(beta);
        held_seconds += 1.5;
        type(window, "words");
        check(draft(beta) == "words", "and then he types as ever: '" + draft(beta) + "'");

        // A file pasted for a prompt that is only coming is above that prompt when it comes, whichever tab is chosen since; its
        // path is not typed.
        wipe(beta);
        wipe(alpha);
        desktop.select(alpha);
        choose(beta);
        window.route_input(pasted_file);
        choose(alpha);
        window.finish_prompt_files({});
        desktop.render_once();
        const auto files = [&](const window::TabState& t) { return shell.draft_for_session(t.session_id).quoted_images; };
        check(files(beta).size() == 1 && files(beta)[0].path == "notes.txt" && window::ready_image(files(beta)[0]) &&
                  draft(beta).empty() && files(alpha).empty() && draft(alpha).empty(), "a file pasted early is its tab's");

        // A long text pasted early is a file, as it is once the prompt is there.
        wipe(beta);
        desktop.select(alpha);
        choose(beta);
        ci::Input long_paste;
        long_paste.kind = ci::InputKind::paste;
        long_paste.text = std::string(40000, 'a');
        window.route_input(long_paste);
        check(draft(beta).empty() && files(beta).size() == 1 && files(beta)[0].path == "pasted.txt" &&
                  window::quoted_bytes(files(beta)[0]).size() == 40000, "a long text pasted early is a file, whole");

        // Replaced: the next window has the words.
        wipe(beta);
        desktop.select(alpha);
        choose(beta);
        type(window, "carried over");
        require(window.save_handover(handover).ok(), "hand over");
        check(draft(beta) == "carried over", "the words are in the draft that is handed over");
        wipe(beta);
        require(window.flush_composer_checkpoint_for_test().ok(), "kept");
    }
    // A window that knows no tab yet (another's words are to come), and a card over it: a secret typed there is in no draft
    // and in no file.
    {
        sync::MemoryChannelPair link;
        engine::UnifiedWindowEngine window(config);
        require(window.open(&link.window_side(), true).ok(), "a window that waits for another's words");
        const std::string secret = "MADE_UP_SECRET_VALUE";
        type(window, "before");
        require(window.shell().open_ai_vault_prompt(0, "beta", "fixture", "EXAMPLE_KEY", "ask-1", "a made-up reason").is_ok(), "a card over all of it");
        for (const char c : secret) type(window, std::string_view(&c, 1));
        // They come, and now it knows a tab whose draft could have it.
        require(window.restore_handover(handover).ok(), "the other's words come");
        type(window, "!");
        (void)window.shell().cancel_secret_dialog();
        std::vector<std::uint8_t> out;
        require(window.save_handover(out).ok(), "hand over");
        check(std::string(out.begin(), out.end()).find(secret) == std::string::npos, "no secret in what is handed over");
        check(window.shell().draft_for_session(beta_session).text.find(secret) == std::string::npos, "no secret in a draft");
        require(window.flush_composer_checkpoint_for_test().ok(), "on the disk");
    }
    {
        std::ifstream file(config.composer_checkpoint_path, std::ios::binary);
        const std::string kept((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
        check(kept.find("MADE_UP_SECRET_VALUE") == std::string::npos, "no secret in the composers' file");
        std::filesystem::remove(config.composer_checkpoint_path);
    }
    // A terminal is in front before the server's tabs are there, as in a window that has just taken over: what is typed is the
    // terminal's, and no AI's draft has it.
    {
        sync::MemoryChannelPair link;
        engine::UnifiedWindowEngine window(config);
        require(window.open(&link.window_side(), false).ok(), "a window before its tabs");
        window::TabState terminal;
        terminal.tab_id = 9001;
        terminal.group = window::TabGroup::Terminal;
        terminal.title = "zsh";
        require(window.shell().open_tab(terminal).is_ok() && window.shell().select_tab(9001, 0).is_ok(), "a terminal is in front");
        type(window, "MADE_UP_SUDO_PASSWORD");
        window.route_input(pasted_file);
        window.finish_prompt_files({});
        const auto& kept = window.shell().draft_for_session(beta_session);
        check(kept.text.find("SUDO") == std::string::npos && kept.quoted_images.empty(), "typed into a terminal: '" + kept.text + "'");
    }
    // Two windows, one after the other, that end before their first frame: what was typed in each is there after both.
    for (const char* text : {"one ", "two"}) {
        sync::MemoryChannelPair link;
        engine::UnifiedWindowEngine window(config);
        require(window.open(&link.window_side(), false).ok(), "a window that has only just come");
        type(window, text);
        // No tab is there yet: a file goes where the words go.
        window.route_input(pasted_file);
        window.finish_prompt_files({});
        const auto& attached = window.shell().draft_for_session(beta_session).quoted_images;
        check(attached.size() == 1 && window::ready_image(attached[0]), "a file pasted in a window that has only just come");
        require(window.flush_composer_checkpoint_for_test().ok(), "on the disk");
    }
    failed += test_typed_with_no_tab(server, config);
    Desktop desktop(server, config);
    const auto& both = desktop.shell().draft_for_session(beta_session).text;
    check(both == "one two", "typed in two windows that were lost: '" + both + "'");
    return failed;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::cerr << "usage: engine_desktop_window_keys_test <repo>\n";
        return 2;
    }
    try {
        test_live_keys(argv[1]);
        if (test_typed_early(argv[1]) != 0) return 1;
    } catch (const std::exception& e) {
        std::cerr << "FAIL engine_desktop_window_keys: " << e.what() << "\n";
        return 1;
    }
    std::cout << "PASS engine_desktop_window_keys\n";
    return 0;
}
