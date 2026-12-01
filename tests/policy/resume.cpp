// The shipped server policy's resume (policy/rules/server/sessions.star, run with no applied bundle): the words that
// tell an AI whose work Nexus cut for its own reasons to go on, one wording for every harness, and the causes that tell
// it (Glenn, 2026-11-30: "We aim not to interrupt AIs, and when we do, ask them to please continue."). Pure logic: no
// files, no clock, no network. The supervisor's side is tests/server/supervisor_test.cpp server_stops, agents_at_idle
// and resume_policy.
#include "policy/host.h"

#include <cstdio>
#include <string>

#include "server/supervisor.h"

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
    // The words are the policy's, and the same the server falls back to when no policy answers.
    CHECK(nexus::policy::resumePrompt(server, {}, why) == nexus::server::kInterruptedPrompt && why.empty());
    // Every cause the server has tells the AI.
    for (const char* cause : {nexus::server::kResumeRestart, nexus::server::kResumeServerStop,
                              nexus::server::kResumeBackground, nexus::server::kResumeRecovery}) {
        CHECK(nexus::policy::resumes(server, {}, cause, why) && why.empty());
    }
    // A cause the policy does not name does not.
    CHECK(!nexus::policy::resumes(server, {}, "person_stop", why) && why.empty());
    if (failures != 0) {
        std::fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    std::printf("resume: the shipped policy tells an AI to go on in one wording, on every cause the server has\n");
    return 0;
}
