// PasteJoin's order for one paste or drop (v1.0.80 src/paste_read.h): files, then an image, then text.
// A failed read attaches nothing. The draft checks use made-up bytes only.
#include "app/engine/prompt_file.h"
#include "app/engine/engine.h"
#include "core/window/window.h"

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>
#include <vector>

#if !defined(_WIN32)
#include <fcntl.h>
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

std::string file_bytes(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

bool has(const std::string& text, std::string_view part) { return text.find(part) != std::string::npos; }

void draft_takes_a_file(const char* repo_root) {
    ae::EngineConfig config;
    config.repo_root = repo_root;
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

    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    const fs::path dir = fs::temp_directory_path() / ("nexus-prompt-file-" + std::to_string(stamp));
    std::error_code ec;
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
    CHECK(shell.draft_for_session(101).quoted_images.empty());
    CHECK(shell.draft_for_session(101).text.empty());
    const std::string unfocused = shell.problem_lines().of(101);
    CHECK(has(unfocused, "nexus-window:"));
    CHECK(has(unfocused, "drop"));
    CHECK(has(unfocused, "missing-notes.txt"));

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
    CHECK(draft.text == "keep");
    CHECK(draft.quoted_images.size() == 1);
    if (draft.quoted_images.size() == 1) {
        CHECK(draft.quoted_images[0].path == "nexus-pf-good.txt");
        CHECK(bytes_of(draft.quoted_images[0].original_bytes) == "tiny-file");
    }
    CHECK(fs::exists(good));
    CHECK(file_bytes(good) == "tiny-file");
    const std::string missed = shell.problem_lines().of(101);
    CHECK(has(missed, "nexus-window:"));
    CHECK(has(missed, "drop"));
    CHECK(has(missed, "nexus-pf-missing.txt"));

    draft.text = "stay";
    draft.caret = draft.selection_anchor = draft.text.size();
    draft.quoted_images.clear();
    ci::Input pasted{};
    pasted.kind = ci::InputKind::paste;
    pasted.files = {good.string()};
    pasted.text = "ALSO-TEXT";
    engine.route_input(pasted);
    CHECK(draft.text == "stay");
    CHECK(draft.quoted_images.size() == 1);
    if (draft.quoted_images.size() == 1) {
        CHECK(draft.quoted_images[0].path == "nexus-pf-good.txt");
        CHECK(bytes_of(draft.quoted_images[0].original_bytes) == "tiny-file");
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
            CHECK(bytes_of(draft.quoted_images[0].original_bytes) == "made-up-png");
        }
        CHECK(::fcntl(fd, F_GETFD) < 0);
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
    const std::string refused = shell.problem_lines().of(101);
    CHECK(has(refused, "nexus-window:"));
    CHECK(has(refused, "paste"));
    CHECK(has(refused, "could not be read"));
    CHECK(fs::exists(good));

    fs::remove_all(dir, ec);
}

}  // namespace

int main(int argc, char** argv) {
    files_then_image_then_text();
    if (argc != 2) {
        std::fprintf(stderr, "usage: app_engine_prompt_file_test <repo root>\n");
        return failures == 0 ? 2 : 1;
    }
    draft_takes_a_file(argv[1]);
    if (failures == 0) {
        std::printf("app_engine_prompt_file_test: all passed\n");
        return 0;
    }
    std::fprintf(stderr, "app_engine_prompt_file_test: %d failed\n", failures);
    return 1;
}
