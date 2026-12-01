// The shipped client prompt policy (policy/rules/client/window.star, run with no applied bundle) never sends a command
// the window answers (_COMMANDS, "window") to the AI as a prompt (Glenn, 2026-12-01: "/switch glenn.fiedler@gmail.com"
// was sent to the AI). Whatever reaches prompt_key with such a command first (its key not bound in that state, or words
// after one that takes none) is answered with one line naming the command and how to use it: no send, no queue, no
// hold. A server command still goes up as the person's text (the server answers it), and a line that is no Nexus
// command goes as a prompt. Pure logic: no files, no clock, no network.
//
// Plant: delete the window-command answer in prompt_key (the `_COMMANDS.get(words[0] ...` check); the /switch and
// /stop cases then send.
#include "policy/application.h"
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

nexus::policy::MessagePlan plan(nexus::policy::Host& host, const char* key, const std::string& text) {
    const std::string ai = "rowan", model = "m";
    const nexus::policy::MessageState state{text, ai, model, 0, false};
    nexus::policy::MessagePlan out;
    std::string why;
    const bool ok = nexus::policy::messagePlan(host, {}, true, key, state, out, why);
    if (!ok) std::fprintf(stderr, "messagePlan(%s): %s\n", text.c_str(), why.c_str());
    CHECK(ok);
    return out;
}

bool sent(const nexus::policy::MessagePlan& p) {
    using nexus::policy::Delivery;
    return p.delivery == Delivery::Send || p.delivery == Delivery::Queue || p.delivery == Delivery::Hold ||
           p.delivery == Delivery::Release;
}
} // namespace

int main() {
    using nexus::policy::Delivery;
    nexus::policy::Host host("client");
    for (const char* key : {"Enter", "Command+Enter"}) {
        // The account commands, with and without an email: never a prompt, and the line names the command.
        for (const char* text : {"/switch glenn@example.test", "/switch", "/select a@example.test", "/select", "/account",
                                 "/login", "/account extra", "/login extra"}) {
            const auto p = plan(host, key, text);
            CHECK(!sent(p) && p.delivery == Delivery::None && !p.text);
            const std::string verb = std::string(text).substr(0, std::string(text).find(' '));
            CHECK(p.notices.size() == 1 && p.notices.front().starts_with(verb + " is a Nexus command") &&
                  p.notices.front().find("not sent to the AI") != std::string::npos);
        }
        // A window command with words it does not take: not sent either.
        for (const char* text : {"/stop now", "/quit please", "/help me", "/quiet loudly", "/logout now"}) {
            const auto p = plan(host, key, text);
            CHECK(!sent(p));
            CHECK(p.notices.size() == 1 && p.notices.front().find("not sent to the AI") != std::string::npos);
        }
    }
    // The ones prompt_key itself runs still run.
    CHECK(plan(host, "Enter", "/stop").delivery == Delivery::Stop);
    CHECK(plan(host, "Enter", "/quit").delivery == Delivery::Quit);
    // A server command goes up as the person's text: the server answers it and hands it to no driver.
    CHECK(sent(plan(host, "Enter", "/info")));
    CHECK(sent(plan(host, "Enter", "/model sonnet")));
    // A line that is no Nexus command is a prompt, as before.
    CHECK(sent(plan(host, "Enter", "/review this")));
    CHECK(sent(plan(host, "Enter", "hello /switch")));
    CHECK(sent(plan(host, "Enter", "Hello")));
    if (failures != 0) {
        std::fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    std::printf("window commands: a command the window answers is never sent to the AI\n");
    return 0;
}
