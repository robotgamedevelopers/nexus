// Which conversations are quiet (src/sound_choices.h), the choices every client's sounds go by (src/ui_sounds.h). Unit
// test: no file, no device, no time. The files' texts are passed in and read back.
#include <cstdio>
#include <string>

#include "sound_choices.h"

namespace {
int failures = 0;
void check(bool ok, const std::string& what, int line) {
    if (!ok) {
        std::fprintf(stderr, "FAIL line %d: %s\n", line, what.c_str());
        ++failures;
    }
}
#define CHECK(x) check((x), #x, __LINE__)
}

int main() {
    using nexus::SoundChoices;
    // A conversation's key is its server and its scope; no AI conversation selected has none.
    CHECK(SoundChoices::key("glenn@studio", "12 ada work") == "glenn@studio 12 ada work");
    CHECK(SoundChoices::key("glenn@studio", "").empty());

    // Nothing kept: every conversation loud.
    SoundChoices choices;
    choices.load("", "");
    CHECK(!choices.defaultQuiet() && !choices.quiet("s 1 ada work") && !choices.quiet(""));

    // /quiet in one conversation keeps a row for it alone; /loud back at the default removes the row.
    std::string rows = choices.choose("s 1 ada work", true);
    CHECK(rows == "\"s 1 ada work\" 1\n");
    CHECK(choices.quiet("s 1 ada work") && !choices.quiet("s 2 emma work"));
    rows = choices.choose("s 1 ada work", false);
    CHECK(rows.empty() && !choices.quiet("s 1 ada work"));

    // A quiet default (quiet.txt "on"): rows are the loud exceptions, and a key with a quote in it reads back whole.
    SoundChoices quiet;
    quiet.load("on\n", "\"s 3 \\\"odd\\\" name\" 0\n\"s 4 rowan home\" 0\n");
    CHECK(quiet.defaultQuiet());
    CHECK(!quiet.quiet("s 3 \"odd\" name") && !quiet.quiet("s 4 rowan home") && quiet.quiet("s 5 other x"));
    CHECK(quiet.quiet(""));     // no conversation selected: the default
    rows = quiet.choose("s 4 rowan home", true);
    CHECK(rows == "\"s 3 \\\"odd\\\" name\" 0\n");

    // What one load wrote, the next reads the same.
    SoundChoices again;
    again.load("on\n", rows);
    CHECK(!again.quiet("s 3 \"odd\" name") && again.quiet("s 4 rowan home"));

    if (failures) return 1;
    std::puts("sound choices: per conversation, around the default");
}
