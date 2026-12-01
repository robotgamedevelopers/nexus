// The shipped server policy's harness_updates (policy/rules/server.star, config.json harness_updates, run with no
// applied bundle): a check a day and no pins (docs/harness-updates.md). Pure logic: no files, no clock, no network.
#include "policy/host.h"

#include <cstdio>
#include <string>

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
    const nexus::policy::HarnessUpdates got = nexus::policy::harnessUpdates(server, {}, why);
    CHECK(why.empty());
    CHECK(got.everySeconds == 86400);
    CHECK(got.pins.empty());
    if (failures != 0) {
        std::fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    std::printf("harness updates: the shipped policy checks each harness once a day and pins none\n");
    return 0;
}
