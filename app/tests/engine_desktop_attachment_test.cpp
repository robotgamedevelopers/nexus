// Swap row t-sp-window-data, part 9: a draft with a quoted image and a quoted text is sent as v1.0.80 sent a prompt
// with attachments (src/frame_host.cpp deliver, tools/nexus-receive). The window sends the image's bytes to the
// server; the server places them in the session's working directory under incoming/, in an async job (never on its
// loop), and answers with the path; the prompt goes with that path where the image's line was. A window is a
// client: the uploads below are crafted as a hostile one would craft them, and none writes outside its session's
// incoming/. Before this, such a draft was refused ("Send requires a plain-text draft on this connection.").
#include "desktop_test_harness.h"
#include "app/sync/session_info.h"
#include "reply_image_id.h"

#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <memory>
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
    nexus::app::test::send_with_enter(desktop.window(), enter);
}

void command_backspace(Desktop& desktop) {
    namespace ci = nexus::core::interface;
    ci::Input key;
    key.kind = ci::InputKind::key_down;
    key.key_sym = 8;
#if defined(__APPLE__)
    key.modifiers = ci::mod::super;
#else
    key.modifiers = ci::mod::alt;   // the key beside the space bar (app/engine/window_keys.h)
#endif
    desktop.window().route_input(key);
}

// What the window says itself under the conversation, as the game is given it.
bool notice_says(Desktop& desktop, std::uint64_t sid, const std::string& words) {
    return desktop.shell().problem_lines().of(sid).find(words) != std::string::npos;
}

// Runs the one placement job the server started for an upload and delivers its answer on the loop.
void run_placement(Desktop& desktop, engine::UnifiedServerEngine& server) {
    require(desktop.pump_until([&] { return server.server_sync()->uploads_awaited() == 1 && server.running_async_job_count() != 0; }),
            "the placement runs as an async job, and the server owes one answer");
    // One that reads the pictures of a prompt sent before may be ahead of it.
    for (int i = 0; i < 3 && server.server_sync()->uploads_awaited() != 0; ++i) {
        require(server.async_jobs().run_next_manual_work(), "the placement job ran");
        require(server.drain_async_completions() == 1, "its answer was delivered on the loop");
    }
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

void checks(Desktop& desktop, engine::UnifiedServerEngine& server, const engine::EngineConfig& config, const fs::path& state_path,
            const std::vector<std::string>& alpha_lines, PerSessionMockHost& host) {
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
        require(desktop.shell().draft_for_session(alpha).text.empty() &&
                    desktop.window().sending_bubbles(alpha).size() == 1, "the message left the prompt on the press");
        // Its bubble has the image from the press, by the line that names it, in the image's own bytes and size.
        const std::string bubble = desktop.window().sending_bubbles(alpha)[0];
        const auto* sent = desktop.shell().sent_pictures().find(alpha, bubble.substr(0, bubble.find('\n')));
        const auto png = one_pixel_png();
        require(sent != nullptr && *sent->bytes == std::string(png.begin(), png.end()) && sent->width_px == 1 && sent->height_px == 1,
                "the message shows the image it was sent with");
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
        require(desktop.pump_reading([&] { return !desktop.window().draft_upload_pending(alpha); }),
                "the upload ended");
        require(desktop.pump_reading([&] { return desktop.shell().draft_for_session(alpha).text.empty(); }),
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
        require(desktop.pump_reading([&] {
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
        // And its entry, which names the image by its path, still has it; without it, it would read as it did when sent.
        std::string entry;
        require(desktop.pump_reading([&] {
                    const auto* transcript = desktop.transcript(alpha);
                    if (transcript == nullptr) return false;
                    for (const auto& e : transcript->committed_entries())
                        if (e.text.find(path) != std::string::npos) entry = e.text;
                    return !entry.empty();
                }),
                "the message is an entry");
        require(!entry.empty() && desktop.shell().sent_pictures().find(alpha, entry.substr(0, entry.find('\n'))) != nullptr,
                ("the entry's first line is the image's: " + entry).c_str());
        require(desktop.shell().sent_pictures().shown(alpha, entry) == bubble, "and it reads as its bubble did");
        require(desktop.pump_reading([&] { return desktop.shell().sent_pictures().find(alpha, bubble.substr(0, bubble.find('\n'))) == nullptr; }),
                "the name it had on its way holds no picture any more");
        require(entries(bravo_work) == 0, "nothing reached bravo's directory");
    }

    // The first line of the newest bubble on its way: its first file's marker.
    const auto marker_of = [&](std::uint64_t sid) {
        const auto up = desktop.window().sending_bubbles(sid).back();
        return up.substr(0, up.find('\n'));
    };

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
        require(desktop.pump_reading([&] { return presses().empty(); }), "the first prompt is applied: its press is over");
        press_enter(desktop);
        require(presses() == std::vector<std::uint64_t>{window::PressedPrompts::kUnsent}, "a prompt on its way");
        const std::string marker = marker_of(alpha);
        require(desktop.shell().sent_pictures().find(alpha, marker) != nullptr, "its image is in its bubble");
        run_placement(desktop, server);
        require(desktop.pump_reading([&] { return !desktop.window().draft_upload_pending(alpha); }),
                "the failed upload ended");
        require(notice_says(desktop, alpha, "Attachment upload failed for shot.png. The file could not be written"),
                "the window says the upload failed, in the attachments' words");
        // It stands until the person's next key in this conversation: not a modifier alone, and in no other conversation.
        const auto key = [&](std::uint32_t sym) {
            nexus::core::interface::Input input;
            input.kind = nexus::core::interface::InputKind::key_down;
            input.key_sym = sym;
            desktop.window().route_input(input);
        };
        require(!notice_says(desktop, bravo, "failed"), "bravo's conversation says nothing");
        key(0xFFE1);   // Shift
        desktop.select(desktop.tab("bravo"));
        key(0xFF53);   // an arrow, in bravo's
        desktop.select(alpha_tab);
        require(notice_says(desktop, alpha, "Attachment upload failed"), "it stands through what is no key here");
        key(0xE9);     // any key: a letter with no name of its own
        require(!notice_says(desktop, alpha, "Attachment"), "and goes at the next one");
        require(presses().empty(), "and the AI is no longer shown at work for it");
        const auto& kept = desktop.shell().draft_for_session(alpha);
        require(kept.text.empty() && kept.held_text == "and this?" && kept.quoted_images.size() == 1,
                "its words are held again and its image waits");
        require(desktop.window().sending_bubbles(alpha).empty(), "and it is no longer on its way");
        require(desktop.pump_reading([&] { return desktop.shell().sent_pictures().find(alpha, marker) == nullptr; }), "nor is its image kept for a bubble");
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

    // 4. While a message's files are on their way: a setting and a goal wait for it and go after it, in the order pressed;
    // the empty Enter that follows wakes the AI to read the message once it is sent. The AI has been working since 1.
    const auto type = [&](const std::string& text) {
        nexus::core::interface::Input input;
        input.kind = nexus::core::interface::InputKind::text;
        input.text = text;
        desktop.window().route_input(input);
    };
    const auto draft = [&]() -> window::DraftState& { return desktop.shell().draft_for_session(alpha); };
    const auto with_image = [&](const std::string& text, bool dropped = false) {
        window::QuotedImageRef image;
        image.path = dropped ? "shot.png" : "/somewhere/shot.png";
        if (dropped) image.file_bytes = std::make_shared<const std::vector<std::uint8_t>>(one_pixel_png());
        else image.original_bytes = one_pixel_png();
        draft().quoted_images.push_back(image);
        type(text);
        press_enter(desktop);
        require(desktop.window().draft_upload_pending(alpha) && draft().quoted_images.empty(), "the message is on its way");
    };
    const auto snap = [&] { return server.drivers().session(std::to_string(alpha)); };
    const auto given = [&](const std::string& words) {
        for (std::size_t i = 0; i < alpha_lines.size(); ++i)
            if (alpha_lines[i].find(words) != std::string::npos) return static_cast<int>(i);
        return -1;
    };
    // Command-Backspace stops a goal at once. A message whose files are already going up stays on its way,
    // and so does a command waiting behind those files. What is still above the prompt leaves.
    {
        host.enqueue_stdout("alpha", R"({"type":"result","subtype":"success","is_error":false,"result":"done"})");
        require(desktop.pump_reading([&] { return snap()->open_turn == 0; }), "the turn ends");
        host.enqueue_stdout(
            "alpha", R"({"type":"system","subtype":"local_command_output","content":"Goal set: ship the window"})");
        require(desktop.pump_reading([&] {
                    const auto held = sync::read_replicated_session_goal(*desktop.window_sync(), alpha);
                    return held && held->goal == "ship the window";
                }),
                "the goal is shown");
        with_image("keep this message");
        type("/model haiku");
        press_enter(desktop);
        require(draft().text.empty() && snap()->config.model != "haiku", "the setting waits for the files");
        window::QuotedImageRef above;
        above.path = "/somewhere/above.png";
        above.original_bytes = one_pixel_png();
        draft().quoted_images.push_back(above);
        type("scratch");
        command_backspace(desktop);
        require(desktop.window().flush_composer_checkpoint_for_test().ok(), "the clear is kept");
        require(draft().text.empty() && draft().quoted_images.empty() && draft().held_text.empty(),
                "what is above the prompt leaves");
        require(desktop.window().draft_upload_pending(alpha), "the message already on its way stays");
        const auto pending_after_flush = desktop.window_sync()->pending_command_count();
        const bool stopped = desktop.pump_reading([&] {
            return given("/goal clear") >= 0 && desktop.window().draft_upload_pending(alpha);
        });
        if (!stopped) {
            std::string why = "the goal is stopped without waiting for the files";
            why += " pending_at_flush=" + std::to_string(pending_after_flush);
            why += " pending_now=" + std::to_string(desktop.window_sync()->pending_command_count());
            why += desktop.window().draft_upload_pending(alpha) ? " upload=yes" : " upload=no";
            why += " goal_line=" + std::to_string(given("/goal clear"));
            if (const auto* s = snap()) {
                why += " snap_goal="" + s->goal + """;
                why += " open=" + std::to_string(s->open_turn);
                why += " harness=" + std::string(nexus::app::drivers::harness_name(s->config.harness));
                why += " queue=" + std::to_string(s->queue.size());
            }
            const auto held = sync::read_replicated_session_goal(*desktop.window_sync(), alpha);
            why += held ? " window_goal="" + held->goal + """ : " window_goal=none";
            const auto problem = desktop.shell().problem_lines().of(alpha);
            if (!problem.empty()) why += " problem=" + problem;
            why += " lines=" + std::to_string(alpha_lines.size());
            if (!alpha_lines.empty()) {
                auto line = alpha_lines.back();
                if (line.size() > 160) line.resize(160);
                why += " last=" + line;
            }
            throw std::runtime_error(why);
        }
        require(given("keep this message") < 0 && snap()->config.model != "haiku",
                "the message and the setting are still waiting");
        host.enqueue_stdout("alpha", R"({"type":"result","subtype":"success","is_error":false,"result":"done"})");
        require(desktop.pump_reading([&] { return snap()->open_turn == 0; }), "the clear's turn ends");
        run_placement(desktop, server);
        require(desktop.pump_reading([&] {
                    return !desktop.window().draft_upload_pending(alpha) && given("keep this message") >= 0 &&
                           snap()->config.model == "haiku";
                }),
                "the message goes, and then the setting");
        require(given("/goal clear") < given("keep this message"), "the goal was stopped first");
        host.enqueue_stdout(
            "alpha", R"({"type":"system","subtype":"local_command_output","content":"Goal cleared"})");
        require(desktop.pump_reading([&] {
                    const auto held = sync::read_replicated_session_goal(*desktop.window_sync(), alpha);
                    return !held || held->goal.empty();
                }),
                "the goal is gone");
        require(draft().text.empty() && draft().quoted_images.empty() && !desktop.window().draft_upload_pending(alpha),
                "the prompt is clear");
    }

    {
        require(snap()->open_turn != 0, "alpha works");
        with_image("with a picture");
        type("/model opus");
        press_enter(desktop);
        type("/goal win the match");
        press_enter(desktop);
        require(draft().text.empty() && desktop.window().sending_bubbles(alpha).size() == 2,
                "both are taken: the goal's bubble stands under the message's, a setting has none");
        desktop.window().take_queue();
        desktop.pump();
        require(desktop.window_sync()->pending_command_count() == 0 && snap()->config.model != "opus" && given("with a picture") < 0,
                "nothing goes ahead of the message");
        run_placement(desktop, server);
        require(desktop.pump_reading([&] { return given("with a picture") >= 0 && snap()->config.model == "opus"; }),
                "the message goes, and wakes the AI; then the setting");
        require(desktop.pump_reading([&] { return desktop.window().sending_bubbles(alpha).empty(); }), "and the goal");
        require(given("win the match") < 0 || given("win the match") > given("with a picture"), "in the order pressed");
    }

    // Files in every state above the prompt: the ready ones go, an empty one among them, once each; the one that loads and
    // the one that failed stay for the next message, in order (v1.0.80 src/attachments.cpp take).
    {
        const auto chip = [&](const char* name, window::QuotedFileState state, const char* bytes) {
            window::QuotedImageRef file;
            file.path = name;
            file.file_state = state;
            if (state == window::QuotedFileState::Ready)
                file.file_bytes = std::make_shared<const std::vector<std::uint8_t>>(bytes, bytes + std::strlen(bytes));
            else if (state == window::QuotedFileState::Loading) file.file_load = 77;
            else file.file_error = "gone";
            draft().quoted_images.push_back(std::move(file));
        };
        using State = window::QuotedFileState;
        chip("loads.txt", State::Loading, "");
        chip("notes.txt", State::Ready, "notes");
        chip("failed.txt", State::Failed, "");
        chip("empty.txt", State::Ready, "");
        const auto stay = [&] {
            const auto& left = draft().quoted_images;
            return left.size() == 2 && left[0].path == "loads.txt" && left[1].path == "failed.txt";
        };
        type("read both");
        press_enter(desktop);
        require(desktop.window().draft_upload_pending(alpha) && stay(), "the ready ones are on their way");
        desktop.window().take_queue();      // the AI works: it is woken to read it
        run_placement(desktop, server);
        run_placement(desktop, server);
        require(desktop.pump_reading([&] { return given("read both") >= 0; }), "the message goes");
        const std::string line = alpha_lines[static_cast<std::size_t>(given("read both"))];
        require(line.find("/notes.txt\\n") != std::string::npos && line.find("/empty.txt\\nread both") != std::string::npos &&
                    line.find("loads.txt") == std::string::npos && line.find("failed.txt") == std::string::npos,
                line.c_str());
        require(stay(), "and the others still wait");

        // They hold nothing back: words alone go as words, and a goal is a goal.
        type("words alone");
        press_enter(desktop);
        desktop.window().take_queue();
        require(desktop.pump_reading([&] { return given("words alone") >= 0; }) && stay(), "words go by themselves");
        type("/goal finish it");
        press_enter(desktop);
        require(!desktop.window().draft_upload_pending(alpha), "a goal has no file to wait for");
        require(desktop.pump_reading([&] { return desktop.window().sending_bubbles(alpha).empty(); }) && draft().text.empty() && stay(),
                "and goes");
        draft() = window::DraftState{};
    }

    // One message's files at a time: what is sent in another conversation meanwhile waits in its prompt, and the window
    // says so there, as v1.0.80 did (src/frame_host.cpp:2222).
    {
        with_image("alpha's picture");
        require(desktop.shell().sent_pictures().find(alpha, marker_of(alpha)) != nullptr,
                "the sending bubble has its image from the press");
        desktop.select(desktop.tab("bravo"));
        type("hello bravo");
        press_enter(desktop);
        auto& other = desktop.shell().draft_for_session(bravo);
        require(other.text + other.held_text == "hello bravo" && desktop.window().sending_bubbles(bravo).empty(),
                "bravo's words wait");
        require(notice_says(desktop, bravo, "An attachment is uploading. Send this bubble when it finishes."), "and why");
        run_placement(desktop, server);
        require(desktop.pump_reading([&] { return !desktop.window().draft_upload_pending(alpha); }), "alpha's files landed");
        press_enter(desktop);
        require(desktop.pump_reading([&] { return other.text.empty() && other.held_text.empty(); }), "then bravo's words go");
        desktop.select(alpha_tab);
        require(desktop.pump_reading([&] { return desktop.window().sending_bubbles(alpha).empty(); }), "and alpha's have gone");
    }

    // Commands that wait for the files go in the order pressed, whichever conversations they are for (v1's one queue,
    // afterUpload_): bravo's setting, pressed first, does not wait for the files of alpha's goal.
    {
        const auto settled = [&](std::uint64_t sid) { return server.drivers().session(std::to_string(sid))->config.model; };
        with_image("before both");
        desktop.select(desktop.tab("bravo"));
        type("/model haiku");
        press_enter(desktop);
        require(desktop.shell().draft_for_session(bravo).text.empty() && settled(bravo) != "haiku", "bravo's setting waits");
        desktop.select(alpha_tab);
        window::QuotedImageRef image;
        image.path = "/somewhere/shot.png";
        image.original_bytes = one_pixel_png();
        draft().quoted_images.push_back(image);
        type("/goal win with a picture");
        press_enter(desktop);
        desktop.pump();
        require(draft().text.empty() && settled(bravo) != "haiku", "so does alpha's goal, with its own image");
        run_placement(desktop, server);
        require(desktop.pump_reading([&] { return settled(bravo) == "haiku"; }), "bravo's setting goes when the first files land");
        require(desktop.window().draft_upload_pending(alpha) && desktop.window().sending_bubbles(alpha).size() >= 1,
                "ahead of the files of alpha's goal");
        run_placement(desktop, server);
        require(desktop.pump_reading([&] { return desktop.window().sending_bubbles(alpha).empty(); }), "which goes then");
    }

    // /stop with anything after it is a stop: it waits for no file, and ends them.
    {
        with_image("not sent");
        type("/stop all");
        press_enter(desktop);
        require(!desktop.window().draft_upload_pending(alpha) && desktop.window().sending_bubbles(alpha).empty(),
                "the message is off its way on the press");
        run_placement(desktop, server);
        desktop.pump();
        require(given("not sent") < 0, "and is not sent when its file lands");
    }

    // 5. A stop ends the files too, and what waited for them: nothing is sent when they land.
    {
        with_image("never sent");
        const std::string marker = marker_of(alpha);
        type("/model sonnet");
        press_enter(desktop);
        type("/stop");
        press_enter(desktop);
        require(!desktop.window().draft_upload_pending(alpha) && desktop.window().sending_bubbles(alpha).empty(),
                "the message is off its way on the press");
        require(desktop.pump_reading([&] { return desktop.shell().sent_pictures().find(alpha, marker) == nullptr; }), "its image with it");
        require(notice_says(desktop, alpha, "Queued commands for alpha were cancelled."), "and the window says what else went");
        run_placement(desktop, server);
        desktop.pump();
        require(given("never sent") < 0 && snap()->config.model == "opus" && draft().held_text.empty(), "nothing goes later");
    }

    // A goal whose file did not land is held, and sent again as it is it is a goal still (v1.0.80 src/frame_host.cpp deliver).
    {
        fs::remove_all(alpha_work / "incoming");
        fs::create_directory_symlink(state_path / "elsewhere", alpha_work / "incoming");
        with_image("/goal win it back");
        const auto is_goal = [&] {
            const auto bubble = desktop.window().sending_bubbles(alpha).back();
            return bubble.rfind("/goal [shot.png ", 0) == 0 && bubble.find("]\nwin it back") != std::string::npos;
        };
        require(is_goal(), "a goal with its file");
        run_placement(desktop, server);
        require(desktop.pump_reading([&] { return !desktop.window().draft_upload_pending(alpha); }), "whose upload ended");
        require(draft().text + draft().held_text == "/goal win it back" && draft().quoted_images.size() == 1, "is the person's again");
        fs::remove(alpha_work / "incoming");
        press_enter(desktop);
        require(desktop.window().draft_upload_pending(alpha) && is_goal(), "and goes as a goal again");
        type("/stop");
        press_enter(desktop);
        run_placement(desktop, server);
        desktop.pump();
        require(draft().held_text.empty() && desktop.window().sending_bubbles(alpha).empty(), "the stop ends it");
    }

    // An upload that fails with a setting waiting behind it: the setting goes, by itself, and the line that says what failed
    // stands until the person's next key.
    {
        const fs::path elsewhere = state_path / "elsewhere";
        fs::remove_all(alpha_work / "incoming");
        fs::create_directory_symlink(elsewhere, alpha_work / "incoming");
        with_image("never placed");
        type("/model sonnet");
        press_enter(desktop);
        run_placement(desktop, server);
        require(desktop.pump_reading([&] { return snap()->config.model == "sonnet"; }), "the setting went");
        require(notice_says(desktop, alpha, "Attachment upload failed for shot.png."), "and the line still says what failed");
        nexus::core::interface::Input key;
        key.kind = nexus::core::interface::InputKind::key_down;
        key.key_sym = 'x';
        desktop.window().route_input(key);
        require(!notice_says(desktop, alpha, "Attachment upload failed"), "the next key takes it away");
        fs::remove(alpha_work / "incoming");
        draft() = window::DraftState{};
    }

    // A message on its way whose files are more than a handover takes is handed over as the server was sent it, the file's
    // place in its text: the window is handed over all the same.
    {
        window::QuotedImageRef large;
        large.path = "large.bin";
        large.file_bytes = std::make_shared<const std::vector<std::uint8_t>>(std::size_t(5) << 20, std::uint8_t{'x'});
        draft().quoted_images.push_back(large);
        type("read the large one");
        press_enter(desktop);
        desktop.link().hold_window_to_server(sync::kChannelCmd, true);
        require(desktop.pump_reading([&] { return server.running_async_job_count() == 1; }, 400), "it is all with the server");
        run_placement(desktop, server);
        require(desktop.pump_reading([&] { return !desktop.window().draft_upload_pending(alpha); }), "and has its place");
        std::vector<std::uint8_t> handover;
        require(desktop.window().save_handover(handover).ok() && handover.size() < (std::size_t(1) << 20), "the handover is small");
        sync::MemoryChannelPair other;
        engine::UnifiedWindowEngine next(config);
        require(next.open(&other.window_side(), true).ok() && next.restore_handover(handover).ok(), "the next window");
        const auto kept = next.sent_prompts().unanswered();
        require(kept.size() == 1 && !kept[0].with_files() && kept[0].text.rfind("incoming/", 0) == 0 &&
                    kept[0].text.find("/large.bin\nread the large one") != std::string::npos, "has the message with the file's place");
        desktop.link().hold_window_to_server(sync::kChannelCmd, false);
        desktop.window().take_queue();
        require(desktop.pump_reading([&] { return desktop.window().sending_bubbles(alpha).empty(); }), "and it goes");
    }

    // 6. A message whose files landed and that the server then refuses, and one sent after it: both are the person's
    // again, in the order he sent them, the first as he wrote it, with its image.
    {
        with_image("refused with a picture", /*dropped=*/true);
        const std::string marker = marker_of(alpha);
        desktop.link().hold_window_to_server(sync::kChannelCmd, true);
        run_placement(desktop, server);
        require(desktop.pump_reading([&] { return !desktop.window().draft_upload_pending(alpha); }), "the files landed");
        type("refused after it");
        press_enter(desktop);
        type("held since");
        nexus::core::interface::Input enter;
        enter.kind = nexus::core::interface::InputKind::key_down;
        enter.key_sym = 13;
        desktop.window().route_input(enter);
        require(desktop.window().sending_bubbles(alpha).size() == 2 && draft().held_text == "held since", "two on their way");

        // A window that takes over before the answer still has what he wrote.
        std::vector<std::uint8_t> handover;
        require(desktop.window().save_handover(handover).ok(), "hand the window over");
        sync::MemoryChannelPair other;
        engine::UnifiedWindowEngine next(config);
        require(next.open(&other.window_side(), true).ok() && next.restore_handover(handover).ok(), "the next window");
        const auto kept = next.sent_prompts().unanswered();
        require(kept.size() == 2 && kept[0].typed == "refused with a picture" && kept[0].images.size() == 1 &&
                    window::quoted_bytes(kept[0].images[0]) == one_pixel_png() && !kept[1].with_files(),
                "the words and the image are with the message");

        server.server_sync()->set_command_handler(
            [](const sync::SyncCommand&, nexus::app::store::Transaction&, sync::CommandResult& result) {
                const std::string why = "the conversation is closed";
                result.accepted = false;
                result.payload.assign(why.begin(), why.end());
                return nexus::app::store::Status::ok();
            });
        desktop.link().hold_window_to_server(sync::kChannelCmd, false);
        require(desktop.shell().sent_pictures().find(alpha, marker) != nullptr, "its bubble has its image until the answer");
        require(desktop.pump_reading([&] { return desktop.window().sending_bubbles(alpha).empty(); }), "refused");
        require(desktop.pump_reading([&] { return desktop.shell().sent_pictures().find(alpha, marker) == nullptr; }), "and not after it");
        require(draft().held_text == "refused with a picture\n\nrefused after it\n\nheld since", draft().held_text.c_str());
        require(draft().quoted_images.size() == 1 && window::quoted_bytes(draft().quoted_images[0]) == one_pixel_png(),
                "and its image waits");
        require(notice_says(desktop, alpha, "Could not send prompt: the conversation is closed"), "and why");
    }
#else
    (void)host;
    // v1's receiver never ran on a Windows server: an upload is refused there, and said so.
    {
        const auto a = upload(desktop, server, std::to_string(alpha), "f.txt", true);
        require(!a.placed && a.text == "unsupported-here", "a Windows server places no attachment yet");
    }
#endif

    // 7. The words are the window's Starlark's.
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
        checks(desktop, server, config, state.path, alpha_lines, host);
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
