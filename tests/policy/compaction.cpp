// The shipped server policy's compaction (policy/rules/server.star, server/conversation.star, config.json
// "compaction"; run with no applied bundle), which gives the line every AI is told after its harness compacted its
// context, and each harness's limits: the note is one line, the same for every harness; Codex gets its boundary share
// and the harness's own auto-compaction size; a harness the config names nothing for keeps its own. Pure logic: no
// files, no clock, no network. The supervisor's side is tests/server/supervisor_test.cpp compaction.
#include "policy/host.h"

#include <cstdio>
#include <string>

#include "policy/application.h"

namespace {
int failures = 0;

#define CHECK(cond)                                                                       \
    do {                                                                                  \
        if (!(cond)) {                                                                    \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                                   \
        }                                                                                 \
    } while (0)
} // namespace

int main() {
    nexus::policy::Host server("server");
    std::string why;
    const auto none = nexus::policy::compaction(server, {}, {}, why);
    CHECK(why.empty());
    CHECK(!none.note.empty() && none.note.size() <= nexus::policy::kMaxCompactionNoteBytes);
    CHECK(none.note.find('\n') == std::string::npos);
    CHECK(none.note.find("carry on") != std::string::npos || none.note.find("Carry on") != std::string::npos);
    CHECK(none.note.find("do not introduce yourself") != std::string::npos);
    CHECK(none.autoCompactTokens == 0 && none.boundaryPercent == 0);
    // Every harness is told the same words.
    for (const char* harness : {"codex", "claude", "grok", "muse", "antigravity"}) {
        const auto c = nexus::policy::compaction(server, {}, harness, why);
        CHECK(why.empty());
        CHECK(c.note == none.note);
    }
    const auto codex = nexus::policy::compaction(server, {}, "codex", why);
    CHECK(codex.boundaryPercent == 80 && codex.autoCompactTokens == 0);
    const auto claude = nexus::policy::compaction(server, {}, "claude", why);
    CHECK(claude.boundaryPercent == 0 && claude.autoCompactTokens == 0);
    if (failures != 0) {
        std::fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    std::printf("compaction: the shipped policy gives every harness one note, and Codex its boundary share\n");
    return 0;
}
