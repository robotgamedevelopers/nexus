// PasteJoin's order for one paste or drop (v1.0.80 src/paste_read.h): files, then an image, then text.
// A failed read attaches nothing. The draft checks use made-up bytes only.
// A file stays a loading chip until finish_prompt_files(at), and that time is the test's argument.
#include "app/engine/prompt_file.h"
#include "app/engine/engine.h"
#include "app/engine/window_actions.h"
#include "app/engine/window_clip.h"
#include "app/engine/window_facts_reader.h"
#include "core/window/window.h"

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#if !defined(_WIN32)
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace {

int failures = 0;

#define CHECK(cond)                                                                                 \
    do {                                                                                            \
        if (!(cond)) {                                                                              \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond);         \
            ++failures;                                                                             \
        }                                                                                           \
    } while (0)

using nexus::app::engine::PromptFileStep;
using nexus::app::engine::prompt_file_step;
namespace ci = nexus::core::interface;
namespace cp = nexus::core::platform;
namespace ae = nexus::app::engine;
namespace fs = std::filesystem;

void files_then_image_then_text() {
    CHECK(prompt_file_step(false, true, true, true) == PromptFileStep::Files);
    CHECK(prompt_file_step(false, true, false, true) == PromptFileStep::Files);
    CHECK(prompt_file_step(false, false, true, true) == PromptFileStep::Image);
    CHECK(prompt_file_step(false, false, true, false) == PromptFileStep::Image);
    CHECK(prompt_file_step(false, false, false, true) == PromptFileStep::Text);
    CHECK(prompt_file_step(true, true, true, true) == PromptFileStep::Failed);
    CHECK(prompt_file_step(true, false, false, false) == PromptFileStep::Failed);
    CHECK(prompt_file_step(false, false, false, false) == PromptFileStep::Nothing);
}

std::string bytes_of(const std::vector<std::uint8_t>& bytes) {
    return std::string(bytes.begin(), bytes.end());
}

const std::vector<std::uint8_t>& chip_bytes(const nexus::app::window::QuotedImageRef& image) {
    return nexus::app::window::quoted_bytes(image);
}

std::string file_bytes(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

// v1.0.80 ui_text clipboard_size, for a directory and for a file over 32 MiB.
constexpr const char kSizeSentence[] = "Paste individual files up to 32 MiB each.";
// v1.0.80 src/frame_host.cpp, a send while an upload is in flight.
constexpr const char kUploadingSentence[] = "An attachment is uploading. Send this bubble when it finishes.";
constexpr const char kImageSentence[] = "The clipboard image could not be read within the 32 MiB limit.";
constexpr std::uintmax_t kOverAttachmentCap = 32ull * 1024ull * 1024ull + 1ull;

// v1.0.80 clipboard_file_failed plus the readPath suffix. {file} is the file's name.
std::string could_not_read(std::string_view name) {
    return "Could not read " + std::string(name) +
           " from the clipboard. Check that it is still there and readable, and paste it again.";
}

const nexus::app::window::QuotedImageRef* find_chip(
    const std::vector<nexus::app::window::QuotedImageRef>& chips, std::string_view name) {
    for (const auto& chip : chips)
        if (chip.path == name) return &chip;
    return nullptr;
}

bool write_file(const fs::path& path, std::string_view bytes) {
    std::ofstream out(path, std::ios::binary);
    out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    return static_cast<bool>(out);
}

bool make_too_large(const fs::path& path) {
    if (!write_file(path, "x")) return false;
    std::error_code ec;
    fs::resize_file(path, kOverAttachmentCap, ec);
    return !ec && fs::file_size(path, ec) == kOverAttachmentCap && !ec;
}

// The frame clock the new tests hold. Not Clock::now.
ae::AnimationClock::Clock::time_point g_at{};

ae::AnimationClock::Clock::time_point held_frame_time(std::uint64_t) { return g_at; }

double seconds_of(ae::AnimationClock::Clock::time_point at) {
    return std::chrono::duration<double>(at.time_since_epoch()).count();
}

void arm(ae::EngineConfig& config, const char* repo_root, ae::AnimationClock::Clock::time_point at) {
    g_at = at;
    config.repo_root = repo_root;
    config.frame_time_override = held_frame_time;
    config.window_sound_thread = false;
}

struct TempDir {
    fs::path path;
    explicit TempDir(const char* leaf) : path(fs::temp_directory_path() / leaf) {
        std::error_code ec;
        fs::remove_all(path, ec);
        fs::create_directories(path, ec);
        if (ec) path.clear();
    }
    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;
    ~TempDir() {
        if (path.empty()) return;
        std::error_code ec;
        fs::remove_all(path, ec);
    }
};

bool open_prompt(ae::UnifiedWindowEngine& engine) {
    if (!engine.open().ok()) {
        std::fprintf(stderr, "prompt file: engine did not open\n");
        ++failures;
        return false;
    }
    auto& shell = engine.shell();
    nexus::app::window::TabState tab;
    tab.tab_id = 2;
    tab.session_id = 101;
    tab.title = "Fixture AI";
    if (!shell.open_tab(tab).is_ok() || !shell.select_tab(2, seconds_of(g_at)).is_ok()) {
        std::fprintf(stderr, "prompt file: AI tab did not open\n");
        ++failures;
        return false;
    }
    std::vector<std::uint8_t> rgba;
    nexus::core::window::TextCaret caret{};
    const auto painted = engine.render_surface_rgba("scripts/sprint/dashboard.star", "build_sprint_dashboard", "",
                                                     1, 640, 400, rgba, 1.0f, &caret, true);
    if (!painted.ok()) {
        std::fprintf(stderr, "prompt file: render: %s\n", painted.what.c_str());
        ++failures;
        return false;
    }
    if (shell.focused_composer_session() != 101) {
        std::fprintf(stderr, "prompt file: focused %llu\n",
                     static_cast<unsigned long long>(shell.focused_composer_session()));
        ++failures;
        return false;
    }
    return true;
}

// One frame, as the window draws them.
void frame(ae::UnifiedWindowEngine& engine) {
    std::vector<std::uint8_t> rgba;
    nexus::core::window::TextCaret caret{};
    CHECK(engine.render_surface_rgba("scripts/sprint/dashboard.star", "build_sprint_dashboard", "", 2, 640, 400, rgba, 1.0f,
                                     &caret, true).ok());
}

ci::Input file_drop(std::vector<std::string> files) {
    ci::Input input{};
    input.kind = ci::InputKind::drop;
    input.files = std::move(files);
    input.text = "NOT-INSERTED";
    return input;
}


void draft_takes_a_file(const char* repo_root) {
    const auto file_read_at = ae::AnimationClock::Clock::time_point{} + std::chrono::seconds(1);
    ae::EngineConfig config;
    arm(config, repo_root, file_read_at);
    ae::UnifiedWindowEngine engine(config);
    if (!engine.open().ok()) {
        std::fprintf(stderr, "prompt file: engine did not open\n");
        ++failures;
        return;
    }
    auto& shell = engine.shell();
    nexus::app::window::TabState tab;
    tab.tab_id = 2;
    tab.session_id = 101;
    tab.title = "Fixture AI";
    if (!shell.open_tab(tab).is_ok() || !shell.select_tab(2, 0.0).is_ok()) {
        std::fprintf(stderr, "prompt file: AI tab did not open\n");
        ++failures;
        return;
    }
    CHECK(shell.focused_composer_session() == 0);
    CHECK(engine.shown_session() == 101);

    const fs::path dir = fs::temp_directory_path() / "nexus-prompt-file";
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir, ec);
    const fs::path good = dir / "nexus-pf-good.txt";
    const fs::path missing = dir / "nexus-pf-missing.txt";
    const fs::path absent = dir / "missing-notes.txt";
    {
        std::ofstream out(good, std::ios::binary);
        out << "tiny-file";
        CHECK(out.good());
    }
    fs::remove(missing, ec);
    fs::remove(absent, ec);

    ci::Input nowhere{};
    nowhere.kind = ci::InputKind::drop;
    nowhere.files = {absent.string()};
    nowhere.text = "NOT-INSERTED";
    engine.take_clipboard(nowhere, cp::Handle{});
    CHECK(shell.focused_composer_session() == 0);
    CHECK(engine.shown_session() == 101);
    // Listed at once, still empty: the missing file is read when finish_prompt_files runs.
    const auto* unfocused_chip = find_chip(shell.draft_for_session(101).quoted_images, "missing-notes.txt");
    CHECK(unfocused_chip != nullptr && unfocused_chip->original_bytes.empty());
    CHECK(shell.draft_for_session(101).text.empty());
    CHECK(shell.problem_lines().of(101).empty());

    std::vector<std::uint8_t> rgba;
    nexus::core::window::TextCaret caret{};
    const auto painted = engine.render_surface_rgba("scripts/sprint/dashboard.star", "build_sprint_dashboard", "",
                                                     1, 640, 400, rgba, 1.0f, &caret, true);
    if (!painted.ok()) {
        std::fprintf(stderr, "prompt file: render: %s\n", painted.what.c_str());
        ++failures;
        fs::remove_all(dir, ec);
        return;
    }
    if (shell.focused_composer_session() != 101) {
        std::fprintf(stderr, "prompt file: focused %llu\n",
                     static_cast<unsigned long long>(shell.focused_composer_session()));
        ++failures;
        fs::remove_all(dir, ec);
        return;
    }

    auto& draft = shell.draft_for_session(101);
    draft.text = "keep";
    draft.caret = draft.selection_anchor = draft.text.size();
    draft.quoted_images.clear();
    ci::Input dropped{};
    dropped.kind = ci::InputKind::drop;
    dropped.files = {good.string(), missing.string()};
    dropped.text = "NOT-INSERTED";
    engine.route_input(dropped);
    // The good file attaches when the off-loop read is finished, not before.
    engine.finish_prompt_files(file_read_at);
    CHECK(draft.text == "keep");
    const auto* dropped_good = find_chip(draft.quoted_images, "nexus-pf-good.txt");
    CHECK(dropped_good != nullptr && bytes_of(chip_bytes(*dropped_good)) == "tiny-file");
    const auto* dropped_missing = find_chip(draft.quoted_images, "nexus-pf-missing.txt");
    CHECK(dropped_missing != nullptr && dropped_missing->original_bytes.empty());
    CHECK(fs::exists(good));
    CHECK(file_bytes(good) == "tiny-file");
    CHECK(dropped_missing != nullptr && dropped_missing->file_error == could_not_read("nexus-pf-missing.txt"));
    // Its reason stands above the prompt, by the chip, and nowhere else (v1.0.80 src/view.cpp attachmentStrip).
    CHECK(shell.problem_lines().of(101).empty());

    draft.text = "stay";
    draft.caret = draft.selection_anchor = draft.text.size();
    draft.quoted_images.clear();
    ci::Input pasted{};
    pasted.kind = ci::InputKind::paste;
    pasted.files = {good.string()};
    pasted.text = "ALSO-TEXT";
    engine.route_input(pasted);
    engine.finish_prompt_files(file_read_at);
    CHECK(draft.text == "stay");
    CHECK(draft.quoted_images.size() == 1);
    if (draft.quoted_images.size() == 1) {
        CHECK(draft.quoted_images[0].path == "nexus-pf-good.txt");
        CHECK(bytes_of(chip_bytes(draft.quoted_images[0])) == "tiny-file");
    }
    CHECK(fs::exists(good));
    CHECK(file_bytes(good) == "tiny-file");

#if !defined(_WIN32)
    std::string pattern = (dir / "nexus-paste-XXXXXX").string();
    const int fd = ::mkstemp(pattern.data());
    CHECK(fd >= 0);
    if (fd >= 0) {
        const char raw[] = "made-up-png";
        CHECK(::write(fd, raw, sizeof raw - 1) == static_cast<ssize_t>(sizeof raw - 1));
        CHECK(::lseek(fd, 0, SEEK_SET) == 0);
        CHECK(::unlink(pattern.c_str()) == 0);
        draft.text = "pic";
        draft.caret = draft.selection_anchor = draft.text.size();
        draft.quoted_images.clear();
        ci::Input image{};
        image.kind = ci::InputKind::paste;
        image.image_bytes = sizeof raw - 1;
        image.text = "ALSO-TEXT";
        engine.take_clipboard(image, cp::Handle(static_cast<cp::native_handle>(fd)));
        CHECK(draft.text == "pic");
        CHECK(draft.quoted_images.size() == 1);
        if (draft.quoted_images.size() == 1) {
            CHECK(draft.quoted_images[0].path == "pasted-image.png");
            CHECK(draft.quoted_images[0].original_bytes.empty());
        }
        // The handle stays open until the read, off this call, finishes.
        CHECK(::fcntl(fd, F_GETFD) >= 0);
        engine.finish_prompt_files(file_read_at);
        CHECK(draft.quoted_images.size() == 1);
        if (draft.quoted_images.size() == 1) {
            CHECK(draft.quoted_images[0].path == "pasted-image.png");
            CHECK(draft.quoted_images[0].original_bytes.empty());
        }
        CHECK(!draft.quoted_images.empty() && draft.quoted_images[0].file_error == kImageSentence);
        CHECK(shell.problem_lines().of(101).empty());
        CHECK(::fcntl(fd, F_GETFD) < 0);

        std::string png_pattern = (dir / "nexus-png-XXXXXX").string();
        const int png_fd = ::mkstemp(png_pattern.data());
        CHECK(png_fd >= 0);
        if (png_fd >= 0) {
            const unsigned char png[] = {0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A, 'o', 'k'};
            CHECK(::write(png_fd, png, sizeof png) == static_cast<ssize_t>(sizeof png));
            CHECK(::lseek(png_fd, 0, SEEK_SET) == 0);
            CHECK(::unlink(png_pattern.c_str()) == 0);
            draft.quoted_images.clear();
            ci::Input png_in{};
            png_in.kind = ci::InputKind::paste;
            png_in.image_bytes = sizeof png;
            engine.take_clipboard(png_in, cp::Handle(static_cast<cp::native_handle>(png_fd)));
            CHECK(draft.quoted_images.size() == 1);
            if (!draft.quoted_images.empty()) CHECK(draft.quoted_images[0].original_bytes.empty());
            engine.finish_prompt_files(file_read_at);
            CHECK(draft.quoted_images.size() == 1);
            if (!draft.quoted_images.empty()) {
                CHECK(draft.quoted_images[0].path == "pasted-image.png");
                CHECK(chip_bytes(draft.quoted_images[0]) == std::vector<std::uint8_t>(png, png + sizeof png));
            }
            CHECK(::fcntl(png_fd, F_GETFD) < 0);
        }
    }
#endif

    draft.text = "stay";
    draft.caret = draft.selection_anchor = draft.text.size();
    draft.quoted_images.clear();
    ci::Input failed{};
    failed.kind = ci::InputKind::paste;
    failed.read_failed = true;
    failed.files = {good.string()};
    failed.text = "ALSO-TEXT";
    engine.route_input(failed);
    CHECK(draft.text == "stay");
    CHECK(draft.quoted_images.empty());
    CHECK(shell.problem_lines().of(101) == "Could not read the clipboard.");
    CHECK(fs::exists(good));

    fs::remove_all(dir, ec);
}

// Two files, both still loading (empty) until finish_prompt_files(at).
void two_files_attach_at_finish(const char* repo_root, ae::AnimationClock::Clock::time_point at) {
    TempDir tmp("nexus-pf-two");
    CHECK(!tmp.path.empty());
    if (tmp.path.empty()) return;
    const fs::path one = tmp.path / "nexus-pf-one.txt";
    const fs::path two = tmp.path / "nexus-pf-two.txt";
    CHECK(write_file(one, "alpha"));
    CHECK(write_file(two, "beta"));

    ae::EngineConfig config;
    arm(config, repo_root, at);
    ae::UnifiedWindowEngine engine(config);
    if (!open_prompt(engine)) return;
    auto& shell = engine.shell();
    auto& draft = shell.draft_for_session(101);
    draft.text = "keep";
    draft.caret = draft.selection_anchor = draft.text.size();

    engine.route_input(file_drop({one.string(), two.string()}));
    CHECK(draft.text == "keep");
    const auto* first = find_chip(draft.quoted_images, "nexus-pf-one.txt");
    const auto* second = find_chip(draft.quoted_images, "nexus-pf-two.txt");
    CHECK(first != nullptr && first->original_bytes.empty());
    CHECK(second != nullptr && second->original_bytes.empty());
    CHECK(shell.problem_lines().of(101).empty());

    engine.finish_prompt_files(at);
    first = find_chip(draft.quoted_images, "nexus-pf-one.txt");
    second = find_chip(draft.quoted_images, "nexus-pf-two.txt");
    CHECK(first != nullptr && bytes_of(chip_bytes(*first)) == "alpha");
    CHECK(second != nullptr && bytes_of(chip_bytes(*second)) == "beta");
    CHECK(draft.quoted_images.size() == 2);
    CHECK(draft.text == "keep");
    CHECK(shell.problem_lines().of(101).empty());
    CHECK(fs::exists(one) && file_bytes(one) == "alpha");
    CHECK(fs::exists(two) && file_bytes(two) == "beta");
}

// One gone, one over 32 MiB, one good. The good one attaches. The others stay, with v1's sentences.
void gone_too_large_and_one_good(const char* repo_root, ae::AnimationClock::Clock::time_point at) {
    TempDir tmp("nexus-pf-mix");
    CHECK(!tmp.path.empty());
    if (tmp.path.empty()) return;
    const fs::path gone = tmp.path / "nexus-pf-gone.txt";
    const fs::path big = tmp.path / "nexus-pf-big.bin";
    const fs::path good = tmp.path / "nexus-pf-good.txt";
    std::error_code ec;
    fs::remove(gone, ec);
    CHECK(make_too_large(big));
    CHECK(write_file(good, "good-bytes"));

    ae::EngineConfig config;
    arm(config, repo_root, at);
    ae::UnifiedWindowEngine engine(config);
    if (!open_prompt(engine)) return;
    auto& shell = engine.shell();
    auto& draft = shell.draft_for_session(101);
    draft.text = "keep";
    draft.caret = draft.selection_anchor = draft.text.size();

    engine.route_input(file_drop({gone.string(), big.string(), good.string()}));
    CHECK(draft.text == "keep");
    CHECK(find_chip(draft.quoted_images, "nexus-pf-good.txt") != nullptr &&
          find_chip(draft.quoted_images, "nexus-pf-good.txt")->original_bytes.empty());
    CHECK(find_chip(draft.quoted_images, "nexus-pf-big.bin") != nullptr &&
          find_chip(draft.quoted_images, "nexus-pf-big.bin")->original_bytes.empty());
    CHECK(find_chip(draft.quoted_images, "nexus-pf-gone.txt") != nullptr &&
          find_chip(draft.quoted_images, "nexus-pf-gone.txt")->original_bytes.empty());
    CHECK(shell.problem_lines().of(101).empty());

    engine.finish_prompt_files(at);
    const auto* good_chip = find_chip(draft.quoted_images, "nexus-pf-good.txt");
    const auto* big_chip = find_chip(draft.quoted_images, "nexus-pf-big.bin");
    const auto* gone_chip = find_chip(draft.quoted_images, "nexus-pf-gone.txt");
    CHECK(good_chip != nullptr && bytes_of(chip_bytes(*good_chip)) == "good-bytes");
    CHECK(big_chip != nullptr && big_chip->original_bytes.empty());
    CHECK(gone_chip != nullptr && gone_chip->original_bytes.empty());
    CHECK(big_chip != nullptr && big_chip->file_error == kSizeSentence);
    CHECK(gone_chip != nullptr && gone_chip->file_error == could_not_read("nexus-pf-gone.txt"));
    CHECK(shell.problem_lines().of(101).empty());
    CHECK(draft.text == "keep");
    CHECK(fs::exists(good) && file_bytes(good) == "good-bytes");
    CHECK(!fs::exists(gone));
}

void directory_is_refused(const char* repo_root, ae::AnimationClock::Clock::time_point at) {
    TempDir tmp("nexus-pf-directory");
    CHECK(!tmp.path.empty());
    if (tmp.path.empty()) return;
    const fs::path dir = tmp.path / "nexus-pf-dir";
    std::error_code ec;
    fs::create_directory(dir, ec);
    CHECK(!ec && fs::is_directory(dir));

    ae::EngineConfig config;
    arm(config, repo_root, at);
    ae::UnifiedWindowEngine engine(config);
    if (!open_prompt(engine)) return;
    auto& shell = engine.shell();
    auto& draft = shell.draft_for_session(101);
    draft.text = "keep";
    draft.caret = draft.selection_anchor = draft.text.size();

    engine.route_input(file_drop({dir.string()}));
    const auto* chip = find_chip(draft.quoted_images, "nexus-pf-dir");
    CHECK(chip != nullptr && chip->original_bytes.empty());
    CHECK(shell.problem_lines().of(101).empty());
    CHECK(draft.text == "keep");

    engine.finish_prompt_files(at);
    chip = find_chip(draft.quoted_images, "nexus-pf-dir");
    CHECK(chip != nullptr && chip->original_bytes.empty());
    CHECK(chip != nullptr && chip->file_error == kSizeSentence);
    CHECK(shell.problem_lines().of(101).empty());
    CHECK(draft.quoted_images.size() == 1);
    CHECK(fs::is_directory(dir));
}

// Command-Enter. A chip still loading stays with the text. v1 refuses a send only while an upload is in flight.
void send_while_loading_is_refused(const char* repo_root, ae::AnimationClock::Clock::time_point at) {
    TempDir tmp("nexus-pf-send");
    CHECK(!tmp.path.empty());
    if (tmp.path.empty()) return;
    const fs::path loading = tmp.path / "nexus-pf-loading.txt";
    const fs::path dir = tmp.path / "nexus-pf-dir";
    CHECK(write_file(loading, "loading-bytes"));
    std::error_code ec;
    fs::create_directory(dir, ec);
    CHECK(!ec);

    ae::EngineConfig config;
    arm(config, repo_root, at);
    ae::UnifiedWindowEngine engine(config);
    if (!open_prompt(engine)) return;
    auto& shell = engine.shell();
    auto& draft = shell.draft_for_session(101);
    draft.text = "keep";
    draft.caret = draft.selection_anchor = draft.text.size();

    engine.route_input(file_drop({loading.string(), dir.string()}));
    CHECK(draft.text == "keep");
    CHECK(find_chip(draft.quoted_images, "nexus-pf-loading.txt") != nullptr &&
          find_chip(draft.quoted_images, "nexus-pf-loading.txt")->original_bytes.empty());
    CHECK(find_chip(draft.quoted_images, "nexus-pf-dir") != nullptr &&
          find_chip(draft.quoted_images, "nexus-pf-dir")->original_bytes.empty());
    CHECK(shell.problem_lines().of(101).empty());

    (void)engine.prompt_key("Command+Enter", seconds_of(at));
    // The words go without them; with no server here they are held again.
    const std::string said = shell.problem_lines().of(101);
    CHECK(said.find(kUploadingSentence) == std::string::npos);
    CHECK(said.find("has not loaded yet") == std::string::npos);
    CHECK(draft.text.empty() && draft.held_text == "keep");
    CHECK(draft.quoted_images.size() == 2);
    const auto* loading_chip = find_chip(draft.quoted_images, "nexus-pf-loading.txt");
    const auto* dir_chip = find_chip(draft.quoted_images, "nexus-pf-dir");
    CHECK(loading_chip != nullptr && loading_chip->original_bytes.empty());
    CHECK(dir_chip != nullptr && dir_chip->original_bytes.empty());
    CHECK(loading_chip != nullptr && loading_chip->file_state == nexus::app::window::QuotedFileState::Loading);
    CHECK(dir_chip != nullptr && dir_chip->file_state == nexus::app::window::QuotedFileState::Loading);
}


// While locked, a paste and a drop attach nothing (v1.0.80 src/frame_host.cpp route). Time is the argument.
void refuse_while_locked(const char* repo_root, ae::AnimationClock::Clock::time_point at, ci::InputKind kind) {
    ae::EngineConfig config;
    arm(config, repo_root, at);
    ae::UnifiedWindowEngine engine(config);
    if (!open_prompt(engine)) return;
    auto& shell = engine.shell();
    shell.client_lock() = nexus::app::window::ClientLock(60.0, true);
    CHECK(!shell.client_lock().draws_content());

    const TempDir tmp(kind == ci::InputKind::paste ? "nexus-pf-lock-paste" : "nexus-pf-lock-drop");
    if (tmp.path.empty()) {
        ++failures;
        return;
    }
    const fs::path good = tmp.path / "nexus-pf-lock.txt";
    CHECK(write_file(good, "locked-bytes"));
    auto& draft = shell.draft_for_session(101);
    draft.text = "keep";

    ci::Input input{};
    input.kind = kind;
    input.files = {good.string()};
    input.text = "NOT-INSERTED";
    engine.route_input(input);
    CHECK(draft.text == "keep");
    CHECK(draft.quoted_images.empty());
    CHECK(fs::exists(good));
}

void locked_paste_attaches_nothing(const char* repo_root, ae::AnimationClock::Clock::time_point at) {
    refuse_while_locked(repo_root, at, ci::InputKind::paste);
}

void locked_drop_attaches_nothing(const char* repo_root, ae::AnimationClock::Clock::time_point at) {
    refuse_while_locked(repo_root, at, ci::InputKind::drop);
}


// A paste keeps a PNG signature and refuses any other bytes. A drop of a picture that is not a file lists nothing.
void png_rule_and_a_dropped_picture(const char* repo_root, ae::AnimationClock::Clock::time_point at) {
    ae::EngineConfig config;
    arm(config, repo_root, at);
    ae::UnifiedWindowEngine engine(config);
    if (!open_prompt(engine)) return;
    auto& shell = engine.shell();
    auto& draft = shell.draft_for_session(101);

#if !defined(_WIN32)
    const fs::path dir = fs::temp_directory_path() / "nexus-pf-png-rule";
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir, ec);
    CHECK(!ec);

    auto paste_bytes = [&](const unsigned char* data, std::size_t n) {
        std::string pattern = (dir / "nexus-img-XXXXXX").string();
        const int fd = ::mkstemp(pattern.data());
        CHECK(fd >= 0);
        if (fd < 0) return;
        CHECK(::write(fd, data, n) == static_cast<ssize_t>(n));
        CHECK(::lseek(fd, 0, SEEK_SET) == 0);
        CHECK(::unlink(pattern.c_str()) == 0);
        draft.quoted_images.clear();
        ci::Input image{};
        image.kind = ci::InputKind::paste;
        image.image_bytes = n;
        engine.take_clipboard(image, cp::Handle(static_cast<cp::native_handle>(fd)));
        engine.finish_prompt_files(at);
    };

    const unsigned char raw[8] = {1, 2, 3, 4, 5, 6, 7, 8};
    paste_bytes(raw, sizeof raw);
    CHECK(draft.quoted_images.size() == 1);
    if (!draft.quoted_images.empty()) {
        CHECK(draft.quoted_images[0].path == "pasted-image.png");
        CHECK(draft.quoted_images[0].original_bytes.empty());
        CHECK(draft.quoted_images[0].file_state == nexus::app::window::QuotedFileState::Failed);
        CHECK(draft.quoted_images[0].file_error == kImageSentence);
    }
    CHECK(shell.problem_lines().of(101).empty());

    const unsigned char signature[8] = {0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A};
    paste_bytes(signature, sizeof signature);
    CHECK(draft.quoted_images.size() == 1);
    if (!draft.quoted_images.empty()) {
        CHECK(draft.quoted_images[0].path == "pasted-image.png");
        CHECK(draft.quoted_images[0].file_state == nexus::app::window::QuotedFileState::Ready);
        CHECK(chip_bytes(draft.quoted_images[0]) == std::vector<std::uint8_t>(signature, signature + sizeof signature));
    }
    fs::remove_all(dir, ec);
#endif

    draft.text.clear();
    draft.caret = draft.selection_anchor = 0;
    draft.quoted_images.clear();
    ci::Input picture{};
    picture.kind = ci::InputKind::drop;
    picture.image_bytes = 8;
    engine.route_input(picture);
    CHECK(draft.quoted_images.empty());
    CHECK(draft.text.empty());
}

// No size on the drop: nothing is reserved while the chips are only listed. The job stats, then takes the true size.
void unknown_size_is_reserved_by_the_job(const char* repo_root, ae::AnimationClock::Clock::time_point at) {
    TempDir tmp("nexus-pf-unknown");
    CHECK(!tmp.path.empty());
    if (tmp.path.empty()) return;
    std::vector<fs::path> paths;
    std::vector<std::string> names;
    for (int i = 0; i < 10; ++i) {
        const std::string name = "nexus-pf-n" + std::to_string(i) + ".txt";
        const fs::path path = tmp.path / name;
        const std::string body = "n" + std::to_string(i);
        CHECK(write_file(path, body));
        paths.push_back(path);
        names.push_back(name);
    }
    std::vector<std::string> listed;
    for (const auto& path : paths) listed.push_back(path.string());

    ae::EngineConfig config;
    arm(config, repo_root, at);
    ae::UnifiedWindowEngine engine(config);
    if (!open_prompt(engine)) return;
    auto& shell = engine.shell();
    auto& draft = shell.draft_for_session(101);
    draft.text = "keep";
    draft.caret = draft.selection_anchor = draft.text.size();

    engine.route_input(file_drop(listed));
    CHECK(draft.quoted_images.size() == 10);
    CHECK(shell.problem_lines().of(101).empty());
    for (const auto& name : names) {
        const auto* chip = find_chip(draft.quoted_images, name);
        CHECK(chip != nullptr && chip->original_bytes.empty());
        CHECK(chip != nullptr && chip->file_state == nexus::app::window::QuotedFileState::Loading);
        CHECK(chip != nullptr && chip->file_error.empty());
    }
    engine.finish_prompt_files(at);
    CHECK(draft.quoted_images.size() == 10);
    CHECK(shell.problem_lines().of(101).empty());
    for (int i = 0; i < 10; ++i) {
        const auto* chip = find_chip(draft.quoted_images, names[static_cast<std::size_t>(i)]);
        CHECK(chip != nullptr && chip->file_state == nexus::app::window::QuotedFileState::Ready);
        CHECK(chip != nullptr && bytes_of(chip_bytes(*chip)) == "n" + std::to_string(i));
        CHECK(file_bytes(paths[static_cast<std::size_t>(i)]) == "n" + std::to_string(i));
    }
    CHECK(draft.text == "keep");

    TempDir refused("nexus-pf-unknown-refuse");
    CHECK(!refused.path.empty());
    if (refused.path.empty()) return;
    const fs::path big = refused.path / "nexus-pf-big.bin";
    const fs::path dir = refused.path / "nexus-pf-dir";
    CHECK(make_too_large(big));
    std::error_code ec;
    fs::create_directory(dir, ec);
    CHECK(!ec && fs::is_directory(dir));

    ae::EngineConfig again;
    arm(again, repo_root, at);
    ae::UnifiedWindowEngine second(again);
    if (!open_prompt(second)) return;
    auto& shell2 = second.shell();
    auto& draft2 = shell2.draft_for_session(101);
    draft2.text = "keep";
    draft2.caret = draft2.selection_anchor = draft2.text.size();
    second.route_input(file_drop({big.string(), dir.string()}));
    CHECK(shell2.problem_lines().of(101).empty());
    CHECK(find_chip(draft2.quoted_images, "nexus-pf-big.bin") != nullptr &&
          find_chip(draft2.quoted_images, "nexus-pf-big.bin")->original_bytes.empty());
    CHECK(find_chip(draft2.quoted_images, "nexus-pf-dir") != nullptr &&
          find_chip(draft2.quoted_images, "nexus-pf-dir")->original_bytes.empty());
    second.finish_prompt_files(at);
    const auto* big_chip = find_chip(draft2.quoted_images, "nexus-pf-big.bin");
    const auto* dir_chip = find_chip(draft2.quoted_images, "nexus-pf-dir");
    CHECK(big_chip != nullptr && big_chip->original_bytes.empty());
    CHECK(dir_chip != nullptr && dir_chip->original_bytes.empty());
    CHECK(big_chip != nullptr && big_chip->file_state == nexus::app::window::QuotedFileState::Failed);
    CHECK(dir_chip != nullptr && dir_chip->file_state == nexus::app::window::QuotedFileState::Failed);
    CHECK(big_chip != nullptr && big_chip->file_error == kSizeSentence);
    CHECK(dir_chip != nullptr && dir_chip->file_error == kSizeSentence);
    CHECK(shell2.problem_lines().of(101).empty());
    CHECK(draft2.text == "keep");
    CHECK(fs::is_directory(dir));
    CHECK(fs::file_size(big) == kOverAttachmentCap);
    {
        std::ifstream in(big, std::ios::binary);
        char first = 0;
        in.read(&first, 1);
        CHECK(in && first == 'x');
    }
}

// A drop whose point lies on another tab attaches nothing on either draft.
void drop_on_another_tab_attaches_nothing(const char* repo_root, ae::AnimationClock::Clock::time_point at) {
    TempDir tmp("nexus-pf-other-tab");
    CHECK(!tmp.path.empty());
    if (tmp.path.empty()) return;
    const fs::path notes = tmp.path / "made-up-notes.txt";
    CHECK(write_file(notes, "pebble"));

    ae::EngineConfig config;
    arm(config, repo_root, at);
    ae::UnifiedWindowEngine engine(config);
    if (!open_prompt(engine)) return;
    auto& shell = engine.shell();
    if (auto* pebble = shell.tab_strip().find_tab_mut(2); pebble != nullptr) pebble->title = "Pebble";
    nexus::app::window::TabState quartz;
    quartz.tab_id = 3;
    quartz.session_id = 202;
    quartz.title = "Quartz";
    if (!shell.open_tab(quartz).is_ok() || !shell.select_tab(2, seconds_of(at)).is_ok()) {
        std::fprintf(stderr, "prompt file: Quartz tab did not open\n");
        ++failures;
        return;
    }
    CHECK(engine.shown_session() == 101);
    std::vector<std::uint8_t> rgba;
    nexus::core::window::TextCaret caret{};
    const auto painted = engine.render_surface_rgba("scripts/sprint/dashboard.star", "build_sprint_dashboard", "",
                                                     2, 640, 400, rgba, 1.0f, &caret, true);
    CHECK(painted.ok());
    if (!painted.ok()) return;

    nexus::app::window::TabRect quartz_copy{};
    bool found = false;
    for (const auto& rect : shell.rendered_tab_strip().tabs) {
        const auto* tab = shell.tab_strip().find_tab(rect.tab_id);
        if (tab != nullptr && tab->session_id == 202 && rect.w > 0.0f && rect.h > 0.0f) {
            quartz_copy = rect;
            found = true;
        }
    }
    CHECK(found);
    if (!found) return;

    auto drop = file_drop({notes.string()});
    drop.x = quartz_copy.x + quartz_copy.w * 0.5f;
    drop.y = quartz_copy.y + quartz_copy.h * 0.5f;
    engine.route_input(drop);
    engine.finish_prompt_files(at);
    CHECK(shell.draft_for_session(101).quoted_images.empty());
    CHECK(shell.draft_for_session(101).text.empty());
    CHECK(shell.draft_for_session(202).quoted_images.empty());
    CHECK(shell.draft_for_session(202).text.empty());
    CHECK(file_bytes(notes) == "pebble");
    CHECK(shell.problem_lines().of(101).empty() && shell.problem_lines().of(202).empty());

    // Words too, and those dropped on the window itself are the shown prompt's.
    auto words = drop;
    words.files.clear();
    words.text = "Blue moon";
    engine.route_input(words);
    CHECK(shell.draft_for_session(101).text.empty() && shell.draft_for_session(202).text.empty());
    words.x = 320.0f;
    words.y = 200.0f;
    engine.route_input(words);
    CHECK(shell.draft_for_session(101).text.find("Blue moon") != std::string::npos && shell.draft_for_session(202).text.empty());
}


// An empty file is ready, with no bytes, and it counts as held.
void empty_file_is_ready(const char* repo_root, ae::AnimationClock::Clock::time_point at) {
    TempDir tmp("nexus-pf-empty");
    CHECK(!tmp.path.empty());
    if (tmp.path.empty()) return;
    const fs::path empty = tmp.path / "nexus-pf-empty.txt";
    CHECK(write_file(empty, ""));

    ae::EngineConfig config;
    arm(config, repo_root, at);
    ae::UnifiedWindowEngine engine(config);
    if (!open_prompt(engine)) return;
    auto& draft = engine.shell().draft_for_session(101);
    engine.route_input(file_drop({empty.string()}));
    engine.finish_prompt_files(at);
    const auto* chip = find_chip(draft.quoted_images, "nexus-pf-empty.txt");
    CHECK(chip != nullptr && chip->file_state == nexus::app::window::QuotedFileState::Ready);
    CHECK(chip != nullptr && chip->original_bytes.empty());
    CHECK(nexus::app::window::composer::holds(draft));
}

// A symlink is read as the file it names.
void symlink_is_read(const char* repo_root, ae::AnimationClock::Clock::time_point at) {
#if defined(_WIN32)
    (void)repo_root;
    (void)at;
#else
    TempDir tmp("nexus-pf-link");
    CHECK(!tmp.path.empty());
    if (tmp.path.empty()) return;
    const fs::path real = tmp.path / "nexus-pf-real.txt";
    const fs::path link = tmp.path / "nexus-pf-link.txt";
    CHECK(write_file(real, "link-bytes"));
    std::error_code ec;
    fs::create_symlink(real, link, ec);
    CHECK(!ec);

    ae::EngineConfig config;
    arm(config, repo_root, at);
    ae::UnifiedWindowEngine engine(config);
    if (!open_prompt(engine)) return;
    auto& draft = engine.shell().draft_for_session(101);
    engine.route_input(file_drop({link.string()}));
    engine.finish_prompt_files(at);
    const auto* chip = find_chip(draft.quoted_images, "nexus-pf-link.txt");
    CHECK(chip != nullptr && chip->file_state == nexus::app::window::QuotedFileState::Ready);
    CHECK(chip != nullptr && bytes_of(chip_bytes(*chip)) == "link-bytes");
#endif
}

// A failed chip, with no held text, is not held.
void a_failed_chip_is_not_held(const char* repo_root, ae::AnimationClock::Clock::time_point at) {
    TempDir tmp("nexus-pf-not-held");
    CHECK(!tmp.path.empty());
    if (tmp.path.empty()) return;
    const fs::path dir = tmp.path / "nexus-pf-not-held-dir";
    std::error_code ec;
    fs::create_directory(dir, ec);
    CHECK(!ec);

    ae::EngineConfig config;
    arm(config, repo_root, at);
    ae::UnifiedWindowEngine engine(config);
    if (!open_prompt(engine)) return;
    auto& draft = engine.shell().draft_for_session(101);
    engine.route_input(file_drop({dir.string()}));
    engine.finish_prompt_files(at);
    const auto* chip = find_chip(draft.quoted_images, "nexus-pf-not-held-dir");
    CHECK(chip != nullptr && chip->file_state == nexus::app::window::QuotedFileState::Failed);
    CHECK(chip != nullptr && !chip->file_error.empty());
    CHECK(!nexus::app::window::composer::holds(draft));
}

// A lock while a chip is still loading drops it, and the read does not bring it back.
void lock_during_a_load_drops_the_chip(const char* repo_root, ae::AnimationClock::Clock::time_point at) {
    TempDir tmp("nexus-pf-lock-load");
    CHECK(!tmp.path.empty());
    if (tmp.path.empty()) return;
    const fs::path loading = tmp.path / "nexus-pf-lock-load.txt";
    CHECK(write_file(loading, "still-loading"));

    ae::EngineConfig config;
    arm(config, repo_root, at);
    ae::UnifiedWindowEngine engine(config);
    if (!open_prompt(engine)) return;
    auto& shell = engine.shell();
    auto& draft = shell.draft_for_session(101);
    engine.route_input(file_drop({loading.string()}));
    const auto* chip = find_chip(draft.quoted_images, "nexus-pf-lock-load.txt");
    CHECK(chip != nullptr && chip->file_state == nexus::app::window::QuotedFileState::Loading);

    shell.client_lock() = nexus::app::window::ClientLock(60.0, true);
    CHECK(!shell.client_lock().draws_content());
    ci::Input again{};
    again.kind = ci::InputKind::drop;
    engine.route_input(again);
    CHECK(draft.quoted_images.empty());
    engine.finish_prompt_files(at);
    CHECK(draft.quoted_images.empty());
    CHECK(file_bytes(loading) == "still-loading");
}

// A paste that also holds a picture goes to the prompt only while the prompt has the keyboard.
void paste_into_a_terminal_leaves_the_prompt(const char* repo_root, ae::AnimationClock::Clock::time_point at) {
    ae::EngineConfig config;
    arm(config, repo_root, at);
    ae::UnifiedWindowEngine engine(config);
    if (!open_prompt(engine)) return;
    auto& draft = engine.shell().draft_for_session(101);
    draft.text = "keep";
    draft.caret = draft.selection_anchor = draft.text.size();

    nexus::app::window::TabState term;
    term.tab_id = 9;
    term.session_id = 8;
    term.group = nexus::app::window::TabGroup::Terminal;
    term.title = "zsh";
    CHECK(engine.shell().open_tab(term).is_ok());
    CHECK(engine.shell().select_tab(9, seconds_of(at)).is_ok());

    ci::Input pasted{};
    pasted.kind = ci::InputKind::paste;
    pasted.text = "cells";
    pasted.image_bytes = 8;
    pasted.files = {"sheet.csv"};
    engine.route_input(pasted);
    CHECK(draft.quoted_images.empty());
    CHECK(draft.text == "keep");
}

// The clock is held and prompt_file_threaded_reads starts the four readers. No other test does.
void readers_run_while_chips_change(const char* repo_root, ae::AnimationClock::Clock::time_point at) {
    TempDir tmp("nexus-pf-readers");
    CHECK(!tmp.path.empty());
    if (tmp.path.empty()) return;
    std::vector<fs::path> paths;
    std::vector<std::string> names;
    for (int i = 0; i < 7; ++i) {
        const std::string name = "nexus-pf-r" + std::to_string(i) + ".txt";
        const fs::path path = tmp.path / name;
        CHECK(write_file(path, "r" + std::to_string(i)));
        paths.push_back(path);
        names.push_back(name);
    }

    std::shared_ptr<ae::PromptFilePool> first_pool;
    {
        ae::EngineConfig config;
        arm(config, repo_root, at);
        config.prompt_file_threaded_reads = true;
        ae::UnifiedWindowEngine engine(config);
        if (!open_prompt(engine)) return;
        auto& draft = engine.shell().draft_for_session(101);
        std::vector<std::string> first;
        for (int i = 0; i < 6; ++i) first.push_back(paths[static_cast<std::size_t>(i)].string());
        engine.route_input(file_drop(std::move(first)));
        CHECK(draft.quoted_images.size() == 6);
        engine.dismiss_newest_prompt_file(101);
        CHECK(find_chip(draft.quoted_images, names[5]) == nullptr);
        engine.route_input(file_drop({paths[6].string()}));
        engine.finish_prompt_files(at);
        CHECK(find_chip(draft.quoted_images, names[5]) == nullptr);
        CHECK(draft.quoted_images.size() == 6);
        for (int i : {0, 1, 2, 3, 4, 6}) {
            const auto* chip = find_chip(draft.quoted_images, names[static_cast<std::size_t>(i)]);
            CHECK(chip != nullptr && chip->file_state == nexus::app::window::QuotedFileState::Ready);
            CHECK(chip != nullptr && bytes_of(chip_bytes(*chip)) == "r" + std::to_string(i));
        }
        first_pool = engine.prompt_file_readers();
    }
    CHECK(first_pool != nullptr);
    if (first_pool) std::thread([first_pool] { first_pool->wait_until_exited(); }).join();

    std::shared_ptr<ae::PromptFilePool> second_pool;
    {
        ae::EngineConfig config;
        arm(config, repo_root, at);
        config.prompt_file_threaded_reads = true;
        ae::UnifiedWindowEngine engine(config);
        if (!open_prompt(engine)) return;
        const fs::path extra = tmp.path / "nexus-pf-r-extra.txt";
        const fs::path extra2 = tmp.path / "nexus-pf-r-extra-2.txt";
        CHECK(write_file(extra, "extra"));
        CHECK(write_file(extra2, "extra-2"));
        engine.route_input(file_drop({extra.string(), extra2.string()}));
        second_pool = engine.prompt_file_readers();
    }
    CHECK(second_pool != nullptr);
    if (second_pool) std::thread([second_pool] { second_pool->wait_until_exited(); }).join();
}

// What the window that comes next has of a prompt with a ready file, one still loading and one that failed. A handover: the
// words and the ready file, in the layout an older window reads. The file on disk: the words. Nothing is said of the rest
// (v1.0.80 src/tab_order.h Composer), and no chip comes back that is not all there.
void what_the_next_window_has(const char* repo_root, ae::AnimationClock::Clock::time_point at) {
    TempDir tmp("nexus-pf-next");
    CHECK(!tmp.path.empty());
    if (tmp.path.empty()) return;
    const fs::path ready = tmp.path / "ready.txt", loading = tmp.path / "loading.txt", big = tmp.path / "big.bin";
    CHECK(write_file(ready, "ready-bytes") && write_file(loading, "loading"));
    CHECK(write_file(big, std::string(std::size_t(9) << 20, 'b')));

    ae::EngineConfig config;
    arm(config, repo_root, at);
    config.composer_checkpoint_path = (tmp.path / "composers.bin").string();
    std::vector<std::uint8_t> handover, too_much, too_many;
    {
        ae::UnifiedWindowEngine engine(config);
        if (!open_prompt(engine)) return;
        auto& draft = engine.shell().draft_for_session(101);
        draft.text = "keep";
        draft.caret = draft.selection_anchor = draft.text.size();
        engine.route_input(file_drop({ready.string(), tmp.path.string()}));
        engine.finish_prompt_files(at);
        engine.route_input(file_drop({loading.string()}));
        CHECK(draft.quoted_images.size() == 3);
        CHECK(engine.shell().problem_lines().of(101).empty());
        CHECK(engine.flush_composer_checkpoint_for_test().ok());
        CHECK(engine.save_handover(handover).ok());
        CHECK(engine.shell().problem_lines().of(101).empty());

        engine.finish_prompt_files(at);
        engine.route_input(file_drop({big.string()}));
        engine.finish_prompt_files(at);
        CHECK(find_chip(draft.quoted_images, "big.bin")->file_state == nexus::app::window::QuotedFileState::Ready);
        CHECK(engine.save_handover(too_much).ok());
        CHECK(draft.quoted_images.size() == 4);     // the window that goes on after all still has them
        engine.dismiss_newest_prompt_file(101);
        engine.route_input(file_drop(std::vector<std::string>(126, ready.string())));
        engine.finish_prompt_files(at);
        CHECK(draft.quoted_images.size() == 129);
        CHECK(engine.save_handover(too_many).ok());
        CHECK(engine.flush_composer_checkpoint_for_test().ok());
    }
    CHECK(handover.size() > 6 && handover[4] <= 8 && handover[5] == 0);     // a layout the window branch reads

    const auto next = [&](const std::vector<std::uint8_t>* from, std::size_t files) {
        ae::EngineConfig again;
        arm(again, repo_root, at);
        if (from == nullptr) again.composer_checkpoint_path = config.composer_checkpoint_path;
        ae::UnifiedWindowEngine engine(again);
        CHECK(engine.open().ok());
        if (from != nullptr) CHECK(engine.restore_handover(*from).ok());
        const auto found = engine.shell().composer_drafts().find(101);
        CHECK(found != engine.shell().composer_drafts().end());
        if (found == engine.shell().composer_drafts().end()) return;
        CHECK(found->second.text == "keep");
        CHECK(found->second.quoted_images.size() == files);
        for (const auto& chip : found->second.quoted_images)
            CHECK(chip.path == "ready.txt" && bytes_of(chip_bytes(chip)) == "ready-bytes" &&
                  chip.file_state == nexus::app::window::QuotedFileState::Ready);
        CHECK(engine.shell().problem_lines().of(101).empty());
    };
    next(&handover, 1);
    CHECK(too_much.size() < (std::size_t(1) << 20));
    next(&too_much, 0);
    next(&too_many, 0);
    next(nullptr, 0);

    // The window that took it over has a file, as the one before it had: a restart from there lets it go, and a third window
    // is given it again.
    std::vector<std::uint8_t> again;
    ae::EngineConfig second;
    arm(second, repo_root, at);
    second.composer_checkpoint_path = config.composer_checkpoint_path;
    {
        ae::UnifiedWindowEngine engine(second);
        CHECK(engine.open().ok() && engine.restore_handover(handover).ok());
        engine.shell().draft_for_session(101).text = "keep";
        CHECK(engine.flush_composer_checkpoint_for_test().ok());
        CHECK(engine.save_handover(again).ok());
    }
    next(nullptr, 0);
    next(&again, 1);
}

// An update waits while what is attached is more than the next window would be given: core is told once, and once when it is
// over. A file that still loads would be lost too.
void an_update_waits_for_what_it_would_lose(const char* repo_root, ae::AnimationClock::Clock::time_point at) {
    TempDir tmp("nexus-pf-update");
    CHECK(!tmp.path.empty());
    if (tmp.path.empty()) return;
    CHECK(write_file(tmp.path / "big.bin", std::string(std::size_t(9) << 20, 'b')) && write_file(tmp.path / "small.txt", "s"));
    ae::EngineConfig config;
    arm(config, repo_root, at);
    ae::UnifiedWindowEngine engine(config);
    if (!open_prompt(engine)) return;
    auto& draft = engine.shell().draft_for_session(101);
    const auto told = [&](int want) {       // 1: it holds, 0: no longer, -1: nothing new
        const auto said = engine.take_update_hold();
        const int got = !said ? -1 : said->name == ci::kWindowHoldsChannel && said->op == ci::ChannelOp::data && said->payload.size() == 1
                                         ? said->payload[0] : -2;
        return got == want;
    };
    CHECK(told(-1));
    engine.route_input(file_drop({(tmp.path / "small.txt").string()}));
    CHECK(told(1) && told(-1));             // it loads
    engine.finish_prompt_files(at);
    CHECK(told(0) && told(-1));             // the next window will have it
    engine.route_input(file_drop({(tmp.path / "big.bin").string()}));
    engine.finish_prompt_files(at);
    CHECK(told(1) && told(-1));
    engine.dismiss_newest_prompt_file(101);
    CHECK(told(0));
    engine.route_input(file_drop(std::vector<std::string>(128, (tmp.path / "small.txt").string())));
    engine.finish_prompt_files(at);
    CHECK(draft.quoted_images.size() == 129 && told(1));
    engine.dismiss_newest_prompt_file(101);
    CHECK(told(0));
    // One that failed is nothing to lose.
    engine.dismiss_newest_prompt_file(101);
    engine.route_input(file_drop({tmp.path.string()}));
    engine.finish_prompt_files(at);
    CHECK(draft.quoted_images.size() == 128 && told(-1));
}

#if !defined(_WIN32)
// The readers' threads, the real ones: files are dropped, chips are taken away and quoted images come, while one reader is
// held in a read that does not end; then the window ends, and that reader after it.
void the_window_ends_with_a_reader_in_a_read(const char* repo_root, ae::AnimationClock::Clock::time_point at) {
    TempDir tmp("nexus-pf-held-reader");
    CHECK(!tmp.path.empty());
    if (tmp.path.empty()) return;
    int ends[2] = {-1, -1};
    CHECK(::pipe(ends) == 0);
    if (ends[0] < 0) return;

    std::shared_ptr<ae::PromptFilePool> pool;
    {
        ae::EngineConfig config;
        arm(config, repo_root, at);
        config.prompt_file_threaded_reads = true;
        ae::UnifiedWindowEngine engine(config);
        if (!open_prompt(engine)) return;
        auto& draft = engine.shell().draft_for_session(101);
        ci::Input picture{};
        picture.kind = ci::InputKind::paste;
        picture.image_bytes = 64;       // that nobody writes
        engine.take_clipboard(picture, cp::Handle(static_cast<cp::native_handle>(ends[0])));
        pool = engine.prompt_file_readers();

        std::vector<std::string> stay;
        for (int round = 0; round < 12; ++round) {
            std::vector<std::string> paths;
            for (int i = 0; i < 4; ++i) {
                const std::string name = "f" + std::to_string(round) + "-" + std::to_string(i);
                CHECK(write_file(tmp.path / name, name));
                paths.push_back((tmp.path / name).string());
                if (i != 3) stay.push_back(name);
            }
            engine.route_input(file_drop(std::move(paths)));
            engine.dismiss_newest_prompt_file(101);
            nexus::app::window::QuotedImageRef quoted;
            quoted.path = "quoted";
            quoted.original_bytes = {1, 2, 3};
            draft.quoted_images.push_back(std::move(quoted));
            frame(engine);
        }
        const auto loading = [&] {
            std::size_t n = 0;
            for (const auto& chip : draft.quoted_images)
                n += chip.file_state == nexus::app::window::QuotedFileState::Loading ? 1u : 0u;
            return n;
        };
        // Each file that is still loading has a note to come: the wait ends with it. The picture has none.
        while (loading() > 1) {
            pool->wait_until_progress();
            frame(engine);
        }
        for (const auto& name : stay) {
            const auto* chip = find_chip(draft.quoted_images, name);
            CHECK(chip != nullptr && chip->file_state == nexus::app::window::QuotedFileState::Ready &&
                  bytes_of(chip_bytes(*chip)) == name);
        }
        CHECK(draft.quoted_images.size() == 1 + stay.size() + 12);
        const auto* held = find_chip(draft.quoted_images, "pasted-image.png");
        CHECK(held != nullptr && held->file_state == nexus::app::window::QuotedFileState::Loading);
        std::lock_guard<std::mutex> look(pool->mu);
        CHECK(pool->busy >= 1);
    }
    {
        std::lock_guard<std::mutex> look(pool->mu);
        CHECK(pool->exited < pool->spawned);    // the window has ended, and did not wait for it
    }
    ::close(ends[1]);
    pool->wait_until_exited();
}
#endif

// Long pastes are counted with the files: one past the 128 MiB is above the prompt as a file that failed for it. However many
// there are, what is typed is still saved.
void long_pastes_count_too(const char* repo_root, ae::AnimationClock::Clock::time_point at) {
    TempDir tmp("nexus-pf-pastes");
    CHECK(!tmp.path.empty());
    if (tmp.path.empty()) return;
    ae::EngineConfig config;
    arm(config, repo_root, at);
    config.composer_checkpoint_path = (tmp.path / "composers.bin").string();
    {
        ae::UnifiedWindowEngine engine(config);
        if (!open_prompt(engine)) return;
        const std::string text(std::size_t(30) << 20, 'p');
        for (int i = 0; i < 5; ++i) engine.attach_pasted_text(101, text);
        auto& draft = engine.shell().draft_for_session(101);
        CHECK(draft.quoted_images.size() == 5);
        for (std::size_t i = 0; i < draft.quoted_images.size(); ++i) {
            const auto& chip = draft.quoted_images[i];
            CHECK(chip.path == "pasted.txt" && nexus::app::window::ready_image(chip) == (i < 4));
            CHECK(chip_bytes(chip).size() == (i < 4 ? text.size() : 0));
        }
        CHECK(draft.quoted_images[4].file_error == "Attachments support 128 MiB staged at once: send or remove some first.");
        draft.text = "typed";
        CHECK(engine.flush_composer_checkpoint_for_test().ok());
    }
    ae::UnifiedWindowEngine next(config);
    CHECK(next.open().ok());
    const auto& draft = next.shell().draft_for_session(101);
    CHECK(draft.text == "typed" && draft.quoted_images.size() == 1);
}

// So are pictures quoted from replies.
void quoted_pictures_count_too(const char* repo_root, ae::AnimationClock::Clock::time_point at) {
    TempDir tmp("nexus-pf-quotes");
    CHECK(!tmp.path.empty());
    if (tmp.path.empty()) return;
    ae::EngineConfig config;
    arm(config, repo_root, at);
    config.composer_checkpoint_path = (tmp.path / "composers.bin").string();
    {
        ae::UnifiedWindowEngine engine(config);
        if (!open_prompt(engine)) return;
        auto& shell = engine.shell();
        shell.transcript_control().follow(2, 101);
        ae::WindowEditsWriter edits;
        edits.set_target(shell);
        ae::WindowClip clip;
        clip.image = std::make_shared<const std::string>(std::size_t(30) << 20, 'p');
        clip.image_path = "/out/kite.png";
        clip.image_alt = "a kite";
        edits.hand_over("c", std::move(clip));
        ae::WindowActionContext context{shell, 0.0, nullptr, nullptr, &edits};
        context.engine = &engine;
        for (int i = 0; i < 5; ++i) CHECK(ae::run_window_actions(context, R"([{"do":"quote","clip":"c"}])").done == 1);
        auto& draft = shell.draft_for_session(101);
        CHECK(draft.quoted_images.size() == 5);
        for (std::size_t i = 0; i < draft.quoted_images.size(); ++i) {
            const auto& chip = draft.quoted_images[i];
            CHECK(chip.path == "/out/kite.png" && chip.alt == "a kite" && nexus::app::window::ready_image(chip) == (i < 4));
        }
        draft.text = "typed";
        CHECK(engine.flush_composer_checkpoint_for_test().ok());
    }
    ae::UnifiedWindowEngine next(config);
    CHECK(next.open().ok());
    const auto& draft = next.shell().draft_for_session(101);
    CHECK(draft.text == "typed" && draft.quoted_images.size() == 1);
}

#if !defined(_WIN32)
// v1.0.80 src/frame_host.cpp beginAttachment: the name is the file's own, and one with a backslash is refused.
void a_name_with_a_backslash_is_refused(const char* repo_root, ae::AnimationClock::Clock::time_point at) {
    TempDir tmp("nexus-pf-backslash");
    CHECK(!tmp.path.empty());
    if (tmp.path.empty()) return;
    const std::string path = tmp.path.string() + "/a\\b.txt";
    CHECK(write_file(path, "x"));
    ae::EngineConfig config;
    arm(config, repo_root, at);
    ae::UnifiedWindowEngine engine(config);
    if (!open_prompt(engine)) return;
    engine.route_input(file_drop({path}));
    CHECK(engine.shell().draft_for_session(101).quoted_images.empty());
    CHECK(engine.shell().problem_lines().of(101) == "Cannot attach a file with this filename.");
}
#endif

// A file that still loads goes where its prompt goes, as when a new session's page becomes the session.
void a_loading_file_follows_its_prompt(const char* repo_root, ae::AnimationClock::Clock::time_point at) {
    TempDir tmp("nexus-pf-follow");
    CHECK(!tmp.path.empty());
    if (tmp.path.empty()) return;
    CHECK(write_file(tmp.path / "notes.txt", "notes"));
    ae::EngineConfig config;
    arm(config, repo_root, at);
    ae::UnifiedWindowEngine engine(config);
    if (!open_prompt(engine)) return;
    engine.route_input(file_drop({(tmp.path / "notes.txt").string()}));
    engine.shell().draft_for_session(202) = std::exchange(engine.shell().draft_for_session(101), {});
    engine.finish_prompt_files(at);
    CHECK(engine.shell().draft_for_session(101).quoted_images.empty());
    const auto* chip = find_chip(engine.shell().draft_for_session(202).quoted_images, "notes.txt");
    CHECK(chip != nullptr && chip->file_state == nexus::app::window::QuotedFileState::Ready &&
          bytes_of(chip_bytes(*chip)) == "notes");
}

// A size of 0 is a real size. A file that is no longer empty is refused. An empty file still is ready.
void an_empty_admission_refuses_a_file_that_grew() {
    TempDir tmp("nexus-pf-grew");
    CHECK(!tmp.path.empty());
    if (tmp.path.empty()) return;
    const fs::path grew = tmp.path / "nexus-pf-grew.txt";
    CHECK(write_file(grew, "hello-grew"));
    std::string bytes;
    std::string error;
    CHECK(!ae::prompt_file_read_admitted(grew.string(), "nexus-pf-grew.txt", 0, bytes, error));
    CHECK(bytes.empty());
    CHECK(error == could_not_read("nexus-pf-grew.txt"));

    const fs::path empty = tmp.path / "nexus-pf-grew-empty.txt";
    CHECK(write_file(empty, ""));
    bytes.clear();
    error.clear();
    CHECK(ae::prompt_file_read_admitted(empty.string(), "nexus-pf-grew-empty.txt", 0, bytes, error));
    CHECK(bytes.empty());
    CHECK(error.empty());
}

#if !defined(_WIN32)
// A FIFO is not a plain file. finish returns, and the chip fails. An open without O_NONBLOCK would not return.
void a_fifo_does_not_hold_the_reader(const char* repo_root, ae::AnimationClock::Clock::time_point at) {
    TempDir tmp("nexus-pf-fifo");
    CHECK(!tmp.path.empty());
    if (tmp.path.empty()) return;
    const fs::path fifo = tmp.path / "nexus-pf-fifo";
    CHECK(::mkfifo(fifo.c_str(), 0600) == 0);

    ae::EngineConfig config;
    arm(config, repo_root, at);
    ae::UnifiedWindowEngine engine(config);
    if (!open_prompt(engine)) return;
    auto& draft = engine.shell().draft_for_session(101);
    engine.route_input(file_drop({fifo.string()}));
    engine.finish_prompt_files(at);
    const auto* chip = find_chip(draft.quoted_images, "nexus-pf-fifo");
    CHECK(chip != nullptr && chip->file_state == nexus::app::window::QuotedFileState::Failed);
    CHECK(chip != nullptr && chip->original_bytes.empty());
    CHECK(chip != nullptr && chip->file_error == could_not_read("nexus-pf-fifo"));
}
#endif


// While locked, a draft with nothing loading is not opened, so the revision stays still.
void a_locked_frame_leaves_the_revision_still(const char* repo_root, ae::AnimationClock::Clock::time_point at) {
    ae::EngineConfig config;
    arm(config, repo_root, at);
    ae::UnifiedWindowEngine engine(config);
    if (!open_prompt(engine)) return;
    auto& shell = engine.shell();
    auto& draft = shell.draft_for_session(101);
    draft.text = "keep";
    draft.caret = draft.selection_anchor = draft.text.size();
    const auto revision = shell.composer_revision();
    shell.client_lock() = nexus::app::window::ClientLock(60.0, true);
    CHECK(!shell.client_lock().draws_content());
    engine.finish_prompt_files(at);
    CHECK(shell.composer_revision() == revision);
    const auto& kept = shell.composer_drafts().find(101);
    CHECK(kept != shell.composer_drafts().end() && kept->second.text == "keep");
}


// No reader thread can start: the chip fails. It does not stay loading.
void no_reader_fails_the_chip(const char* repo_root, ae::AnimationClock::Clock::time_point at) {
    TempDir tmp("nexus-pf-noreader");
    CHECK(!tmp.path.empty());
    if (tmp.path.empty()) return;
    const fs::path notes = tmp.path / "nexus-pf-noreader.txt";
    CHECK(write_file(notes, "still-there"));

    ae::EngineConfig config;
    arm(config, repo_root, at);
    config.prompt_file_threaded_reads = true;
    ae::UnifiedWindowEngine engine(config);
    if (!open_prompt(engine)) return;
    engine.prompt_file_readers()->set_spawn_limit_for_test(0);
    engine.route_input(file_drop({notes.string()}));
    const auto* chip = find_chip(engine.shell().draft_for_session(101).quoted_images, "nexus-pf-noreader.txt");
    CHECK(chip != nullptr && chip->file_state == nexus::app::window::QuotedFileState::Failed);
    CHECK(chip != nullptr && chip->file_error == could_not_read("nexus-pf-noreader.txt"));
    engine.finish_prompt_files(at);
    chip = find_chip(engine.shell().draft_for_session(101).quoted_images, "nexus-pf-noreader.txt");
    CHECK(chip != nullptr && chip->file_state == nexus::app::window::QuotedFileState::Failed);
    CHECK(file_bytes(notes) == "still-there");
}


// The find bar has the keyboard: a paste of a file attaches nothing, and a drop does.
void a_find_bar_takes_no_file(const char* repo_root, ae::AnimationClock::Clock::time_point at) {
    TempDir tmp("nexus-pf-find");
    CHECK(!tmp.path.empty());
    if (tmp.path.empty()) return;
    const fs::path notes = tmp.path / "nexus-pf-find.txt";
    CHECK(write_file(notes, "find-bytes"));

    ae::EngineConfig config;
    arm(config, repo_root, at);
    ae::UnifiedWindowEngine engine(config);
    if (!open_prompt(engine)) return;
    auto& draft = engine.shell().draft_for_session(101);
    draft.text = "keep";
    draft.caret = draft.selection_anchor = draft.text.size();
    auto& control = engine.shell().transcript_control();
    control.follow(2, 101);
    CHECK(control.open_find());
    CHECK(control.find_open);

    ci::Input pasted{};
    pasted.kind = ci::InputKind::paste;
    pasted.files = {notes.string()};
    engine.route_input(pasted);
    engine.finish_prompt_files(at);
    CHECK(draft.quoted_images.empty());
    CHECK(draft.text == "keep");

    // A drop is the prompt's all the same (v1.0.80 src/view.cpp:9942), but not under the help.
    engine.shell().set_painter_cards(true);
    engine.shell().set_help(true);
    CHECK(engine.shell().help_open());
    engine.route_input(file_drop({notes.string()}));
    CHECK(draft.quoted_images.empty() && draft.text == "keep");
    engine.shell().set_help(false);
    engine.route_input(file_drop({notes.string()}));
    engine.finish_prompt_files(at);
    const auto* chip = find_chip(draft.quoted_images, "nexus-pf-find.txt");
    CHECK(chip != nullptr && bytes_of(chip_bytes(*chip)) == "find-bytes");
    CHECK(draft.text == "keep");
}

// A file dropped on a terminal is not the prompt's, and nothing is said.
void a_drop_away_from_the_prompt_says_nothing(const char* repo_root, ae::AnimationClock::Clock::time_point at) {
    TempDir tmp("nexus-pf-away");
    CHECK(!tmp.path.empty());
    if (tmp.path.empty()) return;
    const fs::path notes = tmp.path / "nexus-pf-away.txt";
    CHECK(write_file(notes, "away-bytes"));

    ae::EngineConfig config;
    arm(config, repo_root, at);
    ae::UnifiedWindowEngine engine(config);
    if (!open_prompt(engine)) return;
    auto& draft = engine.shell().draft_for_session(101);
    draft.text = "keep";
    draft.caret = draft.selection_anchor = draft.text.size();

    nexus::app::window::TabState term;
    term.tab_id = 9;
    term.session_id = 8;
    term.group = nexus::app::window::TabGroup::Terminal;
    term.title = "zsh";
    CHECK(engine.shell().open_tab(term).is_ok());
    CHECK(engine.shell().select_tab(9, seconds_of(at)).is_ok());

    engine.route_input(file_drop({notes.string()}));
    CHECK(draft.quoted_images.empty());
    CHECK(draft.text == "keep");
    CHECK(engine.shell().problem_lines().of(8).empty());
    CHECK(engine.shell().problem_lines().of(101).empty());
    CHECK(file_bytes(notes) == "away-bytes");
}


// A later stat does not take the room of an earlier file. Sizes are the test's, not the files'.
void a_later_stat_does_not_take_the_room(const char* repo_root, ae::AnimationClock::Clock::time_point at) {
    TempDir tmp("nexus-pf-order");
    CHECK(!tmp.path.empty());
    if (tmp.path.empty()) return;
    const fs::path early = tmp.path / "nexus-pf-early.txt";
    const fs::path late = tmp.path / "nexus-pf-late.txt";
    CHECK(write_file(early, "early"));
    CHECK(write_file(late, "late"));

    ae::EngineConfig config;
    arm(config, repo_root, at);
    ae::UnifiedWindowEngine engine(config);
    if (!open_prompt(engine)) return;
    for (int i = 0; i < 3; ++i) {
        ci::Input image{};
        image.kind = ci::InputKind::paste;
        image.image_bytes = 1;
        engine.route_input(image);
    }
    engine.route_input(file_drop({early.string(), late.string()}));
    auto& draft = engine.shell().draft_for_session(101);
    const auto* first = find_chip(draft.quoted_images, "nexus-pf-early.txt");
    const auto* second = find_chip(draft.quoted_images, "nexus-pf-late.txt");
    CHECK(first != nullptr && first->file_state == nexus::app::window::QuotedFileState::Loading);
    CHECK(second != nullptr && second->file_state == nexus::app::window::QuotedFileState::Loading);
    if (first == nullptr || second == nullptr) return;
    const auto early_load = first->file_load;
    const auto late_load = second->file_load;
    constexpr std::uint64_t kCap = 32ull * 1024ull * 1024ull;
    std::uint64_t reserved = 0;
    engine.deliver_prompt_file_stat_for_test(late_load, kCap);
    CHECK(find_chip(draft.quoted_images, "nexus-pf-early.txt")->file_state ==
          nexus::app::window::QuotedFileState::Loading);
    CHECK(!engine.prompt_file_reserved_for_test(late_load, reserved));
    CHECK(!engine.prompt_file_reserved_for_test(early_load, reserved));
    engine.deliver_prompt_file_stat_for_test(early_load, kCap);
    const auto* early_chip = find_chip(draft.quoted_images, "nexus-pf-early.txt");
    const auto* late_chip = find_chip(draft.quoted_images, "nexus-pf-late.txt");
    CHECK(early_chip != nullptr && early_chip->file_state == nexus::app::window::QuotedFileState::Loading);
    CHECK(engine.prompt_file_reserved_for_test(early_load, reserved) && reserved == kCap);
    CHECK(late_chip != nullptr && late_chip->file_state == nexus::app::window::QuotedFileState::Failed);
    CHECK(late_chip != nullptr && late_chip->file_error ==
          "Attachments support 128 MiB staged at once: send or remove some first.");
    CHECK(engine.shell().problem_lines().of(101).empty());
}

// A stat that is still out after a second of frame time is passed.
void a_late_stat_is_passed_after_a_second(const char* repo_root, ae::AnimationClock::Clock::time_point at) {
    TempDir tmp("nexus-pf-pass");
    CHECK(!tmp.path.empty());
    if (tmp.path.empty()) return;
    const fs::path early = tmp.path / "nexus-pf-pass-early.txt";
    const fs::path late = tmp.path / "nexus-pf-pass-late.txt";
    CHECK(write_file(early, "e"));
    CHECK(write_file(late, "l"));

    ae::EngineConfig config;
    arm(config, repo_root, at);
    ae::UnifiedWindowEngine engine(config);
    if (!open_prompt(engine)) return;
    engine.route_input(file_drop({early.string(), late.string()}));
    auto& draft = engine.shell().draft_for_session(101);
    const auto* first = find_chip(draft.quoted_images, "nexus-pf-pass-early.txt");
    const auto* second = find_chip(draft.quoted_images, "nexus-pf-pass-late.txt");
    CHECK(first != nullptr && first->file_load == 1);
    CHECK(second != nullptr && second->file_load == 2);
    if (first == nullptr || second == nullptr) return;
    std::uint64_t reserved = 0;
    engine.deliver_prompt_file_stat_for_test(second->file_load, 4);
    const auto* late_chip = find_chip(draft.quoted_images, "nexus-pf-pass-late.txt");
    CHECK(late_chip != nullptr && late_chip->file_state == nexus::app::window::QuotedFileState::Loading);
    frame(engine);
    CHECK(!engine.prompt_file_reserved_for_test(2, reserved));
    g_at += std::chrono::seconds(1);
    frame(engine);      // nothing more is dropped or read: a frame alone lets the later one go
    late_chip = find_chip(draft.quoted_images, "nexus-pf-pass-late.txt");
    CHECK(late_chip != nullptr && late_chip->file_state == nexus::app::window::QuotedFileState::Loading);
    CHECK(engine.prompt_file_reserved_for_test(2, reserved) && reserved == 4);
    CHECK(!engine.prompt_file_reserved_for_test(1, reserved));
}

}  // namespace

int main(int argc, char** argv) {
    files_then_image_then_text();
    if (argc != 2) {
        std::fprintf(stderr, "usage: app_engine_prompt_file_test <repo root>\n");
        return failures == 0 ? 2 : 1;
    }
    draft_takes_a_file(argv[1]);
    const auto t0 = nexus::app::engine::AnimationClock::Clock::time_point{};
    two_files_attach_at_finish(argv[1], t0 + std::chrono::seconds(10));
    gone_too_large_and_one_good(argv[1], t0 + std::chrono::seconds(20));
    directory_is_refused(argv[1], t0 + std::chrono::seconds(30));
    send_while_loading_is_refused(argv[1], t0 + std::chrono::seconds(50));
    locked_paste_attaches_nothing(argv[1], t0 + std::chrono::seconds(60));
    locked_drop_attaches_nothing(argv[1], t0 + std::chrono::seconds(70));
    png_rule_and_a_dropped_picture(argv[1], t0 + std::chrono::seconds(80));
    unknown_size_is_reserved_by_the_job(argv[1], t0 + std::chrono::seconds(90));
    drop_on_another_tab_attaches_nothing(argv[1], t0 + std::chrono::seconds(100));
    readers_run_while_chips_change(argv[1], t0 + std::chrono::seconds(110));
    paste_into_a_terminal_leaves_the_prompt(argv[1], t0 + std::chrono::seconds(120));
    empty_file_is_ready(argv[1], t0 + std::chrono::seconds(130));
    symlink_is_read(argv[1], t0 + std::chrono::seconds(140));
    a_failed_chip_is_not_held(argv[1], t0 + std::chrono::seconds(150));
    lock_during_a_load_drops_the_chip(argv[1], t0 + std::chrono::seconds(160));
    what_the_next_window_has(argv[1], t0 + std::chrono::seconds(170));
    a_loading_file_follows_its_prompt(argv[1], t0 + std::chrono::seconds(175));
    an_update_waits_for_what_it_would_lose(argv[1], t0 + std::chrono::seconds(178));
    long_pastes_count_too(argv[1], t0 + std::chrono::seconds(178));
    quoted_pictures_count_too(argv[1], t0 + std::chrono::seconds(178));
#if !defined(_WIN32)
    a_name_with_a_backslash_is_refused(argv[1], t0 + std::chrono::seconds(179));
#endif
    an_empty_admission_refuses_a_file_that_grew();
#if !defined(_WIN32)
    a_fifo_does_not_hold_the_reader(argv[1], t0 + std::chrono::seconds(180));
    the_window_ends_with_a_reader_in_a_read(argv[1], t0 + std::chrono::seconds(185));
#endif
    a_locked_frame_leaves_the_revision_still(argv[1], t0 + std::chrono::seconds(190));
    no_reader_fails_the_chip(argv[1], t0 + std::chrono::seconds(200));
    a_find_bar_takes_no_file(argv[1], t0 + std::chrono::seconds(210));
    a_drop_away_from_the_prompt_says_nothing(argv[1], t0 + std::chrono::seconds(220));
    a_later_stat_does_not_take_the_room(argv[1], t0 + std::chrono::seconds(230));
    a_late_stat_is_passed_after_a_second(argv[1], t0 + std::chrono::seconds(240));
    if (failures == 0) {
        std::printf("app_engine_prompt_file_test: all passed\n");
        return 0;
    }
    std::fprintf(stderr, "app_engine_prompt_file_test: %d failed\n", failures);
    return 1;
}
