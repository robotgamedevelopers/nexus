// Swap row t-sp-window-data, part 9: a draft with a quoted image and a quoted text is sent as v1.0.80 sent a prompt
// with attachments (src/frame_host.cpp deliver, tools/nexus-receive). The window sends the image's bytes to the
// server; the server places them in the session's working directory under incoming/, in an async job (never on its
// loop), and answers with the path; the prompt goes with that path where the image's line was. A window is a
// client: the uploads below are crafted as a hostile one would craft them, and none writes outside its session's
// incoming/. Before this, such a draft was refused ("Send requires a plain-text draft on this connection.").
#include "desktop_test_harness.h"
#include "reply_image_id.h"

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

std::string read_file(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

std::size_t entries(const fs::path& dir) {
    std::error_code ec;
    if (!fs::is_directory(dir, ec)) return 0;
    return static_cast<std::size_t>(std::distance(fs::directory_iterator(dir), fs::directory_iterator()));
}

void press_enter(Desktop& desktop) {
    namespace ci = nexus::core::interface;
    ci::Input enter;
    enter.kind = ci::InputKind::key_down;
    enter.key_sym = 13;
    desktop.window().route_input(enter);
}

bool notice_says(Desktop& desktop, std::uint64_t sid, const std::string& words) {
    const auto* t = desktop.transcript(sid);
    if (t == nullptr) return false;
    for (const auto& e : t->committed_entries()) {
        if (e.text.find(words) != std::string::npos) return true;
    }
    return false;
}

// Runs the one placement job the server started for an upload and delivers its answer on the loop.
void run_placement(Desktop& desktop, engine::UnifiedServerEngine& server) {
    require(desktop.pump_until([&] { return server.running_async_job_count() == 1; }),
            "the placement runs as an async job");
    require(server.server_sync()->uploads_awaited() == 1, "the server owes one answer");
    require(server.async_jobs().run_next_manual_work(), "the placement job ran");
    require(server.drain_async_completions() == 1, "its answer was delivered on the loop");
    require(server.server_sync()->uploads_awaited() == 0, "no answer is still owed");
}

// A crafted upload, straight through the window's sync: its answer, and whether the server needed a job for it.
sync::WindowSync::UploadAnswer upload(Desktop& desktop, engine::UnifiedServerEngine& server, const std::string& sid,
                                      const std::string& name, bool job) {
    std::uint64_t id = 0;
    require(desktop.window_sync()->send_upload(sid, name, {'x'}, &id).is_ok(), "the window sends the upload");
    if (job) {
        run_placement(desktop, server);
    } else {
        desktop.pump();
        require(!server.async_jobs().run_next_manual_work(), "no job was started for it");
    }
    require(desktop.pump_until([&] { return desktop.window_sync()->upload_answer(id).has_value(); }),
            "the upload has its answer");
    return *desktop.window_sync()->take_upload_answer(id);
}

void checks(Desktop& desktop, engine::UnifiedServerEngine& server, const fs::path& state_path,
            const std::vector<std::string>& alpha_lines) {
    const auto alpha_tab = desktop.tab("alpha");
    const std::uint64_t alpha = alpha_tab.session_id;
    const std::uint64_t bravo = desktop.tab("bravo").session_id;
    require(alpha != 0 && bravo != 0 && alpha != bravo, "alpha and bravo have their own sessions");
    const fs::path alpha_work = state_path / "work" / "alpha";
    const fs::path bravo_work = state_path / "work" / "bravo";
    fs::create_directories(alpha_work);
    fs::create_directories(bravo_work);
    desktop.select(alpha_tab);

#if !defined(_WIN32)
    // 1. A quoted reply image and a quoted text, with typed words: the image goes to alpha's incoming/ by an async
    // job, and the prompt names it there, the quote ahead of the words.
    {
        auto& draft = desktop.shell().draft_for_session(alpha);
        window::QuotedImageRef image;
        image.path = (alpha_work / "out" / "plot.png").string();
        image.blob_id = sync::reply_image_blob_id(alpha, image.path);
        image.original_bytes = one_pixel_png();
        draft.quoted_images.push_back(image);
        draft.quoted_text_blocks.push_back("line one\nline two");
        draft.text = "what is this?";
        press_enter(desktop);
        require(desktop.window().draft_upload_pending(alpha), "the image is uploading");
        const auto look = [&] { return desktop.shell().cursor_for_session(alpha).state().look; };
        require(look() == sync::CursorLook::Pulse, "the AI is shown at work from the press, its file still on the way");
        desktop.pump();
        require(desktop.window().draft_upload_pending(alpha) && look() == sync::CursorLook::Pulse,
                "and in every frame of the upload");
        // Quoted after Enter, while the first image uploads: not part of this send, so it stays in the draft.
        window::QuotedImageRef later = image;
        later.path = (alpha_work / "out" / "later.png").string();
        later.blob_id = sync::reply_image_blob_id(alpha, later.path);
        desktop.shell().draft_for_session(alpha).quoted_images.push_back(later);
        desktop.shell().draft_for_session(alpha).quoted_text_blocks.push_back("line one\nline two");
        require(!notice_says(desktop, alpha, "plain-text draft"), "the draft is not refused");
        run_placement(desktop, server);
        require(desktop.pump_until([&] { return !desktop.window().draft_upload_pending(alpha); }),
                "the upload ended");
        require(desktop.pump_until([&] { return desktop.shell().draft_for_session(alpha).text.empty(); }),
                "the prompt was accepted and the draft cleared");
        const auto& left = desktop.shell().draft_for_session(alpha);
        require(left.quoted_images.size() == 1 && left.quoted_images[0].path == later.path &&
                    left.quoted_text_blocks.size() == 1,
                "the quotes it took went with it, and those added after Enter stayed");
        desktop.shell().draft_for_session(alpha) = window::DraftState{};
        require(entries(alpha_work / "incoming") == 1, "one folder in alpha's incoming/");
        const fs::path folder = fs::directory_iterator(alpha_work / "incoming")->path();
        require(read_file(folder / "plot.png") == std::string(one_pixel_png().begin(), one_pixel_png().end()),
                "the file holds the image's bytes");
        const std::string path = "incoming/" + folder.filename().string() + "/plot.png";
        // In the driver's JSON line: the path, then the quote's lines, then the words, in that order.
        require(desktop.pump_until([&] {
                    for (const auto& line : alpha_lines) {
                        const auto at = line.find(path + "\\n");
                        const auto quote = line.find("line one\\n", at == std::string::npos ? 0 : at);
                        const auto words = line.find("line two\\n\\nwhat is this?",
                                                     quote == std::string::npos ? 0 : quote);
                        if (at != std::string::npos && quote != std::string::npos && words != std::string::npos)
                            return true;
                    }
                    return false;
                }),
                "alpha's driver got the prompt with the image's path, the quote and the words");
        require(entries(bravo_work) == 0, "nothing reached bravo's directory");
    }

    // 2. A placement that fails (incoming/ a symlink out): said in Starlark's words, the draft kept, nothing sent.
    {
        const fs::path elsewhere = state_path / "elsewhere";
        fs::create_directories(elsewhere);
        fs::remove_all(alpha_work / "incoming");
        fs::create_directory_symlink(elsewhere, alpha_work / "incoming");
        auto& draft = desktop.shell().draft_for_session(alpha);
        window::QuotedImageRef image;
        image.path = "/somewhere/shot.png";
        image.original_bytes = one_pixel_png();
        draft.quoted_images.push_back(image);
        draft.text = "and this?";
        const std::size_t lines_before = alpha_lines.size();
        const auto presses = [&] { return desktop.shell().pressed_for_session(alpha).outgoing(); };
        require(desktop.pump_until([&] { return presses().empty(); }), "the first prompt is applied: its press is over");
        press_enter(desktop);
        require(presses() == std::vector<std::uint64_t>{window::PressedPrompts::kUnsent}, "a prompt on its way");
        run_placement(desktop, server);
        require(desktop.pump_until([&] { return !desktop.window().draft_upload_pending(alpha); }),
                "the failed upload ended");
        require(notice_says(desktop, alpha, "Attachment upload failed for shot.png. The file could not be written"),
                "the window says the upload failed, in the attachments' words");
        require(presses().empty(), "and the AI is no longer shown at work for it");
        const auto& kept = desktop.shell().draft_for_session(alpha);
        require(kept.text == "and this?" && kept.quoted_images.size() == 1, "the draft is kept as it was");
        desktop.pump();
        require(alpha_lines.size() == lines_before, "no prompt went to alpha's driver");
        require(entries(elsewhere) == 0, "nothing was written where the symlink points");
        fs::remove(alpha_work / "incoming");
        desktop.shell().draft_for_session(alpha) = window::DraftState{};
    }

    // 3. Crafted uploads: a name that climbs, a name with a slash, a session no window shows; each refused with no
    // job and no write. Bravo's own upload lands in bravo's incoming/, never alpha's.
    {
        const auto before = entries(alpha_work);
        auto a = upload(desktop, server, std::to_string(alpha), "..", false);
        require(!a.placed && a.text == "bad-name", "a name of .. is refused");
        a = upload(desktop, server, std::to_string(alpha), "../../escape.txt", false);
        require(!a.placed && a.text == "bad-name", "a name with a slash is refused");
        a = upload(desktop, server, std::to_string(alpha + bravo + 1000), "f.txt", false);
        require(!a.placed && a.text == "unknown-session", "a session no window shows is refused");
        a = upload(desktop, server, "0" + std::to_string(alpha), "f.txt", false);
        require(!a.placed && a.text == "unknown-session", "a session id with a leading zero is refused");
        require(entries(alpha_work) == before && !fs::exists(state_path / "escape.txt"), "nothing was written");
        a = upload(desktop, server, std::to_string(bravo), "note.txt", true);
        require(a.placed && a.text.rfind("incoming/", 0) == 0, "bravo's upload is placed");
        require(read_file(bravo_work / a.text) == "x", "in bravo's incoming/");
        require(!fs::exists(alpha_work / "incoming"), "and not in alpha's");
    }
#else
    // v1's receiver never ran on a Windows server: an upload is refused there, and said so.
    {
        const auto a = upload(desktop, server, std::to_string(alpha), "f.txt", true);
        require(!a.placed && a.text == "unsupported-here", "a Windows server places no attachment yet");
    }
#endif

    // 4. The words are the window's Starlark's.
    const auto words = desktop.window().call_view("scripts/views/attachments.star", "attachment_upload_failed_text",
                                                  "[\"a.txt\", \"bad-name\"]");
    require(words.ok && words.result_json.find("Attachment upload failed for a.txt. Invalid attachment filename.") !=
                            std::string::npos,
            "the failure words come from scripts/views/attachments.star");
}

void run(const char* repo_root) {
    Scratch state("nexus-attachment");
    write_roster_fixtures(
        state.path,
        R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true},{"name":"bravo","accounts":["fixture"],"admin":true}]})");

    std::vector<std::string> alpha_lines;
    PerSessionMockHost host([&](const std::string& seat, std::string_view line) -> std::vector<std::string> {
        if (seat == "alpha") alpha_lines.emplace_back(line);
        return {};
    });
    bus::ManualClock clock;
    engine::EngineConfig config;
    config.state_dir = state.path.string();
    config.game_dir = repo_root;
    config.repo_root = repo_root;
    config.day1_bridge_nova_clis = false;
    config.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2c4a2";
    config.clock_override = &clock;
    config.driver_process_host_override = &host;
    config.local_roster_window = true;
    config.async_jobs_manual_executor = true;

    engine::UnifiedServerEngine server(config);
    const auto opening = server.open();
    if (!opening.ok()) throw std::runtime_error("server open: " + opening.what);
    Desktop desktop(server, config);
    // A failed check leaves no job behind: the engine's close waits for every job to end.
    try {
        checks(desktop, server, state.path, alpha_lines);
    } catch (const std::exception& e) {
        std::cerr << "app_engine_desktop_attachment_test: " << e.what() << "\n";
        while (server.async_jobs().run_next_manual_work()) {
        }
        (void)server.drain_async_completions();
        throw;
    }
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::cerr << "usage: app_engine_desktop_attachment_test <repo-root>\n";
        return 2;
    }
    try {
        run(argv[1]);
    } catch (const std::exception& e) {
        std::cerr << "app_engine_desktop_attachment_test: " << e.what() << "\n";
        return 1;
    }
    std::cout << "app_engine_desktop_attachment_test: passed\n";
    return 0;
}
