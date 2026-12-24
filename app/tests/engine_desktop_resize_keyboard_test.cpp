// Standalone behavioral acceptance test: Mock Desktop Responsive Resize
// + UTF-8 Composer Editing (Backspace / Cursor Navigation) + Submit & Reopen Fixture.
// Verifies end-to-end (mock-only via EngineConfig::driver_process_host_override):
//   1. Boot desktop server + window shell with 2 roster AIs (alpha, beta) via desktop_test_harness.h.
//   2. Render across multiple viewport sizes (320x240, 2560x1080, 1280x720, plus HiDPI 2x)
//      verifying render_surface_rgba + render_active_frame succeed with !arena_overflow & cmd_count > 0.
//   3. Exercise real UTF-8 composer editing on alpha: type "hello café 🚀", Backspace deletes "🚀"
//      cleanly without mid-codepoint corruption, Left/Right cursor navigation steps across multi-byte
//      UTF-8 cleanly, type "world", verify tab switch preserves draft, press Enter -> exact edited
//      prompt "hello café world" reaches alpha's mock driver, streams with is_visible_stream_prefix,
//      handles mid-stream resize, settles cleanly, and survives full server + desktop reopen with
//      zero replay (sends == 1, spawned_specs().size() == 1).
#include "desktop_test_harness.h"

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {

using namespace nexus::app;
namespace ci = nexus::core::interface;
namespace test = nexus::app::test;

int g_checks = 0;

void check(bool ok, const char* message) {
    ++g_checks;
    test::require(ok, message);
}

std::uint32_t left_key_sym() noexcept {
#if defined(_WIN32)
    return 0x25u;
#elif defined(__APPLE__)
    return 0xf702u;
#else
    return 0xff51u;
#endif
}

std::uint32_t right_key_sym() noexcept {
#if defined(_WIN32)
    return 0x27u;
#elif defined(__APPLE__)
    return 0xf703u;
#else
    return 0xff53u;
#endif
}

void send_text(test::Desktop& desktop, std::string_view text) {
    ci::Input in;
    in.kind = ci::InputKind::text;
    in.text = std::string(text);
    desktop.window().route_input(in);
}

void send_key(test::Desktop& desktop, std::uint32_t key_sym) {
    ci::Input in;
    in.kind = ci::InputKind::key_down;
    in.key_sym = key_sym;
    desktop.window().route_input(in);
}

void verify_viewport_render(test::Desktop& desktop,
                            std::uint64_t& frame_counter,
                            int width_px,
                            int height_px,
                            float scale = 1.0f) {
    std::vector<std::uint8_t> rgba;
    const auto status = desktop.window().render_surface_rgba(
        "scripts/sprint/dashboard.star", "build_sprint_dashboard", "",
        ++frame_counter, width_px, height_px, rgba, scale, nullptr, true);
    check(status.ok(), "render_surface_rgba succeeded at viewport size");
    const std::size_t expected_rgba =
        static_cast<std::size_t>(width_px) * static_cast<std::size_t>(height_px) * 4u;
    check(rgba.size() == expected_rgba, "render_surface_rgba output matches W*H*4 bytes");

    const auto rendered = desktop.shell().render_active_frame(++frame_counter, desktop.window().window_sync());
    check(!rendered.arena_overflow, "render_active_frame must not overflow arena");
    check(!rendered.locked, "render_active_frame must not be locked");
    check(!rendered.content_blanked, "render_active_frame must not blank content");
    check(rendered.node_count > 0u, "render_active_frame produced layout nodes");
    check(rendered.cmd_count > 0u, "render_active_frame produced draw commands");
}

void verify_settled_alpha(const test::Desktop& desktop,
                          std::uint64_t alpha_sid,
                          std::string_view expected_prompt,
                          std::string_view expected_reply) {
    const auto* tx = desktop.transcript(alpha_sid);
    check(tx != nullptr, "alpha transcript exists");
    check(tx->streaming_text().empty(), "alpha streaming text empty after settle");
    const auto& entries = tx->committed_entries();
    check(entries.size() == 2u, "exact 2 committed entries (Person + Ai)");
    check(entries[0].kind == window::TranscriptEntryKind::Person, "entry 0 is Person");
    check(entries[0].text == expected_prompt, "entry 0 matches edited UTF-8 prompt verbatim");
    check(entries[1].kind == window::TranscriptEntryKind::Ai && entries[1].closed,
          "entry 1 is closed Ai");
    check(entries[1].text == expected_reply, "entry 1 matches settled reply verbatim");
}

void run_resize_keyboard_test(const char* repo_root) {
    test::Scratch state("nexus-resize-kb");
    test::write_roster_fixtures(
        state.path,
        R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true},{"name":"beta","accounts":["fixture"],"admin":false}]})");

    const std::string initial_utf8 = "hello caf\xC3\xA9 \xF0\x9F\x9A\x80";
    const std::string after_backspace = "hello caf\xC3\xA9 ";
    const std::string edited_prompt = "hello caf\xC3\xA9 world";
    const std::string reply_part1 = "Edited UTF-8 reply: caf\xC3\xA9 ";
    const std::string reply_part2 = "world ok.";
    const std::string full_reply = reply_part1 + reply_part2;

    unsigned sends = 0;
    std::vector<std::string> alpha_received_lines;
    std::vector<std::string> beta_received_lines;

    test::PerSessionMockHost host([&](const std::string& seat, std::string_view line) -> std::vector<std::string> {
        if (line.find("\"type\":\"user\"") == std::string_view::npos &&
            line.find(edited_prompt) == std::string_view::npos) {
            return {};
        }
        if (seat == "alpha") alpha_received_lines.emplace_back(line);
        else if (seat == "beta") beta_received_lines.emplace_back(line);
        const unsigned idx = sends++;
        return {
            R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"m-)" +
            std::to_string(idx) + R"("}}})",
        };
    });

    bus::ManualClock clock;
    engine::EngineConfig config;
    config.state_dir = state.path.string();
    config.game_dir = repo_root;
    config.repo_root = repo_root;
    config.day1_bridge_nova_clis = false;
    config.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7f1";
    config.clock_override = &clock;
    config.driver_process_host_override = &host;
    config.local_roster_window = true;

    std::uint64_t alpha_sid = 0;
    std::uint64_t beta_sid = 0;
    std::uint64_t frame_counter = 1000u;

    // --- Phase 1: Boot, responsive resize sweep, UTF-8 composer editing, submit & stream ---
    {
        engine::UnifiedServerEngine server(config);
        check(server.open().ok(), "open UnifiedServerEngine");

        test::Desktop desktop(server, config);
        const auto alpha = desktop.tab("alpha");
        const auto beta = desktop.tab("beta");
        alpha_sid = alpha.session_id;
        beta_sid = beta.session_id;
        check(alpha_sid != 0u && beta_sid != 0u && alpha_sid != beta_sid,
              "alpha and beta have distinct non-zero session ids");

        desktop.select(alpha);

        // Sweep across compact, ultrawide, standard, and HiDPI viewports
        verify_viewport_render(desktop, frame_counter, 320, 240, 1.0f);
        verify_viewport_render(desktop, frame_counter, 2560, 1080, 1.0f);
        verify_viewport_render(desktop, frame_counter, 1280, 720, 1.0f);
        verify_viewport_render(desktop, frame_counter, 1280, 720, 2.0f);
        verify_viewport_render(desktop, frame_counter, 1280, 720, 1.0f);

        // Type UTF-8 string ending in 4-byte emoji 🚀
        send_text(desktop, initial_utf8);
        check(desktop.shell().draft_for_session(alpha_sid).text == initial_utf8,
              "typed UTF-8 text including emoji reached draft");

        // Backspace must remove the entire 4-byte codepoint 🚀 cleanly (zero mid-codepoint corruption)
        send_key(desktop, 8u);
        check(desktop.shell().draft_for_session(alpha_sid).text == after_backspace,
              "Backspace cleanly deleted 4-byte emoji without mid-codepoint corruption");
        check(desktop.shell().draft_for_session(alpha_sid).caret == after_backspace.size(),
              "caret sits at exact byte end after Backspace");

        // Navigate Left across ' ' and 2-byte 'é', then Right back to end
        send_key(desktop, left_key_sym());
        send_key(desktop, left_key_sym());
        const std::size_t caret_before_e_acute = desktop.shell().draft_for_session(alpha_sid).caret;
        check(caret_before_e_acute == std::string_view("hello caf").size(),
              "Left cursor stepped cleanly across space and 2-byte e-acute");
        send_key(desktop, right_key_sym());
        send_key(desktop, right_key_sym());
        check(desktop.shell().draft_for_session(alpha_sid).caret == after_backspace.size(),
              "Right cursor stepped cleanly back to end");

        // Append "world"
        send_text(desktop, "world");
        check(desktop.shell().draft_for_session(alpha_sid).text == edited_prompt,
              "edited draft equals 'hello café world'");

        // Switching to beta and back must preserve alpha's edited draft untouched
        desktop.select(beta);
        check(desktop.shell().draft_for_session(beta_sid).text.empty(), "beta draft remains empty");
        desktop.select(alpha);
        check(desktop.shell().draft_for_session(alpha_sid).text == edited_prompt,
              "alpha edited draft survived tab switch");

        // Enter holds the edited prompt, and Enter again sends it
        send_key(desktop, 13u);
        send_key(desktop, 13u);
        desktop.pump();
        check(desktop.shell().draft_for_session(alpha_sid).text.empty(),
              "Enter submitted and cleared alpha draft");
        check(sends == 1u, "edited prompt sent once");
        check(host.spawned_specs().size() == 1u, "only alpha driver spawned");
        check(alpha_received_lines.size() == 1u, "alpha driver received exactly 1 user prompt line");
        check(alpha_received_lines[0].find(edited_prompt) != std::string::npos,
              "alpha driver stdin received exact edited UTF-8 prompt");
        check(beta_received_lines.empty(), "beta driver received zero prompts");

        // Stream partial reply and verify visible prefix + mid-stream resize
        host.enqueue_stdout("alpha", test::make_text_delta(reply_part1));
        const bool saw_stream = desktop.pump_until([&]() {
            const auto* st = desktop.transcript(alpha_sid);
            return st && test::is_visible_stream_prefix(st->streaming_text(), reply_part1);
        });
        check(saw_stream, "open stream showed visible prefix of UTF-8 reply");

        verify_viewport_render(desktop, frame_counter, 320, 240, 1.0f);
        verify_viewport_render(desktop, frame_counter, 2560, 1080, 1.0f);
        verify_viewport_render(desktop, frame_counter, 1280, 720, 1.0f);

        // Complete turn and settle
        test::enqueue_completion(host, "alpha", reply_part2, full_reply);
        const bool settled = desktop.pump_until([&]() {
            const auto* st = desktop.transcript(alpha_sid);
            return st && st->streaming_text().empty() && st->committed_entries().size() == 2u;
        });
        check(settled, "alpha turn settled cleanly");
        verify_settled_alpha(desktop, alpha_sid, edited_prompt, full_reply);
        verify_viewport_render(desktop, frame_counter, 1280, 720, 1.0f);

        const auto* beta_tx = desktop.transcript(beta_sid);
        check(beta_tx == nullptr || beta_tx->committed_entries().empty(),
              "beta transcript has zero entries");
    }

    // --- Phase 2: Full server + desktop reopen on same state_dir ---
    {
        unsigned reopened_sends = 0;
        test::PerSessionMockHost reopened_host([&](const std::string&, std::string_view) -> std::vector<std::string> {
            ++reopened_sends;
            return {};
        });
        engine::EngineConfig reopened_cfg = config;
        reopened_cfg.driver_process_host_override = &reopened_host;

        engine::UnifiedServerEngine reopened_server(reopened_cfg);
        check(reopened_server.open().ok(), "reopen UnifiedServerEngine");

        test::Desktop reopened(reopened_server, reopened_cfg);
        const auto alpha = reopened.tab("alpha");
        check(alpha.session_id == alpha_sid, "reopened alpha preserves session_id");
        reopened.select(alpha);

        verify_settled_alpha(reopened, alpha_sid, edited_prompt, full_reply);
        verify_viewport_render(reopened, frame_counter, 320, 240, 1.0f);
        verify_viewport_render(reopened, frame_counter, 2560, 1080, 1.0f);
        verify_viewport_render(reopened, frame_counter, 1280, 720, 1.0f);

        check(reopened_sends == 0u && reopened_host.spawned_specs().empty(),
              "full reopen must not replay prompt or respawn driver");
        check(sends == 1u && host.spawned_specs().size() == 1u,
              "total sends == 1 and spawned_specs == 1 across full session + reopen");
    }
}

}  // namespace

int main(int argc, char** argv) {
    try {
        check(argc == 2, "expected the Nexus source root");
        run_resize_keyboard_test(argv[1]);
        std::cout << "app_engine_desktop_resize_keyboard_test: PASS (" << g_checks << " checks)\n";
        return 0;
    } catch (const std::exception& ex) {
        std::cerr << "app_engine_desktop_resize_keyboard_test: FAIL: " << ex.what() << "\n";
        return 1;
    }
}
