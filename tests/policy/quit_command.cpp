// The shipped client prompt policy (policy/rules/client/window.star, run with no applied bundle) answers /quit with the
// client-only `quit` operation: Enter or Command+Enter, no text, no message; /help leaves it off. Text that merely starts
// with it is not the command. Pure logic: no files, no clock, no network. The window carries the operation out
// (view.cpp stops its own loop, as Command-Q does) and never asks the server (tests/window/test_input.cpp).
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
} // namespace

int main() {
    using nexus::policy::Delivery;
    nexus::policy::Host host("client");
    for (const char* key : {"Enter", "Command+Enter"}) {
        const auto quit = plan(host, key, "/quit");
        CHECK(quit.delivery == Delivery::Quit && !quit.text && quit.notices.empty());
        const auto padded = plan(host, key, "  /quit  ");
        CHECK(padded.delivery == Delivery::Quit);
    }
    CHECK(plan(host, "Enter", "/quitter").delivery != Delivery::Quit);
    CHECK(plan(host, "Enter", "hello /quit").delivery != Delivery::Quit);
    // /help opens the help sheet, which leaves /quit off (Glenn, 2026-12-02: "like closing session, quit window -- these
    // are just ESC"); typed, it still quits.
    CHECK(plan(host, "Enter", "/help").delivery == Delivery::Help);
    std::string why;
    const auto sheet = host.decide({}, "app.help", "{}", why);
    CHECK(why.empty() && sheet.find("\"/quit\"") == std::string::npos);
    if (failures != 0) {
        std::fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    std::printf("quit command: the shipped policy quits the client only\n");
    return 0;
}
