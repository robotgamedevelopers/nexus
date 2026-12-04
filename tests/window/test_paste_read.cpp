// One Command-V's two clipboard reads (src/paste_read.h PasteJoin): the forms and the text are asked for together on the
// press, so a text paste shows after the system's first answer, never after a second round of asking; what the
// clipboard holds still decides (files, then an image, then text), whichever answer comes first. Pure logic: no
// clipboard, no clock, no files, no network.

#include <cstdio>
#include <string>

#include "paste_read.h"

namespace {

int failures = 0;

#define CHECK(cond)                                                                       \
    do {                                                                                  \
        if (!(cond)) {                                                                    \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                                   \
        }                                                                                 \
    } while (0)

using nexus::PasteJoin;
using Step = PasteJoin::Step;

// The common case: the forms answer first and say text; the text answers next and pastes at once, with no third read.
void textAfterForms() {
    PasteJoin join;
    CHECK(join.formsRead(true, false, false, true) == Step::Wait);
    std::string held = "hello";
    CHECK(join.textRead(true, held) == Step::Text);
    held = "gone";      // the answer's view is valid only during its callback: the join kept its own copy
    CHECK(join.pasteText() == "hello");
}

// The text answers before the forms: it is held, and pastes the moment the forms say text.
void textBeforeForms() {
    PasteJoin join;
    CHECK(join.textRead(true, "early") == Step::Wait);
    CHECK(join.formsRead(true, false, false, true) == Step::Text);
    CHECK(join.pasteText() == "early");
}

// Files and an image win over the text the clipboard also offers, in either order; the text is dropped.
void filesAndImagesWin() {
    {
        PasteJoin join;
        CHECK(join.textRead(true, "/Users/a/file.png") == Step::Wait);
        CHECK(join.formsRead(true, true, false, true) == Step::Files);
    }
    {
        PasteJoin join;
        CHECK(join.formsRead(true, false, true, true) == Step::Image);
        CHECK(join.textRead(true, "alt text") == Step::Nothing);
    }
}

// A forms read that fails says so; an empty clipboard or empty text pastes nothing; a late answer does nothing twice.
void failuresAndEmpties() {
    {
        PasteJoin join;
        CHECK(join.formsRead(false, false, false, false) == Step::Failed);
        CHECK(join.textRead(true, "x") == Step::Nothing);
    }
    {
        PasteJoin join;
        CHECK(join.formsRead(true, false, false, false) == Step::Nothing);
    }
    {
        PasteJoin join;
        CHECK(join.formsRead(true, false, false, true) == Step::Wait);
        CHECK(join.textRead(false, {}) == Step::Nothing);
    }
    {
        PasteJoin join;
        CHECK(join.textRead(true, "") == Step::Wait);
        CHECK(join.formsRead(true, false, false, true) == Step::Nothing);
    }
    {
        PasteJoin join;
        CHECK(join.formsRead(true, false, false, true) == Step::Wait);
        CHECK(join.textRead(true, "once") == Step::Text);
        CHECK(join.textRead(true, "twice") == Step::Nothing);
        CHECK(join.formsRead(true, false, false, true) == Step::Nothing);
    }
}

} // namespace

int main() {
    textAfterForms();
    textBeforeForms();
    filesAndImagesWin();
    failuresAndEmpties();
    if (failures) {
        std::fprintf(stderr, "%d failure(s)\n", failures);
        return 1;
    }
    std::puts("paste read: ok");
    return 0;
}
