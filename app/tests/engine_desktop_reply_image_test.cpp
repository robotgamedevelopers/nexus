// Swap row t-sp-window-data, part 8: an image a reply names by its path reaches the window, read by the server
// only from the session's project, as v1.0.80 reads it (src/server/reply_image.cpp). The window asks for
// `reply-image:<session>:<path>`; the server judges the id, reads the file in an async job (never on its loop) and
// answers with the bytes or a refusal the window keeps on the image's place and words in Starlark. A window is a
// client: the ids below are crafted as a hostile one would craft them, and none reads outside its session.
#include "desktop_test_harness.h"
#include "reply_image_id.h"

#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

using namespace nexus::app;
namespace fs = std::filesystem;
using nexus::app::test::Desktop;
using nexus::app::test::PerSessionMockHost;
using nexus::app::test::Scratch;
using nexus::app::test::require;
using nexus::app::test::write_fixture;
using nexus::app::test::write_roster_fixtures;

const std::vector<std::uint8_t>& one_pixel_png() {
    static const std::vector<std::uint8_t> bytes = {
        0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n', 0, 0, 0, 13, 'I', 'H', 'D', 'R', 0, 0, 0, 1, 0, 0, 0, 1, 8, 2, 0, 0,
        0, 0x90, 'w', 'S', 0xde, 0, 0, 0, 12, 'I', 'D', 'A', 'T', 8, 0xd7, 'c', 0xf8, 0xcf, 0xc0, 0, 0, 3, 1, 1, 0,
        0x18, 0xdd, 0x8d, 0xb0, 0, 0, 0, 0, 'I', 'E', 'N', 'D', 0xae, 'B', '`', 0x82};
    return bytes;
}

void write_bytes(const fs::path& path, const std::vector<std::uint8_t>& bytes) {
    fs::create_directories(path.parent_path());
    write_fixture(path, std::string(bytes.begin(), bytes.end()));
}

void set_home(const fs::path& home) {
#if defined(_WIN32)
    require(_putenv_s("HOME", home.string().c_str()) == 0, "set HOME to the test's own home");
#else
    require(::setenv("HOME", home.string().c_str(), 1) == 0, "set HOME to the test's own home");
#endif
}

// Asks for one blob the way the window's image cache does, runs whatever job the server started, and
// returns the image's slot once it has its answer. `job` says whether the server should have needed a job
// (a read of the disk) for it: the checks that need no disk answer on the tick that reads the request.
window::ReplyImageSlot ask(Desktop& desktop, engine::UnifiedServerEngine& server, const std::string& blob_id,
                                  const std::string& path, bool job, std::uint64_t frame) {
    auto& cache = desktop.shell().image_cache();
    const std::string key = "test:" + blob_id;
    (void)cache.want(key, path, blob_id, "", frame);
    desktop.pump();
    const auto* slot = cache.find(key);
    require(slot != nullptr, "the image has a slot");
    if (job) {
        // The read is a job: nothing has been read on the loop, and the request waits for it.
        require(slot->state == window::ReplyImageState::Fetching, "the image waits on the server's read");
        require(server.server_sync()->blobs_awaited() == 1, "the server awaits one read");
        require(server.running_async_job_count() == 1, "the read runs as an async job");
        require(server.async_jobs().run_next_manual_work(), "the read job ran");
        require(server.drain_async_completions() == 1, "the read's answer was delivered on the loop");
        require(desktop.pump_until([&] { return cache.find(key)->state != window::ReplyImageState::Fetching; }),
                "the window has the read's answer");
    } else {
        require(!server.async_jobs().run_next_manual_work(), "no job was started for it");
    }
    require(server.server_sync()->blobs_awaited() == 0, "no answer is still owed");
    return *cache.find(key);
}

void require_refused(const window::ReplyImageSlot& slot, const std::string& code, const char* what) {
    if (slot.state != window::ReplyImageState::Refused || slot.refusal_reason != code || !slot.original_bytes.empty()) {
        std::cerr << what << ": state " << static_cast<int>(slot.state) << ", reason '" << slot.refusal_reason
                  << "', wanted '" << code << "'\n";
        throw std::runtime_error(what);
    }
}

void checks(Desktop& desktop, engine::UnifiedServerEngine& server, const fs::path& state_path, const fs::path& home) {
    const std::uint64_t alpha = desktop.tab("alpha").session_id;
    const std::uint64_t bravo = desktop.tab("bravo").session_id;
    require(alpha != 0 && bravo != 0 && alpha != bravo, "alpha and bravo have their own sessions");

    const fs::path alpha_work = state_path / "work" / "alpha";
    const fs::path bravo_work = state_path / "work" / "bravo";
    const fs::path plot = alpha_work / "out" / "plot.png";
    write_bytes(plot, one_pixel_png());
    write_bytes(bravo_work / "secret.png", one_pixel_png());
    write_fixture(alpha_work / "notes.png", "these are notes, named as a png\n");
    write_bytes(home / ".ssh" / "key.png", one_pixel_png());
    std::uint64_t frame = 1;
    const auto id = [](std::uint64_t sid, const fs::path& p) { return sync::reply_image_blob_id(sid, p.string()); };

#if !defined(_WIN32)
    // 1. The image alpha's reply names, in alpha's project: shown, byte for byte, after a read off the loop.
    {
        const auto slot = ask(desktop, server, id(alpha, plot), plot.string(), true, frame++);
        require(slot.state == window::ReplyImageState::Shown, "alpha's image is shown");
        require(slot.original_bytes == one_pixel_png(), "the bytes shown are the file's");
        require(slot.header.width_px == 1 && slot.header.height_px == 1, "its size is the PNG's");
        // Neither end of the link keeps it. Written again, and let go by the window, it is read again when it is drawn
        // again and shows what the file is now.
        require(!server.server_sync()->holds_blob(id(alpha, plot)), "the server holds no reply image");
        require(!desktop.window_sync()->get_blob(id(alpha, plot)), "nor does the window's sync");
        auto rewritten = one_pixel_png();
        rewritten[19] = 7;   // the width its header gives
        write_bytes(plot, rewritten);
        desktop.shell().image_cache() = window::ReplyImageCache{};
        const auto again = ask(desktop, server, id(alpha, plot), plot.string(), true, frame++);
        require(again.state == window::ReplyImageState::Shown && again.original_bytes == rewritten &&
                    again.header.width_px == 7,
                "a rewritten file shows its new picture");
    }
    // 2. Another session's file, named in alpha's id: outside alpha's project.
    require_refused(ask(desktop, server, id(alpha, bravo_work / "secret.png"), "", true, frame++), "outside-project",
                    "bravo's file through alpha's id");
    // The same file in bravo's own id is bravo's to show.
    require(ask(desktop, server, id(bravo, bravo_work / "secret.png"), "", true, frame++).state ==
                window::ReplyImageState::Shown,
            "bravo's file through bravo's id");
    // 3. A symlink in alpha's project to bravo's file, and one to the home's keys: refused at the last step.
    fs::create_symlink(bravo_work / "secret.png", alpha_work / "link.png");
    require_refused(ask(desktop, server, id(alpha, alpha_work / "link.png"), "", true, frame++), "outside-project",
                    "a symlink out of the project");
    fs::create_directory_symlink(home / ".ssh", alpha_work / "keys");
    require_refused(ask(desktop, server, id(alpha, alpha_work / "keys" / "key.png"), "", true, frame++),
                    "outside-project", "a folder on the way that leads to the home's keys");
    // 4. In the project but not an image by its bytes.
    require_refused(ask(desktop, server, id(alpha, alpha_work / "notes.png"), "", true, frame++), "not-image",
                    "a text file named as a png");
    // 5. Missing.
    require_refused(ask(desktop, server, id(alpha, alpha_work / "none.png"), "", true, frame++), "missing",
                    "a file that is not there");
    // 6. Traversal: refused by its shape, before any job or any read of the disk.
    require_refused(ask(desktop, server, sync::reply_image_blob_id(alpha, (alpha_work / ".." / "bravo" / "secret.png").string()),
                        "", false, frame++),
                    "path-dot-part", "a path that climbs out with ..");
#else
    // A reply image is named by a POSIX path, as in v1, whose server never ran on Windows: a Windows path is
    // refused by its shape, and this server reads no reply image from its disk yet (unsupported-here).
    require_refused(ask(desktop, server, id(alpha, plot), plot.string(), false, frame++), "path-not-absolute",
                    "a Windows path");
#endif
    require_refused(ask(desktop, server, sync::reply_image_blob_id(alpha, "out/plot.png"), "", false, frame++),
                    "path-not-absolute", "a relative path");
    // 7. A session this window does not show, and an id that is not a reply image's.
    require_refused(ask(desktop, server, sync::reply_image_blob_id(alpha + bravo + 1000, plot.string()), "", false,
                        frame++),
                    "unknown-session", "a session no window shows");
    require_refused(ask(desktop, server, "reply-image:0" + std::to_string(alpha) + ":" + plot.string(), "", false,
                        frame++),
                    "not-found", "a session id with a leading zero");
    require_refused(ask(desktop, server, plot.string(), "", false, frame++), "not-found", "a bare path as the blob id");

    // 8. The window says why, in Starlark's words, never C++'s.
    const auto words = desktop.window().call_view("scripts/views/reply_images.star", "reply_image_refusal_text",
                                                  "[\"outside-project\", \"/w/x.png\"]");
    require(words.ok, "the refusal words are callable from the window");
    require(words.result_json.find("outside the AI's working directory") != std::string::npos,
            "the words say the image is outside the AI's working directory");
}

void run(const char* repo_root) {
    Scratch state("nexus-reply-image");
    write_roster_fixtures(
        state.path,
        R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true},{"name":"bravo","accounts":["fixture"],"admin":true}]})");
    const fs::path home = state.path / "home";
    fs::create_directories(home / ".ssh");
    set_home(home);

    PerSessionMockHost host([](const std::string&, std::string_view) -> std::vector<std::string> { return {}; });
    bus::ManualClock clock;
    engine::EngineConfig config;
    config.state_dir = state.path.string();
    config.game_dir = repo_root;
    config.repo_root = repo_root;
    config.day1_bridge_nova_clis = false;
    config.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2c4a1";
    config.clock_override = &clock;
    config.driver_process_host_override = &host;
    config.local_roster_window = true;
    config.async_jobs_manual_executor = true;

    engine::UnifiedServerEngine server(config);
    const auto opening = server.open();
    if (!opening.ok()) throw std::runtime_error("server open: " + opening.what);
    Desktop desktop(server, config);
    // A failed check leaves no read job behind: the engine's close waits for every job to end.
    try {
        checks(desktop, server, state.path, home);
    } catch (const std::exception& e) {
        std::cerr << "app_engine_desktop_reply_image_test: " << e.what() << "\n";
        while (server.async_jobs().run_next_manual_work()) {
        }
        (void)server.drain_async_completions();
        throw;
    }
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::cerr << "usage: app_engine_desktop_reply_image_test <repo-root>\n";
        return 2;
    }
    try {
        run(argv[1]);
    } catch (const std::exception& e) {
        std::cerr << "app_engine_desktop_reply_image_test: " << e.what() << "\n";
        return 1;
    }
    std::cout << "app_engine_desktop_reply_image_test: passed\n";
    return 0;
}
