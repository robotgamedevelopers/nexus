// The window's sounds through the real desktop engine (roadmap row 4.6; docs/ui-spec/09-sound.md), over a silent output:
// nothing reaches a device. The test takes the voice's turns itself (config.window_sound_thread false), so what it hears
// is what the output would have played, sample for sample, and it is held against what v1.0.80's own code rendered
// (tests/fixtures/window-sounds).
//
//   1. the event-to-cue map, every row of the spec's 9.5, each event raised once;
//   2. the rows whose happening the window has today, by the person's own input: a tab, a send, a command, the session
//      menu, the archive question;
//   3. the lock screen: nothing is heard over it but the overlay's own cues;
//   4. /quiet and /loud: one conversation, kept in the client's home, never sent;
//   5. a live edit: a cue's shape in the layer, the map in the script, and a script that breaks.
#include "app/engine/ui_layer_store.h"
#include "app/engine/window_actions.h"
#include "app/engine/window_sounds.h"
#include "app/window_audio/tests/sound_fixture.h"
#include "app/window_audio/tests/ui_audio_steps.h"
#include "desktop_test_harness.h"

#include <algorithm>
#include <iostream>
#include <sstream>

namespace {

using namespace nexus::app;
using namespace nexus::app::test;
namespace fs = std::filesystem;
namespace ci = nexus::core::interface;
namespace wa = nexus::app::window_audio;

#if defined(__APPLE__)
constexpr auto kCommand = ci::mod::super;
#else
constexpr auto kCommand = ci::mod::alt;
#endif
constexpr std::uint32_t kEnter = 13, kEscape = 27, kDown = 0xFF54;

void need(bool ok, const std::string& what) {
    if (!ok) throw std::runtime_error(what);
}

std::string read_file(const fs::path& path) {
    std::ifstream in(path);
    std::ostringstream text;
    text << in.rdbuf();
    return text.str();
}

// What the window's output played since the last ask.
class Ear {
public:
    Ear(engine::UnifiedWindowEngine& window, std::shared_ptr<wa::Tape> tape, const std::vector<wa::sound_fixture::Cue>& v1)
        : steps_{window.sounds().voice()}, tape_(std::move(tape)), v1_(v1), asked_(steps_.tickets()) {}

    // One cue, v1's `name`; "" for silence: no cue was asked for at all.
    void hears(const std::string& name, const std::string& why) {
        need(steps_.tickets() == asked_ + (name.empty() ? 0u : 1u),
             why + ": " + std::to_string(steps_.tickets() - asked_) + " cues, not " + (name.empty() ? "none" : "one"));
        asked_ = steps_.tickets();
        if (name.empty()) return;
        const auto cue = std::find_if(v1_.begin(), v1_.end(), [&](const auto& c) { return c.name == name; });
        need(cue != v1_.end(), "the fixture has " + name);
        need(plays() == cue->samples, why + ": it is not v1's " + name);
    }
    // The samples of the one cue asked for, without the silence after it.
    std::vector<float> plays() {
        steps_.press(0);
        auto heard = tape_->frames(48000);
        need(!steps_.sounding(), "a cue is over in a second");
        while (!heard.empty() && heard.back() == 0) heard.pop_back();
        // A cue ends in silence of its own: as many samples as v1's cue of that length has.
        for (const auto& cue : v1_) {
            if (cue.samples.size() < heard.size()) continue;
            auto padded = heard;
            padded.resize(cue.samples.size());
            if (wa::sound_fixture::same(padded, cue.samples)) return cue.samples;
        }
        return heard;
    }
    void from_here() { asked_ = steps_.tickets(); }
    void skip() {
        from_here();
        (void)plays();
    }

private:
    wa::UiAudioSteps steps_;
    std::shared_ptr<wa::Tape> tape_;
    const std::vector<wa::sound_fixture::Cue>& v1_;
    std::uint64_t asked_;
};

void press(Desktop& desktop, std::uint32_t key, std::uint32_t modifiers = 0, bool repeated = false) {
    ci::Input input;
    input.kind = ci::InputKind::key_down;
    input.key_sym = key;
    input.modifiers = modifiers;
    input.repeated = repeated;
    desktop.window().route_input(input);
}

void type(Desktop& desktop, const std::string& text) {
    ci::Input input;
    input.kind = ci::InputKind::text;
    input.text = text;
    desktop.window().route_input(input);
}

void set_layer(engine::UnifiedServerEngine& server, Desktop& desktop, const std::string& settings) {
    store::AdditiveRecordBuilder record;
    record.add_str("{\"settings\":" + settings + ",\"version\":1}").add_u64(2);
    auto tx = server.store().begin();
    require(tx->put(engine::ui_layer_store::kLayerKind, engine::ui_layer_store::kLayerKey, record.finish()).is_ok() &&
                tx->commit().is_ok(), "save the layer");
    const auto want = settings;
    require(desktop.pump_until([&] {
                const auto held = desktop.window_sync()->get(engine::ui_layer_store::kLayerKind,
                                                             engine::ui_layer_store::kLayerKey);
                const auto text = held ? engine::ui_layer_store::record_text(*held) : std::nullopt;
                return text && text->find(want) != std::string::npos;
            }), "the window holds the layer");
}

// The event-to-cue map of docs/ui-spec/09-sound.md 9.5, as v1.0.80 plays it.
void the_map(Desktop& desktop, Ear& ear) {
    struct Row { const char* event; const char* slot; bool overlay = false; bool silent = false; };
    namespace on = window::sound_event;
    const Row rows[] = {
        {on::kLaunched, "startup", true},
        {on::kOverlayShown, "open", true},
        {on::kOverlayHidden, "close", true},
        {on::kNudged, "nudge", false},
        {on::kPromptHeld, "hold", false, true},     // it has no gain
        {on::kPromptSent, "send", false},
        {on::kPromptShown, "send", false},
        {on::kPromptCleared, "discard", false},
        {on::kTabSelected, "tab", false},
        {on::kTabClosed, "session_close", false},
        {on::kSessionClosed, "session_close", false},
        {on::kSessionCreated, "session_new", false},
        {on::kAccountSignedIn, "ready", false},
        {on::kCopied, "copy", false},
        {on::kQuestionShown, "modal_open", false},
        {on::kQuestionAccepted, "select", false},
        {on::kModalAccepted, "confirm", false},
        {on::kModalCancelled, "cancel", false},
        {on::kDialogShown, "dialog", false},
        {on::kDialogMoved, "step", false},
        {on::kSessionMenuOpened, "session_menu_open", false},
        {on::kSessionMenuMoved, "step", false},
        {on::kSessionPicked, "confirm", false},
        {on::kSessionMenuDismissed, "menu_close", false, true},     // it has no entry
        {on::kAccountMenuOpened, "menu_open", false, true},         // nor has it
        {on::kAccountMenuMoved, "step", false},
        {on::kAccountPicked, "confirm", false},
    };
    for (const auto& row : rows) {
        // The cue by its name first: some of the shipped ones are the same sound.
        const auto said = desktop.window().call_view(engine::kWindowSoundsModule, "event", "[\"" + std::string(row.event) + "\",{}]");
        need(said.ok && said.result_json.find("\"cue\":\"" + std::string(row.slot) + "\"") != std::string::npos,
             std::string(row.event) + " plays sounds." + row.slot + ": " + said.result_json);
        desktop.window().sounds().raise(row.event, row.overlay);
        ear.hears(row.silent ? "" : row.slot, row.event);
    }
    // A cue a part of the window asks for as an action ({"do": "sound"}); one with no shape says so, and nothing plays.
    engine::WindowActionContext context{desktop.shell(), 0, nullptr, &desktop.window()};
    auto ran = engine::run_window_actions(context, R"([{"do": "sound", "cue": "ready"}])");
    require(ran.done == 1, "the sound action");
    ear.hears("ready", "the sound action");
    ran = engine::run_window_actions(context, R"([{"do": "sound"}])");
    require(ran.done == 0 && ran.refused.size() == 1, "a sound with no cue is refused");
    ran = engine::run_window_actions(context, R"([{"do": "sound", "cue": "no_such_cue"}])");
    require(ran.done == 1, "one with no entry is silent");
    ear.hears("", "no cue");
    std::string many = "[";
    for (int i = 0; i < 10000; ++i) many += R"({"do": "sound", "cue": "step"},)";
    ran = engine::run_window_actions(context, many + R"({"do": "sound", "cue": "ready"}])");
    require(ran.done == 10001, "ten thousand sounds at once");
    ear.hears("ready", "the last of them is the one asked for");
    // The script has these rows and no others.
    const auto map = desktop.window().call_view(engine::kWindowSoundsModule, "event", "[\"no_such_event\",{}]");
    require(map.ok && map.result_json == "[]", "an event the map does not name plays nothing");
}

void by_hand(engine::UnifiedServerEngine& server, Desktop& desktop, Ear& ear, const window::TabState& alpha, const window::TabState& beta) {
    auto& shell = desktop.shell();
    require(shell.select_tab(beta.tab_id, 0).is_ok(), "select beta");
    ear.hears("tab", "another tab selected");
    require(shell.select_tab(beta.tab_id, 0).is_ok(), "select beta again");
    ear.hears("", "the tab already selected");
    desktop.select(alpha);
    ear.hears("tab", "back to alpha");

    type(desktop, "Hello.");
    ear.hears("", "typing");
    press(desktop, kEnter);
    ear.hears("send", "Enter on text");
    for (int round = 0; round < 8 && !shell.draft_for_session(alpha.session_id).text.empty(); ++round) desktop.pump(1);
    require(shell.draft_for_session(alpha.session_id).text.empty(), "the prompt was taken");
    desktop.pump(24);
    ear.hears("", "the prompt showing in the transcript: its press had the sound");
    // One this window did not type: another device's, as far as its sounds know.
    require(desktop.window().submit_session_prompt(std::to_string(alpha.session_id), "From the phone.").is_ok(), "another device's prompt");
    ear.hears("", "on its way");
    desktop.pump(24);
    ear.hears("send", "a prompt from another device shows");
    // One that shows once the link is back was sent while it was down: no news, and no sound.
    require(desktop.window().submit_session_prompt(std::to_string(alpha.session_id), "Sent meanwhile.").is_ok(), "a prompt");
    (void)desktop.window_sync()->tick();
    server.pump_sync();
    desktop.window_sync()->on_link_reconnected();
    require(desktop.pump_until([&] {
                const auto* shown = desktop.transcript(alpha.session_id);
                const auto& entries = shown->committed_entries();
                return std::any_of(entries.begin(), entries.end(), [](const auto& e) { return e.text == "Sent meanwhile."; });
            }), "it shows");
    ear.hears("", "a prompt from while the link was down");
    require(desktop.window().submit_session_prompt(std::to_string(alpha.session_id), "And now.").is_ok(), "another");
    desktop.pump(24);
    ear.hears("send", "one after the link is back");
    type(desktop, "/usage");
    press(desktop, kEnter);
    ear.hears("", "a command");
    for (int round = 0; round < 8 && !shell.draft_for_session(alpha.session_id).text.empty(); ++round) desktop.pump(1);

    // The session menu, with two sessions to choose from. No frame is drawn meanwhile, so the roster stays as set.
    require(shell.set_tab_sessions(alpha.tab_id, {alpha.session_id, alpha.session_id + 1000}).is_ok(), "a second session");
    press(desktop, kDown, kCommand);
    ear.hears("session_menu_open", "the session menu opens");
    press(desktop, kDown);
    ear.hears("step", "its light moves");
    press(desktop, kEscape);
    ear.hears("", "Escape out of the session menu");
    require(shell.active_tab_menu() == window::TabMenuKind::None, "Escape closed the menu");
    (void)shell.click_active_tab(0);
    ear.hears("session_menu_open", "a click on the selected tab");
    press(desktop, kEnter);
    ear.hears("", "Enter with no row lit: nothing is picked");
    (void)shell.click_active_tab(0);
    ear.hears("session_menu_open", "the menu again");
    press(desktop, kDown);
    ear.hears("step", "the first row lit");
    press(desktop, kEnter);
    ear.hears("confirm", "Enter on it");
    require(shell.step_session(alpha.tab_id, 1, 0).is_ok(), "back to the first session");
    ear.skip();
    press(desktop, kEnter);
    ear.hears("confirm", "a pick by the keys");
    require(shell.set_tab_sessions(alpha.tab_id, {alpha.session_id}).is_ok(), "one session again");
    (void)shell.click_active_tab(0);
    ear.hears("", "a click where there is one session");
    require(shell.step_session(alpha.tab_id, 1, 0).is_ok(), "the menu of one row");
    ear.hears("session_menu_open", "the menu of one row opens");
    require(shell.step_session(alpha.tab_id, 1, 0).is_ok(), "a step in it");
    ear.hears("", "a light with nowhere to go");
    shell.close_tab_menu(alpha.tab_id);

    // Command-W's question, and the close with no question.
    bool dirty = true;
    shell.set_session_archive_handlers(
        [&](std::uint64_t, std::uint64_t) { return window::SessionArchiveTarget{alpha.session_id, "Survey", dirty}; },
        [](std::uint64_t, std::uint64_t) { return true; });
    window::KeyEvent close{window::KeyCode::CharW};
    close.super_or_cmd = true;
    (void)shell.key_press(close, 1);
    ear.hears("modal_open", "\"Archive Survey?\" shows");
    (void)shell.key_press(window::KeyEvent{window::KeyCode::Escape}, 1);
    ear.hears("cancel", "Escape on it");
    (void)shell.key_press(close, 1);
    ear.skip();
    (void)shell.key_press(window::KeyEvent{window::KeyCode::Enter}, 1);
    ear.hears("select", "Enter on it, and no close cue beside it");
    dirty = false;
    (void)shell.key_press(close, 1);
    ear.hears("session_close", "a clean session closed");
    shell.set_session_archive_handlers({}, {});
}

void the_lock(Desktop& desktop, Ear& ear) {
    auto& lock = desktop.shell().client_lock();
    lock = window::ClientLock(60.0, true);
    require(!lock.draws_content(), "the window is locked");
    desktop.window().sounds().raise(window::sound_event::kPromptShown);
    (void)desktop.shell().sounds().raise(window::sound_event::kTabSelected, lock.draws_content());
    std::string error;
    require(desktop.window().sounds().play("ready", error), "an action's cue is let go, not an error");
    ear.hears("", "what an AI did, behind the lock screen");
    desktop.window().sounds().raise(window::sound_event::kOverlayShown, true);
    ear.hears("open", "the overlay shows with the lock screen up");
    lock = window::ClientLock(600.0, false);    // off, as the desktop opens it
    require(lock.draws_content(), "unlocked");
}

void run(const char* repo_root) {
    const auto v1 = wa::sound_fixture::load(std::string(repo_root) + "/tests/fixtures/window-sounds");
    require(!v1.empty(), "the recorded sounds read");

    Scratch state("nexus-sounds");
    write_roster_fixtures(state.path,
        R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true},)"
        R"({"name":"beta","accounts":["fixture"]}]})");
    fs::create_directories(state.path / "game");
    fs::copy(fs::path(repo_root) / "scripts", state.path / "game" / "scripts", fs::copy_options::recursive);
    fs::create_directories(state.path / "client");

    // Every prompt is answered at once, so that the next is taken, and shows, as soon as it comes.
    PerSessionMockHost host([](const std::string&, std::string_view line) -> std::vector<std::string> {
        for (const char* prompt : {"Hello.", "From the phone.", "Sent meanwhile.", "And now."}) {
            if (line.find(prompt) == std::string_view::npos) continue;
            return {R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"m"}}})",
                    make_text_delta("Yes."),
                    R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"content_block_stop","index":0}})",
                    R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_stop"}})",
                    R"({"type":"result","subtype":"success","is_error":false,"result":"Yes."})"};
        }
        return {};
    });
    bus::ManualClock clock;
    engine::EngineConfig config;
    config.state_dir = state.path.string();
    config.roster_selection_path = (state.path / "client" / "selection.bin").string();
    config.game_dir = (state.path / "game").string();
    config.day1_bridge_nova_clis = false;
    config.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7aa";
    config.clock_override = &clock;
    config.driver_process_host_override = &host;
    config.local_roster_window = true;

    engine::UnifiedServerEngine server(config);
    require(server.open().ok(), "open the server");
    auto tape = std::make_shared<wa::Tape>();
    config.window_sound_output = wa::silentOutput(tape);
    config.window_sound_thread = false;
    const fs::path choices = state.path / "client" / "session-quiet.txt";

    {
        Desktop desktop(server, config);
        Ear ear(desktop.window(), tape, v1);
        require(wa::UiAudioSteps{desktop.window().sounds().voice()}.tickets() == 0,
                "opening a window and putting back its selection plays nothing");
        const auto alpha = desktop.tab("alpha"), beta = desktop.tab("beta");
        desktop.select(alpha);
        ear.skip();
        the_map(desktop, ear);
        by_hand(server, desktop, ear, alpha, beta);
        the_lock(desktop, ear);

        // /quiet: this conversation alone, never sent.
        const auto sent = desktop.window_sync()->pending_command_count();
        type(desktop, " /quiet ");
        press(desktop, kEnter);
        ear.hears("", "/quiet itself");
        require(desktop.shell().draft_for_session(alpha.session_id).text.empty() &&
                    desktop.window_sync()->pending_command_count() == sent, "/quiet ran in the window and left the draft");
        require(desktop.window().sounds().quiet(), "alpha is quiet");
        desktop.window().sounds().raise(window::sound_event::kPromptShown);
        ear.hears("", "a cue in a quiet conversation");
        require(desktop.shell().select_tab(beta.tab_id, 0).is_ok(), "to beta");
        ear.hears("tab", "beta is loud");
        desktop.select(beta);       // drawn, so that its prompt has the keyboard
        type(desktop, "/quiet please");
        press(desktop, kEnter);
        require(!desktop.window().sounds().quiet() &&
                    desktop.shell().draft_for_session(beta.session_id).text == "/quiet please",
                "words after /quiet are refused and stay in the prompt");
        desktop.shell().draft_for_session(beta.session_id) = window::DraftState{};
        desktop.select(alpha);
        ear.hears("", "back into a quiet conversation");
        // Whether a pick and a close are heard goes by the conversation they are made in, not the one they lead to.
        auto& shell = desktop.shell();
        require(shell.set_tab_sessions(alpha.tab_id, {alpha.session_id, alpha.session_id + 1000}).is_ok(), "a loud second session");
        require(shell.select_session(alpha.tab_id, alpha.session_id + 1000, 0).is_ok(), "pick it");
        ear.hears("", "a pick made in a quiet conversation");
        require(shell.select_session(alpha.tab_id, alpha.session_id, 0).is_ok(), "pick the quiet one");
        ear.hears("confirm", "a pick made in a loud one");
        desktop.select(beta);
        ear.hears("tab", "to beta again");
        type(desktop, "/quiet");
        press(desktop, kEnter);
        require(desktop.window().sounds().quiet(), "beta is quiet too");
        window::TabState terminal;
        terminal.tab_id = 900;
        terminal.group = window::TabGroup::Terminal;
        terminal.title = "sh";
        require(shell.open_tab(terminal).is_ok() && shell.select_tab(terminal.tab_id, 0).is_ok(), "a terminal beside beta");
        ear.hears("tab", "a terminal is no quiet conversation");
        require(shell.close_tab(terminal.tab_id, 0).is_ok() && shell.tab_strip().active_tab_id() == beta.tab_id,
                "closed, it leaves the quiet beta selected");
        ear.hears("session_close", "a close made in a terminal");
        desktop.select(beta);
        type(desktop, "/loud");
        press(desktop, kEnter);
        ear.hears("", "beta loud again");
    }
    const auto rows = read_file(choices);
    need(rows.find("alpha") != std::string::npos && rows.find(" 1\n") != std::string::npos &&
             std::count(rows.begin(), rows.end(), '\n') == 1, "session-quiet.txt holds alpha's row: " + rows);
    {
        // The next window has the choice, and /loud takes it back.
        Desktop desktop(server, config);
        Ear ear(desktop.window(), tape, v1);
        const auto alpha = desktop.tab("alpha");
        desktop.select(alpha);
        require(desktop.window().sounds().quiet(), "alpha is quiet in the next window");
        type(desktop, "/loud");
        press(desktop, kEnter);
        require(!desktop.window().sounds().quiet(), "/loud");
        ear.hears("", "/loud itself");
        desktop.window().sounds().raise(window::sound_event::kPromptShown);
        ear.hears("send", "a loud conversation");

        // Live: the layer changes a cue's shape, on the next press.
        set_layer(server, desktop, R"({"sounds":{"tab":{"from_hz":300,"to_hz":300,"duration_ms":20,"gain":0.3}}})");
        desktop.window().sounds().raise(window::sound_event::kTabSelected);
        wa::Chirp mine{300, 300, 20, 0.3f};
        auto want = wa::renderCue(mine, 48000);
        while (!want.empty() && want.back() == 0) want.pop_back();
        require(ear.plays() == want, "the layer's cue is what plays");
        ear.from_here();
        // A layer whose cue is no cue silences that cue alone.
        set_layer(server, desktop, R"({"sounds":{"tab":"ding"}})");
        desktop.window().sounds().raise(window::sound_event::kTabSelected);
        ear.hears("", "a cue that names nothing");
        desktop.window().sounds().raise(window::sound_event::kPromptSent);
        ear.hears("send", "the others play on");

        // Live: the map, in the script; then a script that does not compile leaves the last good one.
        const fs::path script = state.path / "game" / engine::kWindowSoundsModule;
        const auto edit = [&](const std::string& text, int later) {
            const auto was = fs::last_write_time(script);
            write_fixture(script, text);
            fs::last_write_time(script, was + std::chrono::seconds(later));
            desktop.pump();
        };
        auto text = read_file(script);
        const std::string row = "\"prompt_sent\": \"send\"";
        const auto at = text.find(row);
        require(at != std::string::npos, "the map's row for a send");
        text.replace(at, row.size(), "\"prompt_sent\": \"copy\"");
        edit(text, 2);
        desktop.window().sounds().raise(window::sound_event::kPromptSent);
        ear.hears("copy", "an edited map");
        // Many sounds for one event: the last is the one asked for.
        const std::string one = "return [{\"do\": \"sound\", \"cue\": slot}] if slot else []";
        const auto said = text.find(one);
        require(said != std::string::npos, "what an event returns");
        auto many = text;
        many.replace(said, one.size(), "return [{\"do\": \"sound\", \"cue\": \"step\"}] * 5000 + [{\"do\": \"sound\", \"cue\": slot}]");
        const auto its_test = many.find("def test_every_event_has_a_known_cue");
        require(its_test != std::string::npos, "the script's own test of it");
        edit(many.substr(0, its_test), 4);
        desktop.window().sounds().raise(window::sound_event::kPromptSent);
        ear.hears("copy", "the last of five thousand");
        edit("def event(name, layer = {}:\n", 6);
        desktop.window().sounds().raise(window::sound_event::kPromptSent);
        ear.hears("copy", "a broken script leaves the last good map");
    }
    require(read_file(choices).empty(), "/loud took the row away");
}

}  // namespace

int main(int argc, char** argv) {
    try {
        require(argc == 2, "expected the source root");
        run(argv[1]);
        std::cout << "desktop sounds passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "desktop sounds: " << error.what() << '\n';
        return 1;
    }
}
