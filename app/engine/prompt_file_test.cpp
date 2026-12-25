// PasteJoin's order for one paste or drop (v1.0.80 src/paste_read.h): files, then an image, then text.
// A failed read attaches nothing. No files are read here.
#include "app/engine/prompt_file.h"

#include <cstdio>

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

}  // namespace

int main() {
    files_then_image_then_text();
    if (failures == 0) {
        std::printf("app_engine_prompt_file_test: all passed\n");
        return 0;
    }
    std::fprintf(stderr, "app_engine_prompt_file_test: %d failed\n", failures);
    return 1;
}
