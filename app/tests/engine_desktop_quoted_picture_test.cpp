// v1.0.80 src/view.cpp:1831 and :3682. A loaded reply image has a stamp before
// Enter and a picture instead of its attachment line on the sender's side.
#include "desktop_test_harness.h"

#include <iostream>

namespace {
using namespace nexus::app;
using test::Desktop;
using test::require;

constexpr auto caption = "What color is it?";

// An opaque, solid red 8x8 PNG. Count the interior colour in the desktop
// fixture's normal frame, relative to the same prompt without a picture.
std::size_t red_pixels(Desktop& desktop, std::uint64_t frame) {
    std::vector<std::uint8_t> pixels;
    require(desktop.window().render_surface_rgba("scripts/sprint/dashboard.star", "build_sprint_dashboard",
                                                  "", frame, 640, 360, pixels, 1.0f, nullptr, true).ok(),
            "render the selected desktop tab");
    require(pixels.size() == 640 * 360 * 4, "complete RGBA frame");
    std::size_t count = 0;
    for (std::size_t i = 0; i < pixels.size(); i += 4) {
        if (pixels[i] == 255 && pixels[i + 1] == 0 && pixels[i + 2] == 0 && pixels[i + 3] == 255) ++count;
    }
    return count;
}

void check(Desktop& desktop, engine::UnifiedServerEngine& server, bool send, const bool& delivered) {
    const auto tab = desktop.tab("alpha");
    desktop.select(tab);
    const auto sid = tab.session_id;
    auto& draft = desktop.shell().draft_for_session(sid);
    draft.text = caption;
    draft.caret = draft.text.size();
    const auto before = red_pixels(desktop, 100);
    auto blocks = window::parse_transcript_markdown(5, "![Kite](/out/kite.png)", false, false, sid);
    require(blocks.size() == 1 && blocks.front().kind == window::TranscriptBlockKind::ImagePoster, "reply poster");
    auto& image = blocks.front();
    image.image_original_bytes = {
        137, 80, 78, 71, 13, 10, 26, 10, 0, 0, 0, 13, 73, 72, 68, 82, 0, 0, 0, 8, 0, 0, 0, 8, 8, 2, 0, 0, 0,
        75, 109, 41, 220, 0, 0, 0, 18, 73, 68, 65, 84, 120, 156, 99, 248, 207, 192, 128, 21, 97, 23, 29, 180,
        18, 0, 40, 255, 63, 193, 110, 236, 223, 97, 0, 0, 0, 0, 73, 69, 78, 68, 174, 66, 96, 130};
    image.image_header = window::inspect_image_header(image.image_original_bytes);
    require(image.image_header.width_px == 8 && image.image_header.height_px == 8, "loaded red PNG");
    require(window::quote_image_into_draft(draft, image).is_ok(), "quote loaded kite.png");
    require(draft.text == caption && draft.quoted_images.size() == 1, "draft keeps picture and question");
    if (!send) {
        desktop.pump();
        require(red_pixels(desktop, 101) > before, "draft should show the red kite.png thumbnail before Enter");
        return;
    }

    nexus::core::interface::Input enter;
    enter.kind = nexus::core::interface::InputKind::key_down;
    enter.key_sym = 13;
    desktop.window().route_input(enter);
    require(desktop.pump_until([&] { return server.running_async_job_count() == 1; }), "placement queued");
    require(server.async_jobs().run_next_manual_work(), "place attachment");
    require(server.drain_async_completions() == 1, "placement completed");
    require(desktop.pump_until([&] {
        const auto* t = desktop.transcript(sid);
        return delivered && desktop.shell().draft_for_session(sid).text.empty() && t && !t->committed_entries().empty();
    }), "driver received incoming path and caption, draft cleared and entry committed");
    desktop.pump();
    const auto* t = desktop.transcript(sid);
    const auto view = t->viewport({}, 640, 360);
    bool question = false;
    bool path = false;
    for (std::size_t i = 0; i < view.line_count; ++i) {
        const auto line = t->viewport_line(i);
        question |= line == caption;
        path |= line.find("kite.png") != std::string_view::npos;
    }
    require(question, "sender sees question");
    const bool shown = red_pixels(desktop, 102) > before;
    if (path) std::cerr << "sender sees attachment path line\n";
    if (!shown) std::cerr << "sender sees no red picture\n";
    require(!path && shown, "sender should see kite.png as a picture and only the question as text");
}

void run(const char* root, bool send) {
    test::Scratch state("quoted-picture");
    test::write_roster_fixtures(state.path,
        R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true}]})");
    std::filesystem::create_directories(state.path / "work" / "alpha");
    bool delivered = false;
    test::PerSessionMockHost host([&](const std::string&, std::string_view line) -> std::vector<std::string> {
        delivered |= line.find("incoming/") != std::string_view::npos &&
                     line.find("/kite.png\\nWhat color is it?") != std::string_view::npos;
        return {};
    });
    bus::ManualClock clock;
    engine::EngineConfig config;
    config.state_dir = state.path.string();
    config.game_dir = root;
    config.repo_root = root;
    config.day1_bridge_nova_clis = false;
    config.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2c4a2";
    config.clock_override = &clock;
    config.driver_process_host_override = &host;
    config.local_roster_window = true;
    config.async_jobs_manual_executor = true;
    engine::UnifiedServerEngine server(config);
    require(server.open().ok(), "open fixture server");
    Desktop desktop(server, config);
    try {
        check(desktop, server, send, delivered);
    } catch (...) {
        while (server.async_jobs().run_next_manual_work()) {}
        (void)server.drain_async_completions();
        throw;
    }
}
}  // namespace

int main(int argc, char** argv) {
    if (argc != 3) return 2;
    try {
        run(argv[1], std::string_view(argv[2]) == "caption");
    } catch (const std::exception& e) {
        std::cerr << argv[2] << ": " << e.what() << '\n';
        return 1;
    }
    return 0;
}
