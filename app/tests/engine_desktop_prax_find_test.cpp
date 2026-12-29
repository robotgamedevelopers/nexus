// Moving in the conversation in the window child (scripts/views/window_find.star, app/window_prax/elements/
// transcript_motion.*), through the real desktop engine: the page keys, a view scrolled up that stands still while a reply
// streams, the find bar from Command-F to Escape, and a word, a colour and a layout edited while the engine runs. The
// frame clock is held; no sleep, no socket.
#include "desktop_test_harness.h"

#include "app/engine/ui_layer_store.h"
#include "core/interface/interface.h"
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

namespace ci = nexus::core::interface;

constexpr std::uint32_t kW = 1000, kH = 780;

void test_moving(const char* repo_root) {
    namespace fs = std::filesystem;
    Scratch state("nexus-prax-moving");
    Scratch game("nexus-prax-moving-game");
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

    const auto send = [&](ci::Input in) {
        desktop.window().route_input(in);
        draw(3);
    };
    const auto key = [&](std::uint32_t sym, std::uint32_t modifiers = 0) {
        ci::Input in;
        in.kind = ci::InputKind::key_down;
        in.key_sym = sym;
        in.modifiers = modifiers;
        send(in);
    };
    // A letter as a platform sends it: the key, then its text.
    const auto type = [&](const std::string& text) {
        for (const char c : text) {
            key(static_cast<std::uint32_t>(c));
            ci::Input in;
            in.kind = ci::InputKind::text;
            in.text = std::string(1, c);
            send(in);
        }
    };
    const auto wheel = [&](float dy) {
        ci::Input in;
        in.kind = ci::InputKind::scroll;
        in.x = 500;
        in.y = 300;
        in.dy = dy;
        send(in);
    };
    // The conversation's part of the frame: under the header, over the prompt and the lights.
    const auto page = [&] {
        return std::vector<std::uint8_t>(rgba.begin() + 60 * kW * 4, rgba.begin() + 400 * kW * 4);
    };
#if defined(__APPLE__)
    constexpr std::uint32_t kCommand = ci::mod::super;
    constexpr std::uint32_t kPageUp = 0xF72C, kPageDown = 0xF72D;
#else
    constexpr std::uint32_t kCommand = ci::mod::alt;
    constexpr std::uint32_t kPageUp = 0xFF55, kPageDown = 0xFF56;
#endif

    desktop.type_and_submit(alpha, "hello there");
    std::string reply;
    for (int i = 0; i < 80; ++i) reply += (i == 5 ? "the first needle" : i == 60 ? "another Needle" : "a line") + std::string("\\n\\n");
    test::enqueue_completion(host, "alpha", reply, reply);
    desktop.pump();
    draw();
    require(near(0x15, 0x17, 0x1b) > 100000, "the conversation is drawn");
    const auto at_end = page();

    // Its keys: a page up, and back down to the newest.
    key(kPageUp);
    require(page() != at_end, "Page Up scrolls it");
    key(kPageDown);
    require(page() == at_end, "Page Down comes back to the end");

    // Nothing takes the person's scroll: up the page, it stands still while a reply streams under it.
    wheel(900);
    draw(40);
    const auto up = page();
    require(up != at_end, "the wheel scrolls it up");
    desktop.type_and_submit(alpha, "go on");
    wheel(900);
    draw(40);
    const auto held = page();
    for (int i = 0; i < 40; ++i) {
        host.enqueue_stdout("alpha", make_text_delta("more" + std::to_string(i) + "\\n\\n"));
        desktop.pump(1);
        draw(1);
        require(page() == held, "scrolled up, nothing moves while a reply arrives");
    }
    test::enqueue_completion(host, "alpha", "Done.", "Done.");
    desktop.pump();
    draw();
    require(page() == held, "nor when it ends");

    // A send key with something typed or held takes it to its end, and with nothing leaves it where it is.
    const auto at_its_end = [&] {
        draw(4);
        const auto now = page();
        key(kPageDown);
        return page() == now;
    };
    const auto scrolled_up = [&] {
        wheel(900);
        draw(40);
        require(!at_its_end(), "the wheel scrolls it up again");
        wheel(900);
        draw(40);
    };
    key(13);
    require(page() == held, "an empty Enter scrolls nothing");
    type("hold me");
    key(13);
    require(page() != held && at_its_end(), "Enter on a draft goes to the end");
    scrolled_up();
    key(13);
    require(at_its_end(), "and so does the Enter that sends what is held");
    test::enqueue_completion(host, "alpha", "Held.", "Held.");
    desktop.pump();
    scrolled_up();
    type("at once");
    key(13, kCommand);
    require(at_its_end(), "and Command-Enter");
    test::enqueue_completion(host, "alpha", "Sent.", "Sent.");
    desktop.pump();
    draw(8);

    // The find bar: opened, typed into, and its matches lit, the newest first.
    key('f', kCommand);
    require(desktop.shell().transcript_control().find_open, "Command-F opens the find bar");
    type("needle");
    require(desktop.shell().transcript_control().query == "needle", "what is typed is what it finds");
    const auto draft = desktop.shell().composer_drafts().find(desktop.shell().transcript_control().session());
    require(draft == desktop.shell().composer_drafts().end() || draft->second.text.empty(), "and none of it is the prompt's");
    draw(8);
    require(desktop.shell().transcript_control().total == 2 && desktop.shell().transcript_control().current == 2,
            "both are counted, the newest shown");
    require(near(0xc7, 0x7a, 0x1a) > 100, "and lit in its colour");
    const auto second = page();
    key(0xFF0D);
    require(desktop.shell().transcript_control().current == 1 && page() != second && near(0xc7, 0x7a, 0x1a) > 100,
            "Enter goes round to the oldest, and brings it into view");

    // Its keys are its own: Backspace takes a letter and no image that waits in the prompt, and Up recalls nothing there.
    {
        auto& waiting = desktop.shell().draft_for_session(desktop.shell().transcript_control().session());
        waiting.quoted_images.push_back(window::QuotedImageRef{"red.png", "", "", {1, 2, 3}, {}});
        type("s");
        key(8);
        require(desktop.shell().transcript_control().query == "needle" && waiting.quoted_images.size() == 1,
                "Backspace in the find bar is the find bar's");
        // Nor does a file pasted there go to the prompt; one dropped on the window does (v1.0.80 src/view.cpp:9942).
        ci::Input file;
        file.kind = ci::InputKind::paste;
        file.files = {state.path.string()};
        send(file);
        require(waiting.quoted_images.size() == 1, "a paste of a file is not the prompt's while the find bar has the keyboard");
        file.kind = ci::InputKind::drop;
        send(file);
        require(waiting.quoted_images.size() == 2 && waiting.quoted_images[1].path == state.path.filename().string(),
                "a drop is");
#if defined(__linux__)
        key(0xFF52);
        require(waiting.text.empty(), "and so is Up");
#endif
        waiting.quoted_images.clear();
        waiting.text = "not yet";
        waiting.caret = waiting.selection_anchor = waiting.text.size();
        key(13, kCommand);
        key(13, kCommand | ci::mod::shift);
        require(waiting.text == "not yet" && desktop.window_sync()->pending_command_count() == 0,
                "nor does a send key send what is in the prompt");
        waiting = window::DraftState{};
        draw(8);
    }

    // The owner's goal: a colour and a word in the settings layer, a layout in the script, each on the next frame.
    const auto layer = [&](const std::string& settings) {
        std::string error;
        require(engine::ui_layer_store::save(server.store(), "{\"version\":1,\"settings\":" + settings + "}", "[]", error), error.c_str());
        draw();
    };
    const auto one_way = rgba;
    layer(R"({"ui_text":{"find_count":"match {current}, of {total} in all"}})");
    require(rgba != one_way, "a word is changed while the window runs");
    layer(R"({"ui_colors":{"find_current":"#aa22cc"}})");
    require(near(0xaa, 0x22, 0xcc) > 100 && near(0xc7, 0x7a, 0x1a) == 0, "and a colour");
    layer("{}");
    const auto file = game.path / "scripts" / "views" / "window_find.star";
    std::string source;
    {
        std::ifstream in(file, std::ios::binary);
        source.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    }
    const auto plain = rgba;
    const std::string from = "BAR_PADDING = 6";
    const auto at = source.find(from);
    require(at != std::string::npos, "window_find.star has the bar's padding");
    std::string edited = source;
    edited.replace(at, from.size(), "BAR_PADDING = 40");
    const auto was = fs::last_write_time(file);
    std::ofstream(file, std::ios::binary | std::ios::trunc) << edited;
    fs::last_write_time(file, was + std::chrono::seconds(2));   // seen on a file system with coarse times
    draw();
    require(desktop.window().starlark_last_error().empty(), desktop.window().starlark_last_error().c_str());
    require(rgba != plain, "and a layout, in the script");

    // What is pasted while the field has the keyboard is the field's.
    {
        ci::Input paste;
        paste.kind = ci::InputKind::paste;
        paste.text = "s";
        send(paste);
        require(desktop.shell().transcript_control().query == "needles" && desktop.shell().transcript_control().total == 0,
                "a paste goes to the field");
    }

    // Escape closes it, and the prompt has the keyboard again.
    key(0xFF1B);
    require(!desktop.shell().transcript_control().find_open && near(0xc7, 0x7a, 0x1a) == 0, "Escape closes it");
    type("x");
    require(desktop.shell().draft_for_session(desktop.shell().transcript_control().session()).text == "x",
            "and what is typed next is the prompt's");

    // A double-click on a paragraph quotes it at the end of the draft.
    const auto text = [&] { return desktop.shell().draft_for_session(desktop.shell().transcript_control().session()).text; };
    const auto double_click = [&](float y) {
        for (std::uint32_t clicks = 1; clicks <= 2; ++clicks) {
            ci::Input in;
            in.kind = ci::InputKind::pointer_down;
            in.x = 80;
            in.y = y;
            in.clicks = clicks;
            send(in);
            in.kind = ci::InputKind::pointer_up;
            in.clicks = 0;
            send(in);
        }
    };
    for (float y = 100; y < 380 && text() == "x"; y += 10) double_click(y);
    require(text().rfind("x\n\n> ", 0) == 0, text().c_str());
}

}  // namespace

int main(int argc, char** argv) {
    try {
        require(argc == 2, "expected the Nexus source root");
        test_moving(argv[1]);
        std::cout << "desktop Prax moving in the transcript passed\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
