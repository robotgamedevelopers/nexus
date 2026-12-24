// The conversation in the window child, drawn by the Prax window (scripts/views/window_transcript.star,
// app/window_prax/elements/transcript.*), through the real desktop engine: a prompt typed and a reply streamed from a mock
// harness are drawn; a hundred chunks of the reply call no Starlark; a word, a colour and a layout edited while the engine
// runs, in a script and in the settings layer, are drawn on the next frame; and nothing of it is drawn once the window
// locks. The frame clock is held; no sleep, no socket.
#include "desktop_test_harness.h"

#include "app/engine/ui_layer_store.h"
#include "app/engine/window_facts_reader.h"
#include "app/engine/window_state.h"
#include "app/sync/session_info.h"
#include "app/window_prax/prax_painter.h"

#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

using namespace nexus::app;
using namespace nexus::app::test;

constexpr std::uint32_t kW = 1000, kH = 780;

void test_conversation(const char* repo_root) {
    namespace fs = std::filesystem;
    Scratch state("nexus-prax-conversation");
    Scratch game("nexus-prax-conversation-game");
    fs::copy(fs::path(repo_root) / "scripts", game.path / "scripts", fs::copy_options::recursive);
    write_roster_fixtures(state.path,
        R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true}]})");
    PerSessionMockHost host([](const std::string&, std::string_view) { return std::vector<std::string>{}; });
    bus::ManualClock clock;
    engine::EngineConfig config;
    config.state_dir = state.path.string();
    config.game_dir = game.path.string();
    config.day1_bridge_nova_clis = false;
    config.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b845";
    config.clock_override = &clock;
    config.driver_process_host_override = &host;
    config.local_roster_window = true;
    config.frame_time_override = [](std::uint64_t) {
        return engine::AnimationClock::Clock::time_point{} + std::chrono::seconds(20);
    };
    config.window_painter = window_prax::make_prax_painter();
    engine::UnifiedServerEngine server(config);
    require(server.open().ok(), "a fresh server");
    Desktop desktop(server, config);
    const auto alpha = desktop.tab("alpha");
    desktop.select(alpha);

    std::vector<std::uint8_t> rgba;
    const auto draw = [&](int rounds = 4) {
        for (int round = 0; round < rounds; ++round) {
            server.pump_sync();
            require(desktop.window()
                        .render_surface_rgba("scripts/sprint/dashboard.star", "build_sprint_dashboard", "", 1000, kW, kH,
                                             rgba, 1.0f, nullptr, true)
                        .ok(),
                    "render a frame");
        }
    };
    const auto near = [&](int r, int g, int b) {
        std::size_t n = 0;
        for (std::size_t i = 0; i + 3 < rgba.size(); i += 4) {
            n += std::abs(rgba[i] - r) <= 3 && std::abs(rgba[i + 1] - g) <= 3 && std::abs(rgba[i + 2] - b) <= 3 ? 1 : 0;
        }
        return n;
    };

    desktop.type_and_submit(alpha, "hello there");
    host.enqueue_stdout("alpha", make_text_delta("Hi. "));
    desktop.pump(2);
    draw();
    const std::size_t bubble = near(0x25, 0x25, 0x25);
    require(near(0x15, 0x17, 0x1b) > 100000, "the conversation's panel is drawn");
    require(bubble > 8000, "with the person's message in it");

    // The reply grows: each chunk is drawn, and none of them calls the game.
    const auto* window_host = desktop.window().window_host();
    require(window_host != nullptr, "the window has its host");
    const auto calls = window_host->frame_calls();
    const auto state_now = [&] {
        return engine::window_state_json(engine::WindowStateInput{desktop.shell(), desktop.window_sync(), kW, kH});
    };
    const auto said_state = [&] {   // the state's prompt section, as the window's own frame has it
        engine::WindowStateInput in{desktop.shell(), desktop.window_sync(), kW, kH};
        in.sending = desktop.window().shown_sending();
        return engine::window_sections::prompt(in);
    };
    const std::string state_before = state_now();
    engine::WindowFactsReader facts;
    const auto sealed = [&] {
        facts.set_source(desktop.window_sync(), desktop.shell());
        const auto held = facts.transcript(alpha.session_id);
        return held ? held->sealed_revision : 0;
    };
    const auto whole = sealed();
    auto last = rgba;
    int drawn = 0;
    for (int i = 0; i < 100; ++i) {
        host.enqueue_stdout("alpha", make_text_delta("word" + std::to_string(i) + " "));
        draw(2);   // at the one size: the harness's own pump draws a smaller window
        drawn += rgba != last ? 1 : 0;
        last = rgba;
    }
    require(drawn > 90, "a reply is drawn as it grows");
    require(whole != 0 && sealed() == whole, "a reply that grew changed none of the entries before it");
    if (window_host->frame_calls() != calls) {
        throw std::runtime_error("a chunk of a reply calls no Starlark; " +
                                 std::to_string(window_host->frame_calls() - calls) + " calls, from " + state_before +
                                 " to " + state_now());
    }

    host.enqueue_stdout("alpha", R"({"type":"system","subtype":"status","status":"compacting"})");
    desktop.pump();
    draw();
    require(state_now().find("\"compacting\":true") != std::string::npos && near(0x14, 0x79, 0xb0) > 2000,
            ("a compaction under way is said while it runs: " + state_now()).c_str());
    host.enqueue_stdout("alpha", R"({"type":"system","subtype":"status","status":null,"compact_result":"success"})");
    test::enqueue_completion(host, "alpha", "Done.", "Done.");
    desktop.pump();
    draw();
    const std::size_t blue = near(0x14, 0x79, 0xb0);
    require(blue > 2000, "a compaction is a light blue bubble");
    require(state_now().find("\"compacting\"") == std::string::npos, "and is over once it ended");

    require(sealed() != whole, "an entry that came did");

    // The owner's goal: a word and a layout in the settings layer, then a colour in the script, each on the next frame.
    const auto layer = [&](const std::string& settings) {
        std::string error;
        require(engine::ui_layer_store::save(server.store(), "{\"settings\":" + settings + "}", "[]", error), error.c_str());
        draw();
    };
    layer(R"({"transcript_style":{"compaction":{"done":"Compacted, and a good deal more is said"}}})");
    require(near(0x14, 0x79, 0xb0) > blue * 2, "a word is changed while the window runs");
    layer(R"({"transcript_style":{"caption_padding_y":40}})");
    require(near(0x14, 0x79, 0xb0) > blue * 3 / 2, "and a layout");
    layer("{}");
    // Another message, since the reply has taken the first one out of sight.
    desktop.type_and_submit(alpha, "and once more");
    desktop.pump(2);
    draw();
    // The AI is at work on it: its light stands in the page, in the ink the settings give.
    const auto magenta = [&] {
        std::size_t n = 0;
        for (std::size_t i = 0; i + 3 < rgba.size(); i += 4) n += rgba[i] > 200 && rgba[i + 2] > 200 && rgba[i + 1] < 200 ? 1 : 0;
        return n;
    };
    const std::size_t none = magenta();
    layer(R"({"transcript_style":{"scanner_ink":"#ff00ff","idle_animations":false}})");
    require(magenta() > none + 100, ("the working light is in the page: " + std::to_string(none) + " then " +
                                     std::to_string(magenta())).c_str());
    layer("{}");
    // Its goal stands over the conversation while the server's record of it does, and goes with it.
    const auto goal = [&](const std::string& text) {
        auto tx = server.store().begin();
        const auto key = std::to_string(alpha.session_id);
        const bool written =
            text.empty() ? tx->erase(sync::kKindSessionGoal, key).is_ok()
                         : tx->put(sync::kKindSessionGoal, key, sync::encode_session_goal_record({alpha.session_id, text})).is_ok();
        require(written && tx->commit().is_ok(), "write the goal's record");
        desktop.pump(2);
        draw();
    };
    layer(R"({"transcript_style":{"goal_fill":"#0a5a0a"}})");
    require(near(0x0a, 0x5a, 0x0a) == 0, "no goal, nothing over the conversation");
    goal("Keep the build green");
    require(near(0x0a, 0x5a, 0x0a) > 2000, ("a goal is over the conversation: " + state_now()).c_str());
    goal("");
    require(near(0x0a, 0x5a, 0x0a) == 0, "and gone with its record");

    // What the person says while the AI works is in the conversation from the press: held, on its way, waiting on the
    // server, and then an entry, and in no frame between is it gone.
    layer(R"({"transcript_style":{"fill":"#0a0a5a"}})");
    const auto bubbles = [&] { return near(0x0a, 0x0a, 0x5a); };
    require(bubbles() < 35000, ("the messages there are small: " + std::to_string(bubbles())).c_str());
    const auto frame = [&] {   // the window's next frame, and nothing heard from the server before it
        require(desktop.window()
                    .render_surface_rgba("scripts/sprint/dashboard.star", "build_sprint_dashboard", "", 1000, kW, kH, rgba,
                                         1.0f, nullptr, true)
                    .ok(),
                "render a frame");
    };
    std::size_t once = 0;   // what it takes when it shows for the first time
    const auto stands = [&](const std::string& when) {
        if (once == 0) once = bubbles();
        if (bubbles() > 40000 && 2 * bubbles() < 3 * once) return;   // there, and not twice
        throw std::runtime_error("the message shows once " + when + ": " + std::to_string(bubbles()) + " px, from " + said_state());
    };
    std::string long_words = "Look at this";
    for (int i = 0; i < 12; ++i) long_words += " and then at the next one";
    nexus::core::interface::Input words, enter;
    words.kind = nexus::core::interface::InputKind::text;
    words.text = long_words;
    enter.kind = nexus::core::interface::InputKind::key_down;
    enter.key_sym = 13;
    desktop.window().route_input(words);
    desktop.window().route_input(enter);
    frame();
    require(said_state().find("\"held\":\"Look at this") != std::string::npos, ("Enter holds it: " + said_state()).c_str());
    stands("held, on the frame after Enter");
    desktop.window().route_input(enter);
    frame();
    require(said_state().find("\"sending\":[\"Look at this") != std::string::npos, ("Enter sends it: " + said_state()).c_str());
    stands("on its way, on the frame after Enter");
    const auto is_entry = [&] {
        const auto* seen = desktop.transcript(alpha.session_id);
        if (seen == nullptr) return false;
        for (const auto& e : seen->committed_entries())
            if (e.text == long_words) return true;
        return false;
    };
    // It waits on the server while the AI works, and is taken when that turn ends.
    const auto waits = [&] { return said_state().find("\"queued\":[\"Look at this") != std::string::npos; };
    for (int round = 0; round < 48 && !waits(); ++round) {
        require(desktop.window().flush_composer_checkpoint_for_test().ok(), "composer checkpoint written");
        desktop.pump(1);
        frame();
        stands("on its way, in round " + std::to_string(round));
    }
    require(waits(), ("the server has it waiting: " + said_state()).c_str());
    test::enqueue_completion(host, "alpha", "Done.", "Done.");
    for (int round = 0; round < 48 && !(is_entry() && said_state().find("[\"Look at this") == std::string::npos); ++round) {
        require(desktop.window().flush_composer_checkpoint_for_test().ok(), "composer checkpoint written");
        desktop.pump(1);
        frame();
        stands("taken, in round " + std::to_string(round));
    }
    require(is_entry() && said_state().find("Look at this") == std::string::npos,
            ("it is an entry, and nothing else says it: " + said_state()).c_str());
    layer("{}");
    const auto file = game.path / "scripts" / "views" / "window_transcript.star";
    std::string source;
    {
        std::ifstream in(file, std::ios::binary);
        source.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    }
    int step = 0;
    const auto save = [&](const std::string& text) {
        const auto was = fs::last_write_time(file);
        std::ofstream(file, std::ios::binary | std::ios::trunc) << text;
        fs::last_write_time(file, was + std::chrono::seconds(2 * ++step));   // seen on a file system with coarse times
        draw();
    };
    const std::string from = "    message = {\n        \"raised\": True,\n        \"fill\": style[\"fill\"],\n";
    const auto at = source.find(from);
    require(at != std::string::npos, "window_transcript.star has a message's fill");
    std::string edited = source;
    edited.replace(at, from.size(), "    message = {\n        \"raised\": True,\n        \"fill\": \"#aa2200\",\n");
    save(edited);
    require(desktop.window().starlark_last_error().empty(), desktop.window().starlark_last_error().c_str());
    require(near(0xaa, 0x22, 0x00) > 8000, "a colour edited in Starlark is drawn on the next frame");
    save(edited + "\ndef broken(:\n");
    require(!desktop.window().starlark_last_error().empty() && near(0xaa, 0x22, 0x00) > 8000,
            "a broken edit leaves the last good window");
    save(source);
    require(near(0xaa, 0x22, 0x00) == 0, "and v1's come back with it gone");

    // A driver that stops is said, and still when the credits are out beside it.
    require(state_now().find("\"problem\"") == std::string::npos, "nothing is wrong yet");
    host.inject_exit("alpha", 7);
    require(desktop.pump_until([&] { return state_now().find("\"problem\":\"Driver stopped (exit 7)\"") != std::string::npos; }),
            ("a driver that stopped is said under the conversation: " + state_now()).c_str());
    desktop.shell().set_session_credits_out(alpha.session_id, window::OutOfCreditsStatus{true, 0, "fixture"});
    require(state_now().find("\"problem\":\"Driver stopped") != std::string::npos, "beside the credits being out");
    desktop.shell().set_session_credits_out(alpha.session_id, window::OutOfCreditsStatus{});
    draw();

    require(near(0x25, 0x25, 0x25) > 8000 && near(0x15, 0x17, 0x1b) > 100000, "the conversation is in sight");
    desktop.shell().sent_pictures().keep(alpha.session_id, "incoming/a.png", std::make_shared<const std::string>("bytes"), 4, 3);
    desktop.shell().sent_pictures().label(alpha.session_id, "incoming/a.png", "[a.png]");
    const std::string sent_line = "incoming/a.png";
    facts.set_source(desktop.window_sync(), desktop.shell());
    require(facts.sent_picture(alpha.session_id, sent_line) != nullptr && facts.sent_message(alpha.session_id, sent_line) == "[a.png]",
            "a sent picture and its name are there to draw");
    desktop.shell().client_lock() = window::ClientLock(60.0, true);
    desktop.shell().set_authenticator(window::make_platform_authenticator(
        window::PlatformAuthKind::LinuxPamPolkit, [](std::uint64_t attempt, window::LockAuthenticator::Callback cb) {
            cb(attempt, window::LockAnswer::Cancelled, "cancelled");
        }));
    draw();
    require(near(0x25, 0x25, 0x25) < 100 && near(0x15, 0x17, 0x1b) < 100 && near(0x14, 0x79, 0xb0) < 100,
            "locked, nothing of the conversation is drawn: no message, no panel");
    const auto before = sealed();
    require(before == 0, "nor read");
    require(facts.sent_picture(alpha.session_id, sent_line) == nullptr && facts.sent_message(alpha.session_id, sent_line) == sent_line,
            "nor a picture it was sent with, nor its name");
    desktop.shell().client_lock() = window::ClientLock(600.0, false);
    require(sealed() > whole + 1, "what is read after the lock never has a revision from before it");
}

}  // namespace

int main(int argc, char** argv) {
    try {
        require(argc == 2, "expected the Nexus source root");
        test_conversation(argv[1]);
        std::cout << "desktop Prax conversation passed\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
