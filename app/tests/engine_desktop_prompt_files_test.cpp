// What goes with a message, in the drawn window and through the real server to the AI: a long paste is pasted.txt, a
// shorter one a quote (v1.0.80 src/frame_host.cpp :3272, src/view.cpp pasteAsQuote), a quoted picture stands over the
// prompt until it is sent (:1831), and the AI is given the picture itself, its place in incoming/ named in the text
// (drivers/claude/src/images.ts). From Stella's engine_desktop_paste_test and engine_desktop_quoted_picture_test, whose
// cases these are, over the prompt that is drawn. No sleep, no socket; the server's file work is run by hand.
#include "desktop_test_harness.h"

#include "app/window_prax/prax_painter.h"
#include "app/engine/secret_service.h"

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>
#include <vector>

namespace {

using namespace nexus::app;
using namespace nexus::app::test;
namespace ci = nexus::core::interface;
namespace fs = std::filesystem;

// An opaque, solid red 8x8 PNG.
const std::vector<std::uint8_t> kRed = {
    137, 80, 78, 71, 13, 10, 26, 10, 0, 0, 0, 13, 73, 72, 68, 82, 0, 0, 0, 8, 0, 0, 0, 8, 8, 2, 0, 0, 0,
    75, 109, 41, 220, 0, 0, 0, 18, 73, 68, 65, 84, 120, 156, 99, 248, 207, 192, 128, 21, 97, 23, 29, 180,
    18, 0, 40, 255, 63, 193, 110, 236, 223, 97, 0, 0, 0, 0, 73, 69, 78, 68, 174, 66, 96, 130};
// The start of it in base64, as a harness is given it.
constexpr const char* kRedSent = "iVBORw0KGgo";

void run(const char* root) {
    Scratch state("nexus-prompt-files");
    write_roster_fixtures(state.path,
        R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true}]})");
    const fs::path work = state.path / "work" / "alpha";
    fs::create_directories(work);
    std::vector<std::string> given;     // what the AI was given, a line each
    PerSessionMockHost host([&](const std::string&, std::string_view line) -> std::vector<std::string> {
        if (line.find("\"type\":\"user\"") != line.npos) given.emplace_back(line);
        return {};
    });
    bus::ManualClock clock;
    engine::EngineConfig config;
    config.state_dir = state.path.string();
    config.game_dir = root;
    config.repo_root = root;
    config.day1_bridge_nova_clis = false;
    config.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b9c1";
    config.clock_override = &clock;
    config.driver_process_host_override = &host;
    config.local_roster_window = true;
    config.async_jobs_manual_executor = true;
    config.window_painter = window_prax::make_prax_painter();
    engine::UnifiedServerEngine server(config);
    require(server.open().ok(), "open the fixture server");
    Desktop desktop(server, config);
    const auto alpha = desktop.tab("alpha");
    desktop.select(alpha);
    desktop.pump(2);
    const auto draft = [&]() -> window::DraftState& { return desktop.shell().draft_for_session(alpha.session_id); };
    const auto input = [&](ci::InputKind kind, const std::string& text, std::uint32_t key = 0) {
        ci::Input in;
        in.kind = kind;
        in.text = text;
        in.key_sym = key;
        desktop.window().route_input(in);
        desktop.pump(2);
    };
    // A picture is decoded off the frame's thread: frames are drawn until it shows, at most some thousands.
    const auto red = [&] {
        std::vector<std::uint8_t> rgba;
        require(desktop.window().render_surface_rgba("scripts/sprint/dashboard.star", "build_sprint_dashboard", "", 1000,
                                                      1000, 780, rgba, 1.0f, nullptr, true).ok(), "a frame");
        std::size_t n = 0;
        for (std::size_t i = 0; i + 3 < rgba.size(); i += 4) n += rgba[i] > 250 && rgba[i + 1] < 5 && rgba[i + 2] < 5 ? 1 : 0;
        return n;
    };
    const auto send = [&] {
        const auto before = given.size();
        input(ci::InputKind::key_down, {}, 13);     // held
        input(ci::InputKind::key_down, {}, 13);     // and sent
        if (given.size() != before) return;
        require(desktop.pump_until([&] { return server.running_async_job_count() == 1; }), "the server places the file");
        require(server.async_jobs().run_next_manual_work(), "placed");
        require(server.drain_async_completions() == 1, "and answered");
        require(desktop.pump_until([&] { return given.size() > before; }), "the AI is given the message");
    };

    // A paste, by its length and its words.
    const auto paste = [&](const std::string& text, const std::string& want, const char* what) {
        draft() = window::DraftState{};
        desktop.pump(2);
        input(ci::InputKind::paste, text);
        require(draft().text == want, (std::string(what) + ": " + std::to_string(draft().text.size()) + " bytes").c_str());
    };
    paste("> already quoted", "> already quoted", "text that is a quote stays as it is");
    paste("Blue moon", "> Blue moon\n\n", "words are a quote");
    const std::string below = ">" + std::string(4094, 'a');
    paste(below, below, "4,095 bytes are text");
    require(draft().quoted_images.empty(), "and no file");
    const std::string pasted(4096, 'a');
    paste(pasted, "", "4,096 bytes are a file");
    require(draft().quoted_images.size() == 1 && draft().quoted_images[0].path == "pasted.txt", "by its name");

    // Text dropped on the window is a paste into the prompt, which has the keyboard from then on (v1.0.80 src/main.cpp
    // droppedText): the same file, the same quote, and nothing of it in the find bar, whose field had it.
    const auto drop = [&](const std::string& text, std::uint64_t image = 0) {
        draft() = window::DraftState{};
        desktop.shell().transcript_control().open_find();
        desktop.pump(2);
        ci::Input in;
        in.kind = ci::InputKind::drop;
        in.text = text;
        in.image_bytes = image;
        desktop.window().route_input(in);
        desktop.pump(2);
        require(desktop.shell().transcript_control().query.empty(), "nothing goes into the find bar");
    };
    drop("Blue moon");
    require(draft().text == "> Blue moon\n\n", ("dropped words are a quote: " + draft().text).c_str());
    drop("Blue moon", 8);
    require(draft().text == "> Blue moon\n\n" && draft().quoted_images.empty(), "beside a picture too");
    drop(std::string(40000, 'a'));
    require(draft().text.empty() && draft().quoted_images.size() == 1 && draft().quoted_images[0].path == "pasted.txt" &&
                window::quoted_bytes(draft().quoted_images[0]).size() == 40000, "a long text is a file, whole");
    input(ci::InputKind::text, "typed on");
    require(draft().text == "typed on", "and the prompt has the keyboard");
    paste(pasted, "", "and so is one pasted");

    // Sent with words: the file is in the AI's incoming/, named ahead of them.
    input(ci::InputKind::text, "read this");
    send();
    require(draft().quoted_images.empty() && draft().text.empty() && draft().held_text.empty(), "it left the prompt");
    require(std::distance(fs::directory_iterator(work / "incoming"), fs::directory_iterator{}) == 1, "one folder");
    const fs::path folder = fs::directory_iterator(work / "incoming")->path();
    std::ifstream file(folder / "pasted.txt", std::ios::binary);
    require(std::string(std::istreambuf_iterator<char>(file), {}) == pasted, "it holds the paste, byte for byte");
    require(given.back().find("incoming/" + folder.filename().string() + "/pasted.txt\\nread this") != std::string::npos,
            "and the AI is told where");
    require(given.back().find("\"type\":\"image\"") == std::string::npos, "it is no image");
    enqueue_completion(host, "alpha", "Done.", "Done.");
    desktop.pump();

    // A picture quoted from a reply.
    const std::size_t none = red();
    window::QuotedImageRef kite;
    kite.path = "/out/kite.png";
    kite.original_bytes = kRed;
    kite.header = window::inspect_image_header(kRed);
    draft().quoted_images.push_back(kite);
    std::size_t shown = 0;
    for (int i = 0; i < 5000 && shown <= none; ++i) shown = red();
    require(shown > none + 500, "it stands over the prompt before it is sent");
    input(ci::InputKind::text, "What color is it?");
    send();
    const auto& line = given.back();
    require(line.find("/kite.png\\nWhat color is it?") != std::string::npos, "the message names its place");
    require(line.find("\"type\":\"image\"") != std::string::npos && line.find(kRedSent) != std::string::npos,
            "and the AI is given the picture itself");
    require(draft().quoted_images.empty(), "and it left the prompt");
    enqueue_completion(host, "alpha", "Red.", "Red.");
    desktop.pump();

    // A file pasted from the desktop: listed on the press, read off the frame, and sent with the words.
    std::ofstream(state.path / "notes.txt", std::ios::binary) << "the notes";
    ci::Input files;
    files.kind = ci::InputKind::paste;
    files.files = {(state.path / "notes.txt").string()};
    files.text = files.files[0];
    desktop.window().route_input(files);
    require(draft().quoted_images.size() == 1 && draft().quoted_images[0].file_state == window::QuotedFileState::Loading &&
                draft().text.empty(), "a pasted file is listed at once, and its path is not typed");
    desktop.window().finish_prompt_files({});
    desktop.pump(2);
    require(window::ready_image(draft().quoted_images[0]), "it is read");
    input(ci::InputKind::text, "And these?");
    send();
    require(given.back().find("/notes.txt\\nAnd these?") != std::string::npos, given.back().c_str());
    require(draft().quoted_images.empty(), "and the file went with them");
}

// Two consecutive version swaps, using the same wire format. The first waits for a file read and a card.
// The second falls between Enter and the first upload round trip. Only the last window can finish the send.
void update_while_pasting(const char* root) {
    Scratch state("nexus-update-paste");
    write_roster_fixtures(state.path,
        R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true},{"name":"beta","accounts":["fixture"],"admin":true}]})");
    const auto work = state.path / "work" / "alpha";
    fs::create_directories(work);
    fs::create_directories(state.path / "work" / "beta");
    const auto source = state.path / "minutes.txt";
    const std::string contents = "notes from the first window";
    write_fixture(source, contents);
    const std::string question = "Read the minutes", other = "What if we";
    std::vector<std::string> wires, answers;
    PerSessionMockHost host([&](const std::string& seat, std::string_view line) -> std::vector<std::string> {
        if (line.find("\"type\":\"user\"") != line.npos) wires.emplace_back(seat + ":" + std::string(line));
        return {};
    });
    bus::ManualClock clock;
    clock.advance(1'700'000'000'000ULL);
    engine::EngineConfig cfg;
    cfg.state_dir = state.path.string();
    cfg.game_dir = cfg.repo_root = root;
    cfg.day1_bridge_nova_clis = false;
    cfg.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b9c1";
    cfg.clock_override = &clock;
    cfg.driver_process_host_override = &host;
    cfg.local_roster_window = true;
    cfg.async_jobs_manual_executor = true;
    cfg.window_painter = window_prax::make_prax_painter();
    auto server = std::make_unique<engine::UnifiedServerEngine>(cfg);
    require(server->open().ok(), "open before update");
    auto desk = std::make_unique<Desktop>(*server, cfg);
    const auto a = desk->tab("alpha").session_id, b = desk->tab("beta").session_id;
    const auto type = [&](const std::string& words) {
        ci::Input in;
        in.kind = ci::InputKind::text;
        in.text = words;
        desk->window().route_input(in);
    };
    desk->select(desk->tab("beta"));
    type(other);
    desk->select(desk->tab("alpha"));
    type(question);
    ci::Input paste;
    paste.kind = ci::InputKind::paste;
    paste.files = {source.string()};
    paste.text = source.string();
    desk->window().route_input(paste);
    const auto hold = desk->window().take_update_hold();
    require(hold && hold->name == ci::kWindowHoldsChannel && hold->payload == std::vector<std::uint8_t>{1},
            "the loading paste holds the update");
    require(server->secrets()->ask(a, "fixture", "oauth-token", "test card", [&](const signin::SecretReply& reply) {
        answers.push_back(reply.reason);
    }).empty(), "ask on alpha");
    desk->pump();
    require(desk->window().card_takes_keys(), "card blocks drain");
    type("synthetic-card-input");
    require(desk->shell().secret_dialog().card().pill.secret_bytes == "synthetic-card-input", "card took its keys");
    desk->window().finish_prompt_files({});
    desk->pump();
    require(!desk->window().holds_an_update() && desk->window().card_takes_keys() && !desk->window().take_update_hold(),
            "finishing the file does not release the card's hold");
    ci::Input key;
    key.kind = ci::InputKind::key_down;
    key.key_sym = 27;
    desk->window().route_input(key);
    desk->pump();
    const auto release = desk->window().take_update_hold();
    require(answers == std::vector<std::string>{"cancelled"} && !desk->window().card_takes_keys() &&
                release && release->payload == std::vector<std::uint8_t>{0}, "Escape releases the update once");
    fs::remove(source); // Later windows have only what the first one read.
    const auto update = [&] {
        std::vector<std::uint8_t> window_blob, server_blob;
        const auto drain = server->drain_for_upgrade(server_blob);
        if (!drain.ok()) throw std::runtime_error("update drain: " + drain.what);
        require(desk->window().save_handover(window_blob).ok(), "window drains after server");
        desk.reset();
        server->close();
        server.reset();
        cfg.window_painter = window_prax::make_prax_painter();
        server = std::make_unique<engine::UnifiedServerEngine>(cfg);
        require(server->open(true).ok() && server->restore_handover(server_blob).ok(), "server takes over");
        desk = std::make_unique<Desktop>(*server, cfg, &window_blob);
        require(desk->tab("alpha").session_id == a && desk->tab("beta").session_id == b &&
                    desk->selected_session() == a, "both tabs return with alpha selected");
        require(desk->shell().draft_for_session(b).text == other && wires.empty(), "beta keeps its unfinished draft");
        const auto& chips = desk->shell().draft_for_session(a).quoted_images;
        require(chips.size() == 1 && chips.front().path == "minutes.txt", "one file still attached");
        const auto& bytes = window::quoted_bytes(chips.front());
        require(std::string(bytes.begin(), bytes.end()) == contents, "the pasted bytes survived");
    };
    update();
    require(desk->shell().draft_for_session(a).text == question, "only the prompt's words returned");
    key.key_sym = 13;
    send_with_enter(desk->window(), key);
    require(!desk->shell().pressed_for_session(a).empty() && desk->shell().draft_for_session(a).quoted_images.empty(),
            "Enter began the upload");
    update();
    require(desk->shell().draft_for_session(a).held_text == question, "the unsent words are held again");
    desk->window().route_input(key);
    require(desk->pump_until([&] { return server->running_async_job_count() == 1; }), "one file placement");
    require(server->async_jobs().run_next_manual_work() && server->drain_async_completions() == 1, "placed");
    require(desk->pump_until([&] { return !wires.empty(); }), "the AI heard the question");
    enqueue_completion(host, "alpha", "Done.", "Done.");
    desk->pump();
    require(wires.size() == 1 && wires.front().find("alpha:") == 0 &&
                wires.front().find("/minutes.txt\\n" + question) != std::string::npos &&
                wires.front().find(question) == wires.front().rfind(question), "one copy reached alpha");
    const auto incoming = work / "incoming";
    require(std::distance(fs::directory_iterator(incoming), fs::directory_iterator{}) == 1, "one destination folder");
    std::ifstream placed(fs::directory_iterator(incoming)->path() / "minutes.txt", std::ios::binary);
    require(std::string(std::istreambuf_iterator<char>(placed), {}) == contents, "the AI has the original bytes");
    require(desk->shell().draft_for_session(b).text == other && answers.size() == 1, "beta and card stay separate");
}

}  // namespace

int main(int argc, char** argv) {
    try {
        require(argc == 2, "expected the source root");
        run(argv[1]);
        update_while_pasting(argv[1]);
    } catch (const std::exception& error) {
        std::cerr << "desktop prompt files: " << error.what() << '\n';
        return 1;
    }
    std::cout << "desktop prompt files: all passed\n";
    return 0;
}
