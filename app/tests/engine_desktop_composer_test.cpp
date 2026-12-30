// The prompt, from the key to the driver, through the real window and server (rows 4.4 and 4.5, piece W3): the LOCKED
// table of docs/ui-configuration.md ("In the composer | Press | Result") row by row, with its sound; then what is held
// and sent across a tab switch, a refusal, a reopened window and a handover; then a rule and a key changed live.
//
// Built twice: with the hand-drawn window, on every compiler, and with the Prax window (NEXUS_TEST_PRAX_WINDOW), where
// each key goes through the drawn prompt (app/window_prax/elements/prompt.cpp) and the game's event.
#include "desktop_test_harness.h"
#include "app/drivers/json.h"
#include "app/engine/ui_layer_store.h"
#if defined(NEXUS_TEST_PRAX_WINDOW)
#include "app/window_prax/prax_painter.h"
#endif
#include "window_ear.h"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>
#include <vector>

namespace {

using namespace nexus::app;
using namespace nexus::app::test;
namespace fs = std::filesystem;
namespace ci = nexus::core::interface;
using Texts = std::vector<std::string>;

#if defined(__APPLE__)
constexpr auto kCommand = ci::mod::super;
#else
constexpr auto kCommand = ci::mod::alt;     // the key beside the space bar (app/engine/window_keys.h)
#endif
constexpr auto kForce = kCommand | ci::mod::shift;
constexpr std::uint32_t kEnter = 13, kBackspace = 8;

constexpr char kResult[] = R"({"type":"result","subtype":"success","is_error":false,"result":"done"})";
constexpr char kStart[] =
    R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"m"}}})";

void edit(const fs::path& file, const std::string& from, const std::string& to) {
    std::ifstream in(file);
    std::string text{std::istreambuf_iterator<char>(in), {}};
    in.close();
    const auto at = text.find(from);
    require(at != std::string::npos, "the text to edit is in the script");
    text.replace(at, from.size(), to);
    const auto before = fs::last_write_time(file);
    write_fixture(file, text);
    fs::last_write_time(file, before + std::chrono::seconds(5));
}

using Heard = std::vector<float>;

// One window's person: his keys, and what they sounded.
class Person {
public:
    Person(engine::UnifiedServerEngine& server, const engine::EngineConfig& config, std::shared_ptr<wa::Tape> tape,
           const std::vector<wa::sound_fixture::Cue>& v1, const std::vector<std::uint8_t>* handover = nullptr)
        : desk(server, drawn(config), handover), ear(desk.window(), std::move(tape), v1) {}
    void type(const std::string& text, ci::InputKind kind = ci::InputKind::text) {
        ci::Input input;
        input.kind = kind;
        input.text = text;
        desk.window().route_input(input);
    }
    // One press, and the sounds it made there and then.
    Heard press(std::uint32_t key, std::uint32_t modifiers = 0, bool repeat = false) {
        (void)ear.since();
        ci::Input input;
        input.kind = ci::InputKind::key_down;
        input.key_sym = key;
        input.modifiers = modifiers;
        input.repeated = repeat;
        desk.window().route_input(input);
        auto heard = ear.since();
        require(desk.window().flush_composer_checkpoint_for_test().ok(), "composer checkpoint written");
        return heard;
    }

    // Each window has a painter of its own.
    static engine::EngineConfig drawn(engine::EngineConfig config) {
#if defined(NEXUS_TEST_PRAX_WINDOW)
        config.window_painter = window_prax::make_prax_painter();
#endif
        return config;
    }

    Desktop desk;
    Ear ear;
};

void run(const char* repo_root) {
    const auto v1 = wa::sound_fixture::load(std::string(repo_root) + "/tests/fixtures/window-sounds");
    const auto cue = [&](const std::string& name) {
        const auto found = std::find_if(v1.begin(), v1.end(), [&](const auto& c) { return c.name == name; });
        require(found != v1.end(), "the recorded sound");
        return found->samples;
    };
    const Heard silent, send = cue("send"), nudge = cue("nudge"), discard = cue("discard");
    require(nudge != send && send != discard && nudge != discard, "three sounds");
    Scratch state("nexus-composer");
    write_roster_fixtures(state.path,
        R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true},{"name":"beta","accounts":["fixture"],"admin":true}]})");
    const fs::path game = state.path / "game";
    fs::create_directories(game);
    fs::copy(fs::path(repo_root) / "scripts", game / "scripts", fs::copy_options::recursive);

    Texts said;     // what the AI was given, in order, its exact words
    unsigned interrupts = 0;
    PerSessionMockHost host([&](const std::string& seat, std::string_view line) -> std::vector<std::string> {
        drivers::JsonValue frame;
        require(drivers::parse_json(line, frame).is_ok(), "the driver wrote a malformed frame");
        if (frame.get_str("type") == "control_request" && line.find("interrupt") != std::string_view::npos) ++interrupts;
        if (frame.get_str("type") != "user") return {};
        const auto* message = frame.get("message");
        require(message != nullptr && message->get_str("content").has_value(), "a prompt with no words");
        require(seat == "alpha", "a prompt went to the wrong AI");
        said.push_back(*message->get_str("content"));
        if (said.size() > 1 && frame.get_str("uuid"))
            return {R"({"type":"command_lifecycle","state":"completed","command_uuid":")" + *frame.get_str("uuid") + R"("})",
                    kStart, make_text_delta("working ")};
        return {kStart, make_text_delta("working ")};
    });

    bus::ManualClock clock;
    engine::EngineConfig config;
    config.state_dir = state.path.string();
    config.composer_checkpoint_path = (state.path / "composers.bin").string();
    config.game_dir = game.string();
    config.day1_bridge_nova_clis = false;
    config.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b8d4";
    config.clock_override = &clock;
    config.driver_process_host_override = &host;
    config.local_roster_window = true;
    engine::UnifiedServerEngine server(config);
    require(server.open().ok(), "open the server");
    auto tape = std::make_shared<wa::Tape>();
    config.window_sound_output = wa::silentOutput(tape);
    config.window_sound_thread = false;

    std::vector<std::uint8_t> handover;
    std::uint64_t sid = 0;
    const auto snap = [&] { return server.drivers().session(std::to_string(sid)); };
    {
        Person p(server, config, tape, v1);
        auto& desk = p.desk;
        const auto alpha = desk.tab("alpha");
        sid = alpha.session_id;
        desk.select(alpha);
        const auto draft = [&]() -> const window::DraftState& { return desk.shell().draft_for_session(sid); };
        const auto bubbles = [&] { return desk.window().sending_bubbles(sid); };
        const auto settled = [&] { return bubbles().empty() && desk.window_sync()->pending_command_count() == 0; };
        const auto flash = [&] { return desk.shell().cursor_for_session(sid).state().nudge_flash; };
        const auto nudges = [&] { return desk.shell().scanner_nudges(sid); };
        const auto idle = [&] {
            host.enqueue_stdout("alpha", kResult);
            require(desk.pump_until([&] { return snap()->open_turn == 0 && settled(); }), "the turn ends");
        };

        // Empty, nothing waiting, idle: Enter and Command-Enter are the nudge alone.
        require(p.press(kEnter) == nudge && flash() > 0, "an empty Enter nudges");
        p.type("  ");
        require(p.press(kEnter, kCommand) == nudge && draft().text.empty(), "spaces are nothing typed");
        desk.pump();
        require(desk.window_sync()->pending_command_count() == 0 && said.empty(), "and a nudge sends nothing");

#if defined(NEXUS_TEST_PRAX_WINDOW) && defined(__linux__)
        // The text's own keys, through the whole window, on a PC keyboard: Alt is Command, the Windows key is Option.
        {
            constexpr std::uint32_t kUp = 0xff52, kLeft = 0xff51, kHome = 0xff50;
            constexpr auto kOption = ci::mod::super;
            const auto is = [&](const std::string& want, const char* what) {
                require(draft().text == want, (std::string(what) + ": \"" + draft().text + "\"").c_str());
                p.press('a', kCommand);
                p.press(kBackspace);
                require(draft().text.empty(), "all selected and deleted");
            };
            p.type("abc");
            p.press(kEnter, ci::mod::shift);
            p.type("def");
            p.press(kUp);
            p.type("X");
            is("abcX\ndef", "Up in a draft of two lines");
            p.type("> red\n\n", ci::InputKind::paste);
            p.press(kBackspace);
            is("", "Backspace after a quote takes it whole");
            p.type("red blue");
            p.press(kLeft, kOption);
            p.type("X");
            is("red Xblue", "a word to the left");
            p.type("red");
            p.press('a', ci::mod::control);
            p.type("X");
            is("redX", "Control-A selects nothing, as on a Mac");
            p.type("abc");
            p.press(kHome, ci::mod::shift);
            p.type("X");
            is("X", "Shift-Home selects the line");
            p.type("abcd");
            p.press(kLeft);
            p.press(kLeft);
            p.press(kEnter, kOption);
            is("ab\ncd", "Option-Return breaks the line");
            p.type("abc");
            p.press(kLeft);
            p.press(kLeft, kForce);
            p.type("X");
            is("Xc", "Command-Shift-Left takes the selection to the start");
            // A chord bound to nothing does nothing: no find of the hand-drawn window's, no session archived.
            p.type("abc");
            for (const auto held : {std::uint32_t(ci::mod::control), std::uint32_t(kForce)}) {
                p.press('f', held);
                p.press('w', held);
            }
            require(!desk.shell().transcript_find_open() && !desk.shell().archive_question_open() &&
                        desk.shell().tab_strip().active_tab()->session_id == sid && desk.window_sync()->pending_command_count() == 0,
                    "a chord bound to nothing");
            is("abc", "and the draft stays");
            // A paste longer than the prompt holds is cut, and how much is said until the draft changes.
            p.type(std::string(30000, 'x'));
            p.type(">" + std::string(3999, 'x'), ci::InputKind::paste);
            const auto& cut = desk.shell().prompt_notes().cut();
            require(draft().text.size() == 32768 && cut && cut->session == sid && cut->given == 4000 && cut->omitted == 1232,
                    "how much of a paste was cut");
            p.press(kBackspace);
            desk.render_once();
            require(!cut, "nothing says so once the draft changed");
            p.press('a', kCommand);
            p.press(kBackspace);
            p.type("/help");
            p.press(kEnter);
            require(desk.shell().help_open() && draft().text.empty(), "/help opens its sheet and leaves the prompt");
            desk.shell().set_help(false);
            desk.render_once();
            p.press(kUp);
            is("/help", "Up brings the command back");
        }
#endif

        // Ordinary text, Enter: held, a paragraph each, exactly as typed. A held key's repeats do nothing.
        p.type("one");
        p.press(kEnter, ci::mod::shift);
        p.type("two");
        require(p.press(kEnter) == silent && draft().held_text == "one\ntwo" && draft().text.empty(), "Enter holds");
        require(p.press(kEnter, 0, true) == silent && draft().held_text == "one\ntwo", "a repeat is no press");
        p.type("/usr/three");
        p.press(kEnter);
        require(draft().held_text == "one\ntwo\n\n/usr/three" && desk.window_sync()->pending_command_count() == 0,
                "a second message is its own paragraph, and nothing was sent");

        // Another tab's prompt is its own; this one's is there on coming back.
        const auto beta = desk.tab("beta");
        desk.select(beta);
        require(desk.shell().draft_for_session(beta.session_id).held_text.empty(), "beta holds nothing");
        desk.select(alpha);

        // Empty, text held, Enter: released. Its bubble stands from the press until the transcript has it.
        require(p.press(kEnter) == send && draft().held_text.empty() && bubbles() == Texts{"one\ntwo\n\n/usr/three"},
                "an empty Enter sends what is held, on the press");
        for (unsigned round = 0; round < 48 && !settled(); ++round) {
            const auto* seen = desk.transcript(sid);
            const bool in_transcript = seen != nullptr && !seen->committed_entries().empty();
            require(in_transcript || !bubbles().empty(), "the message never leaves the screen");
            desk.pump(1);
        }
        require(settled() && said == Texts{"one\ntwo\n\n/usr/three"} && snap()->open_turn != 0, "sent once, word for word");
        require(desk.transcript(sid)->committed_entries().front().text == said.front(), "and in the transcript");

        // Empty, the AI works, nothing unread: the nudge alone.
        auto flashed = nudges();
        require(p.press(kEnter) == nudge && nudges() == flashed + 1, "a cosmetic nudge flashes the working bar");
        require(p.press(kEnter) == nudge && nudges() == flashed + 2, "and every press again");
#if defined(__linux__)
        // An image waits beside the prompt, not in it: Up still recalls.
        desk.shell().draft_for_session(sid).quoted_images.push_back(window::QuotedImageRef{"red.png", "", "", {1, 2, 3}, {}});
        p.press(0xff52);
        require(draft().text == said.front(), "Up recalls with an image waiting");
        desk.shell().draft_for_session(sid) = window::DraftState{};
        desk.render_once();
#endif
        desk.pump();
        require(said.size() == 1 && interrupts == 0, "it sends and stops nothing");

        // A draft, nothing waiting, Command-Enter: sent normally, no interrupt; the AI reads it in its own time.
        p.type("second");
        flashed = nudges();
        require(p.press(kEnter, kCommand) == send && desk.pump_until(settled), "Command-Enter sends the draft");
        require(nudges() == flashed, "a plain send flashes nothing");
        require(snap()->queue.size() == 1 && said.size() == 1, "and it waits for the AI");

        // Empty, the AI works with something unread, Enter: taken.
        require(p.press(kEnter) == nudge && desk.pump_until([&] { return said.size() == 2; }), "the nudge takes the queue");
        require(said.back() == "second" && snap()->queue.empty(), "the AI is given it");

        // Something unread, a draft, Command-Enter: the draft goes last and the AI is woken to read both.
        p.type("third");
        p.press(kEnter);
        p.press(kEnter);
        require(desk.pump_until(settled) && snap()->queue.size() == 1, "one waits");
        p.type("fourth");
        flashed = nudges();
        require(p.press(kEnter, kCommand) == nudge && desk.pump_until([&] { return said.size() == 3; }), "the full send");
        require(nudges() == flashed + 1, "a full send flashes the bar once");
        require(said.back() == "third\n\nfourth", "both, the draft last");

        // The same with the first still on its way: the take goes after it.
        p.type("fifth");
        p.press(kEnter);
        p.press(kEnter);
        require(p.press(kEnter, kCommand) == nudge && desk.pump_until([&] { return said.size() == 4; }), "before its echo");
        require(said.back() == "fifth", "the AI is given it");
#if defined(__linux__)
        // Keys faster than the frames: what is recalled is what the next letter edits, and what the next Backspace does,
        // though no frame has shown it yet.
        {
            constexpr std::uint32_t kUp = 0xff52;
            const auto older = [&](int times, bool drawn) {
                for (int i = 0; i < times; ++i) {
                    p.press(kUp);
                    if (drawn || i == 0) desk.render_once();
                }
            };
            const auto afresh = [&] {
                desk.shell().end_prompt_history();
                desk.shell().draft_for_session(sid) = window::DraftState{};
                desk.render_once();
            };
            afresh();
            // A goal's words, as v1.0.80 src/view.h goalSetText has them: to end one is no goal.
            require(engine::goal_set_text(" /goal  win it \n") == "win it" && engine::goal_set_text("/goal clear").empty() &&
                        engine::goal_set_text("/goal off").empty() && engine::goal_set_text("/goals x").empty() &&
                        engine::goal_set_text("/goal").empty(), "what a goal's words are");
            older(3, true);
            const std::string third = draft().text;
            afresh();
            older(1, true);
            require(!third.empty() && third != draft().text, "three prompts to go back over");
            afresh();
            older(3, false);
            p.type("x");
            require(draft().text == third + "x", ("two Ups and a letter in one frame: " + draft().text).c_str());
            afresh();
            older(3, false);
            p.press(kBackspace);
            require(draft().text == third.substr(0, third.size() - 1), ("and a Backspace: " + draft().text).c_str());
            afresh();
        }
#endif

        // Text held, with a new draft, Command-Enter: the full send.
        p.type("sixth");
        p.press(kEnter);
        p.type("seventh");
        require(p.press(kEnter, kCommand) == nudge && desk.pump_until([&] { return said.size() == 5; }), "held and drafted");
        require(said.back() == "sixth\n\nseventh", "as one message");

        // A draft for immediate attention, Command-Shift-Enter; then with nothing to send, the nudge alone.
        p.type("eighth");
        require(p.press(kEnter, kForce) == nudge && desk.pump_until([&] { return said.size() == 6; }), "the force full send");
        require(p.press(kEnter, kForce) == nudge, "and with nothing to send, the nudge");
        desk.pump();
        require(said.size() == 6 && said.back() == "eighth" && interrupts == 0, "nothing more was sent, or stopped");

        // Idle: a full send is sent, with nothing to interrupt.
        idle();
        p.type("ninth");
        require(p.press(kEnter, kForce) == nudge && desk.pump_until([&] { return said.size() == 7; }), "idle, forced");
        idle();
        p.type("tenth");
        p.press(kEnter);
        require(p.press(kEnter, kCommand) == nudge && desk.pump_until([&] { return said.size() == 8; }), "idle, held");
        idle();
        require(said.back() == "tenth" && interrupts == 0, "sent");

        // A command runs on every send key, with no sound, and leaves what is held.
        p.type("kept");
        p.press(kEnter);
        p.type("/model opus");
        require(p.press(kEnter, kForce) == silent && draft().text.empty() && draft().held_text == "kept" && bubbles().empty(),
                "a command is no message");
        require(desk.pump_until([&] { return snap()->config.model == "opus"; }) && said.size() == 8, "it was done");

        // Too long together: refused with a line, and both stay.
        p.type(std::string(window::kPromptBytes, 'x'));
        require(p.press(kEnter) == silent && draft().held_text == "kept" && draft().text.size() == window::kPromptBytes,
                "the draft and the held text stay");
        require(desk.shell().problem_lines().of(sid).find("The combined message exceeds 32 KB.") == 0, "and why is said");

        // Command-Delete clears it all, once; then there is nothing to clear.
        require(p.press(kBackspace, kCommand) == discard && draft().held_text.empty() && draft().text.empty(), "cleared");
        require(p.press(kBackspace, kCommand) == silent, "silent with nothing to clear");

        // A press in the conversation takes the prompt's selection off, so that no letter takes the text's place.
        p.type("hello world");
#if defined(NEXUS_TEST_PRAX_WINDOW)
        p.press('a', kCommand);
#else
        desk.shell().draft_for_session(sid).selection_anchor = 0;   // it has no key for it
#endif
        desk.render_once();
        require(draft().selection_anchor != draft().caret, "all of it selected");
        for (const auto kind : {ci::InputKind::pointer_down, ci::InputKind::pointer_up}) {
            ci::Input press;
            press.kind = kind;
            press.x = 500.0f;
            press.y = 300.0f;
            desk.window().route_input(press);
        }
        desk.render_once();
        require(draft().text == "hello world" && draft().selection_anchor == draft().caret, "a press takes the selection off");
#if defined(NEXUS_TEST_PRAX_WINDOW)
        p.type("X");
        require(draft().text == "hello worldX", ("and the letter goes after it: " + draft().text).c_str());
#else
        desk.select(beta);      // the press gave the conversation the keys
        desk.select(alpha);
#endif
        require(p.press(kBackspace, kCommand) == discard, "cleared again");

        // A window closed with text held and a draft typed.
        p.type("held over");
        p.press(kEnter);
        p.type("half typed");
        desk.pump();
        require(desk.window().flush_composer_checkpoint_for_test().ok(), "written");
    }
    {
        // A cold window has both. It sends the held text and is replaced before the server answers.
        Person p(server, config, tape, v1);
        p.desk.select(p.desk.tab("alpha"));
        const auto& draft = p.desk.shell().draft_for_session(sid);
        require(draft.held_text == "held over" && draft.text == "half typed", "a reopened window has the prompt as it was");
        require(p.press(kEnter, kForce) == nudge, "sent with the draft");
        p.type("typed since");
        p.press(kEnter);
        require(p.desk.window().save_handover(handover).ok(), "hand the window over");
    }
    {
        Person p(server, config, tape, v1, &handover);
        auto& desk = p.desk;
        require(desk.pump_until([&] { return said.size() == 9 && desk.window().sending_bubbles(sid).empty(); }),
                "the next window sees it through");
        require(said.back() == "held over\n\nhalf typed" && desk.shell().draft_for_session(sid).held_text == "typed since",
                "once, and what was held since is still held");

        // A rule changed in its script while nexus runs: Enter holds with another sound, and Command-J is Enter.
        edit(game / "scripts/views/window_sounds.star", R"("prompt_held": "hold")", R"("prompt_held": "nudge")");
        edit(game / "scripts/views/window_config.star", R"("submit": "Enter")", R"("submit": "Command+J")");
        bool changed = false;
        require(desk.window().reload_starlark_if_changed(&changed).ok && changed, "the edited scripts are taken");
        p.type("live");
        require(p.press('j', kCommand) == nudge, "the edited key and sound, on the next press");
        require(desk.shell().draft_for_session(sid).held_text == "typed since\n\nlive", "held");
    }
    require(interrupts == 0 && host.spawned_specs().size() == 1, "no driver was stopped or started again");
}

}  // namespace

int main(int argc, char** argv) {
    try {
        require(argc == 2, "expected the Nexus source root");
        run(argv[1]);
        std::cout << "desktop composer: the locked table, reopen, handover and live edits passed\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
