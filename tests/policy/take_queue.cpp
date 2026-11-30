// The shipped server policy's take_queue (policy/rules/server.star, run with no applied bundle), which decides an empty
// Enter while the AI works (sync::ActionKind::TakeQueue): with a turn open and prompts queued, the queue is taken,
// joined by a blank line (config.json take_queue.join); idle, or working with nothing queued, nothing is taken and
// nothing fails. Pure logic: no files, no clock, no network. The supervisor's side is tests/server/supervisor_test.cpp
// take_queue.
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
    std::string join, why;
    CHECK(nexus::policy::takeQueue(server, {}, true, 3, join, why));
    CHECK(join == "\n\n" && why.empty());
    CHECK(!nexus::policy::takeQueue(server, {}, true, 0, join, why));
    CHECK(why.empty() && join.empty());
    CHECK(!nexus::policy::takeQueue(server, {}, false, 2, join, why));
    CHECK(why.empty() && join.empty());
    CHECK(!nexus::policy::takeQueue(server, {}, false, 0, join, why));
    CHECK(why.empty());
    if (failures != 0) {
        std::fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    std::printf("take queue: the shipped server policy takes the queue only with a turn open and prompts queued\n");
    return 0;
}
