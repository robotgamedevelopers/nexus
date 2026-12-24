// The file of unsent text cannot be read or written (engine/composer_checkpoint.h; engine.cpp gate_commands). A prompt and
// a stop go to the server all the same, as in v1.0.80 (src/frame_host.cpp:101, src/client_home_keep.cpp:147), the window
// says in the conversation what is wrong and where the file is, and a file that could not be read is set aside whole.
// And a window that starts later from the file as it was before it could not be written loses no prompt and sends none
// twice.
#include "desktop_test_harness.h"

#include "app/engine/composer_checkpoint.h"
#include "app/sync/session_action.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <thread>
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

std::string read_file(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

// Whether the window said it: remembered from round to round, since the shell's own copy goes with the next change of the
// conversation.
struct Said {
    Desktop& desk;
    std::uint64_t sid;
    std::string all;
    void look() {
        const auto* t = desk.transcript(sid);
        if (t == nullptr) return;
        for (const auto& e : t->committed_entries())
            if (e.kind == window::TranscriptEntryKind::Notice && all.find(e.text) == std::string::npos) all += e.text + "\n";
    }
    bool has(const std::string& words) {
        look();
        return all.find(words) != std::string::npos;
    }
};

struct World {
    Scratch state{"nexus-unsent-file"};
    std::vector<std::string> given;   // what alpha's driver was given, in order
    int interrupts = 0;
    PerSessionMockHost host;
    bus::ManualClock clock;
    engine::EngineConfig config;

    explicit World(const char* repo_root)
        : host([this](const std::string&, std::string_view line) -> std::vector<std::string> {
              const std::string text(line);
              if (text.find("interrupt") != std::string::npos) ++interrupts;
              given.push_back(text);
              return {};
          }) {
        write_roster_fixtures(state.path,
                              R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true}]})");
        fs::create_directories(state.path / "window");
        config.state_dir = state.path.string();
        config.game_dir = repo_root;
        config.repo_root = repo_root;
        config.day1_bridge_nova_clis = false;
        config.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2c4a7";
        config.clock_override = &clock;
        config.driver_process_host_override = &host;
        config.local_roster_window = true;
        config.composer_checkpoint_path = file().string();
    }
    fs::path file() const { return state.path / "window" / "l6-composers.bin"; }
    std::vector<fs::path> set_aside() const {
        std::vector<fs::path> out;
        for (const auto& entry : fs::directory_iterator(state.path / "window")) {
            if (entry.path().filename().string().rfind("l6-composers.bin.unread-", 0) == 0) out.push_back(entry.path());
        }
        std::sort(out.begin(), out.end());
        return out;
    }
    int times(const std::string& words) const {
        return static_cast<int>(std::count_if(given.begin(), given.end(),
                                              [&](const auto& line) { return line.find(words) != std::string::npos; }));
    }
};

std::uint64_t show_alpha(Desktop& desk) {
    const auto alpha = desk.tab("alpha");
    desk.select(alpha);
    return alpha.session_id;
}

// The AI's turn ends, so that the next prompt is given to it and not kept behind this one.
void finish(World& w, Desktop& desk, engine::UnifiedServerEngine& server, std::uint64_t sid) {
    test::enqueue_completion(w.host, "alpha", "done", "done");
    require(desk.pump_until([&] { return server.drivers().session(std::to_string(sid))->open_turn == 0; }), "the turn ends");
    desk.pump();   // the window has it too
}

// Sends `words`, and returns once alpha's driver has them. The rounds draw frames and write files, whose time is the
// machine's own, so the wait has a bound in rounds and none in seconds.
void prompt(World& w, Desktop& desk, std::uint64_t sid, const std::string& words, Said* said = nullptr) {
    const int before = w.times(words);
    require(desk.window().submit_session_prompt(std::to_string(sid), words).is_ok(), ("sent: " + words).c_str());
    for (int i = 0; i < 400 && w.times(words) == before; ++i) {
        (void)desk.window().flush_composer_checkpoint_for_test();
        desk.pump(1);
        if (said != nullptr) said->look();
    }
    require(w.times(words) == before + 1, ("the AI has it: " + words).c_str());
    require(desk.pump_until([&] { return desk.window_sync()->pending_command_count() == 0; }), "and it is answered");
}

// A file that cannot be read, `broken` at the start: set aside as it was, and everything goes on.
void unreadable(const char* repo_root, const std::string& what, const std::string& broken, std::uintmax_t size = 0) {
    World w(repo_root);
    engine::UnifiedServerEngine server(w.config);
    require(server.open().ok(), "open the server");
    write_fixture(w.file(), broken);
    if (size != 0) fs::resize_file(w.file(), size);
    {
        Desktop desk(server, w.config);
        const auto sid = show_alpha(desk);
        Said said{desk, sid, {}};
        require(said.has("could not be read"), (what + ": the conversation says so").c_str());
        prompt(w, desk, sid, "after " + what);
        require(desk.window().send_session_action(sync::kCmdSessionStop, sid).is_ok(), "a stop is sent");
        require(desk.pump_until([&] { return w.interrupts > 0; }), (what + ": a stop reaches the AI").c_str());
        const auto aside = w.set_aside();
        require(aside.size() == 1 && fs::file_size(aside[0]) == (size != 0 ? size : broken.size()) &&
                    (size != 0 || read_file(aside[0]) == broken),
                (what + ": the file is kept whole under another name").c_str());
        require(said.has(aside[0].string()), (what + ": and where it is").c_str());
        desk.shell().draft_for_session(sid).text = "typed since";
        require(desk.window().flush_composer_checkpoint_for_test().ok(), "what is typed is kept again");
    }
    // The next start reads the new file, and says nothing.
    Desktop desk(server, w.config);
    const auto sid = show_alpha(desk);
    require(desk.shell().draft_for_session(sid).text == "typed since" && w.set_aside().size() == 1 &&
                !Said{desk, sid, {}}.has("could not be read"),
            (what + ": the next window has what was typed").c_str());
}

// A second bad file does not take the first one's place.
void two_bad_files(const char* repo_root) {
    World w(repo_root);
    engine::UnifiedServerEngine server(w.config);
    require(server.open().ok(), "open the server");
    for (const char* text : {"first bad file", "second bad file"}) {
        write_fixture(w.file(), text);
        Desktop desk(server, w.config);
    }
    const auto aside = w.set_aside();
    require(aside.size() == 2 && read_file(aside[0]) == "first bad file" && read_file(aside[1]) == "second bad file",
            "each keeps a name of its own");
}

// The file cannot be written: its directory is gone, then back with the file as it was.
void unwritable(const char* repo_root) {
    World w(repo_root);
    engine::UnifiedServerEngine server(w.config);
    require(server.open().ok(), "open the server");
    const fs::path there = w.state.path / "window", away = w.state.path / "window-away";
    {
        Desktop desk(server, w.config);
        const auto sid = show_alpha(desk);
        prompt(w, desk, sid, "written down");
        finish(w, desk, server, sid);
        require(desk.window().flush_composer_checkpoint_for_test().ok() && fs::exists(w.file()), "the file is written");
        fs::rename(there, away);
        Said said{desk, sid, {}};
        prompt(w, desk, sid, "unkept one", &said);
        finish(w, desk, server, sid);
        // Said as soon as it holds a command up, with the file's name.
        require(said.has("is not being saved") && said.has(w.file().string()), "the conversation says so");
        prompt(w, desk, sid, "unkept two");
        require(desk.window().send_session_action(sync::kCmdSessionStop, sid).is_ok(), "a stop is sent");
        require(desk.pump_until([&] { return w.interrupts > 0; }), "and reaches the AI");
        finish(w, desk, server, sid);
        // A window that takes over has the commands' numbers, and what was typed.
        desk.shell().draft_for_session(sid).text = "typed unkept";
        std::vector<std::uint8_t> handover;
        require(desk.window().save_handover(handover).ok(), "it hands over all the same");
        Desktop next(server, w.config, &handover);
        require(next.shell().draft_for_session(sid).text == "typed unkept", "what was typed went over");
        prompt(w, next, sid, "unkept three");
        finish(w, next, server, sid);
    }
    // The next start has the file from before: its next command has the number of one that was sent since.
    fs::rename(away, there);
    Desktop desk(server, w.config);
    const auto sid = show_alpha(desk);
    prompt(w, desk, sid, "after the restart");
    for (const char* words : {"written down", "unkept one", "unkept two", "unkept three", "after the restart"}) {
        require(w.times(words) == 1, words);
    }
    require(desk.window().flush_composer_checkpoint_for_test().ok() && !Said{desk, sid, {}}.has("is not being saved"), "and is kept again");
}

// Once the file can be written again it has the commands again: one that had no answer when its window ended is sent by
// the next.
void written_again(const char* repo_root) {
    World w(repo_root);
    engine::UnifiedServerEngine server(w.config);
    require(server.open().ok(), "open the server");
    const fs::path there = w.state.path / "window", away = w.state.path / "window-away";
    {
        Desktop desk(server, w.config);
        const auto sid = show_alpha(desk);
        fs::rename(there, away);
        prompt(w, desk, sid, "while it could not");
        finish(w, desk, server, sid);
        fs::rename(away, there);
        // The next write is tried a second after the one that failed: the machine's own time, bounded.
        const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(20);
        while (!fs::exists(w.file()) && std::chrono::steady_clock::now() < until) {
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
            desk.pump(1);
        }
        require(fs::exists(w.file()), "it is written again");
        desk.pump();
        desk.link().set_outage(true);
        require(desk.window().submit_session_prompt(std::to_string(sid), "never answered").is_ok(), "a prompt with no link");
        for (int i = 0; i < 4; ++i) {
            require(desk.window().flush_composer_checkpoint_for_test().ok(), "the file has it");
            (void)desk.window().tick_window_sync();
        }
        require(w.times("never answered") == 0, "it has not gone");
    }
    Desktop desk(server, w.config);
    (void)show_alpha(desk);
    require(desk.pump_until([&] { return w.times("never answered") == 1; }), "the next window sends it");
    desk.pump();
    require(w.times("never answered") == 1 && w.times("while it could not") == 1, "each once");
}

// A command the file has, and no answer yet, when the file can no longer be written and the window is to hand over: it does
// not hand over under a lineage of its own, which would have the command run by both the next window and one that starts
// from the file. Once it is answered it does.
void handed_over_unanswered(const char* repo_root) {
    World w(repo_root);
    engine::UnifiedServerEngine server(w.config);
    require(server.open().ok(), "open the server");
    const fs::path there = w.state.path / "window", away = w.state.path / "window-away";
    {
        Desktop desk(server, w.config);
        const auto sid = show_alpha(desk);
        desk.link().set_outage(true);
        require(desk.window().submit_session_prompt(std::to_string(sid), "only once").is_ok(), "a prompt");
        require(desk.window().flush_composer_checkpoint_for_test().ok(), "the file has it, and no tick has said so");
        fs::rename(there, away);
        desk.shell().draft_for_session(sid).text = "typed since";
        std::vector<std::uint8_t> handover;
        require(!desk.window().save_handover(handover).ok(), "it does not hand over yet");
        desk.link().set_outage(false);
        require(desk.pump_until([&] { return w.times("only once") == 1 && desk.window_sync()->pending_command_count() == 0; }),
                "the prompt goes, and is answered");
        require(desk.window().save_handover(handover).ok(), "then it does");
        Desktop next(server, w.config, &handover);
        require(next.shell().draft_for_session(sid).text == "typed since", "with what was typed");
        finish(w, next, server, sid);
    }
    fs::rename(away, there);
    Desktop desk(server, w.config);
    const auto sid = show_alpha(desk);
    prompt(w, desk, sid, "and the next");
    require(w.times("only once") == 1, "it ran once");
}

// The next window can neither read the file nor set it aside: what it was handed goes all the same.
void handed_to_one_without_a_file(const char* repo_root) {
    World w(repo_root);
    engine::UnifiedServerEngine server(w.config);
    require(server.open().ok(), "open the server");
    const fs::path there = w.state.path / "window";
    Desktop desk(server, w.config);
    const auto sid = show_alpha(desk);
    prompt(w, desk, sid, "answered before");
    finish(w, desk, server, sid);
    // Damaged, and nothing can be written beside it: this window leaves it too, so the server has not heard of the lineage
    // it hands on, and learns from the next window's hello alone that the first command of it was answered.
    desk.link().set_outage(true);
    write_fixture(w.file(), "damaged since");
    fs::permissions(there, fs::perms::owner_read | fs::perms::owner_exec);
    const auto lineage = desk.window_sync()->client_epoch();
    require(desk.window().submit_session_prompt(std::to_string(sid), "handed on").is_ok(), "a prompt with no link");
    std::vector<std::uint8_t> handover;
    const bool handed = desk.window().save_handover(handover).ok();
    if (!handed || desk.window_sync()->client_epoch() == lineage) {
        fs::permissions(there, fs::perms::owner_all);
        // A login that may write anywhere (root, in a container) has no such directory: there is nothing to see.
        require(handed && fs::file_size(w.file()) != std::string("damaged since").size(), "hand over under a lineage of its own");
        return;
    }
    {
        Desktop next(server, w.config, &handover);
        const bool sent = next.pump_until([&] { return w.times("handed on") == 1; });
        fs::permissions(there, fs::perms::owner_all);
        require(sent, "what was handed on goes");
        next.pump();
        require(w.times("handed on") == 1 && w.times("answered before") == 1, "once");
    }
}

// Images quoted in several prompts are more than the file holds: a prompt elsewhere goes.
void over_the_limit(const char* repo_root) {
    World w(repo_root);
    engine::UnifiedServerEngine server(w.config);
    require(server.open().ok(), "open the server");
    Desktop desk(server, w.config);
    const auto sid = show_alpha(desk);
    for (std::uint64_t other = 1; other <= 2; ++other) {
        window::QuotedImageRef image;
        image.path = "/somewhere/big.png";
        image.original_bytes.assign(engine::ComposerCheckpoint::kMaxBytes / 2 + 1, 7);
        desk.shell().draft_for_session(1000000 + other).quoted_images.push_back(std::move(image));
    }
    Said said{desk, sid, {}};
    (void)desk.window().flush_composer_checkpoint_for_test();
    for (int i = 0; i < 2000 && !said.has("more than 64 MiB"); ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
        (void)desk.window().tick_window_sync();
    }
    require(said.has("more than 64 MiB"), "the conversation says why nothing is saved");
    prompt(w, desk, sid, "beside the images");
}

std::string of_a_later_format() {
    store::Writer writer;
    writer.u32(0x3950434Eu);   // NCP9
    writer.u32(0);
    writer.u32(store::crc32c(store::ByteSpan(writer.out())));
    return {writer.out().begin(), writer.out().end()};
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::cerr << "usage: app_engine_desktop_unsent_file_test <repo-root>\n";
        return 2;
    }
    try {
        unreadable(argv[1], "a damaged file", "these are no drafts");
        unreadable(argv[1], "a later format", of_a_later_format());
        unreadable(argv[1], "a file past 64 MiB", "NCP3", engine::ComposerCheckpoint::kMaxBytes + 1);
        two_bad_files(argv[1]);
        unwritable(argv[1]);
        written_again(argv[1]);
        handed_over_unanswered(argv[1]);
        handed_to_one_without_a_file(argv[1]);
        over_the_limit(argv[1]);
    } catch (const std::exception& e) {
        std::cerr << "app_engine_desktop_unsent_file_test: " << e.what() << "\n";
        return 1;
    }
    std::cout << "app_engine_desktop_unsent_file_test: passed\n";
    return 0;
}
