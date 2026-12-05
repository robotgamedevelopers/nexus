// The shipped client prompt policy (policy/rules/client/window.star, run with no applied bundle) answers /close with a
// confirm, never a close: the draft becomes /close confirm and a notice says what closing does. Enter on /close confirm
// is the client-only `close_session` operation; Command+Enter there, text after /close, and text that merely starts
// with it close nothing and send nothing. /help leaves /close off. Pure logic: no files, no clock, no network. The window
// sends the close to the server, which decides (tests/sync/sync_test.cpp close_actions_rules,
// tests/store/durable_test.cpp close).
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
        for (const char* typed : {"/close", "  /close "}) {
            const auto ask = plan(host, key, typed);
            CHECK(ask.delivery == Delivery::None);
            CHECK(ask.text && *ask.text == "/close confirm");  // behaviour: close-asks-for-confirm-first
            CHECK(ask.notices.size() == 1 && ask.notices[0].find("close this session") != std::string::npos &&
                  ask.notices[0].find("keeps its transcript") != std::string::npos);
        }
    }
    const auto confirmed = plan(host, "Enter", "/close confirm");
    CHECK(confirmed.delivery == Delivery::CloseSession && !confirmed.text && confirmed.notices.empty());  // behaviour: close-confirm-closes-session
    const auto queued = plan(host, "Command+Enter", "/close confirm");
    CHECK(queued.delivery == Delivery::None && !queued.text && queued.notices.size() == 1);
    const auto extra = plan(host, "Enter", "/close everything");
    CHECK(extra.delivery == Delivery::None && !extra.text && extra.notices.size() == 1);
    CHECK(plan(host, "Enter", "/closer").delivery != Delivery::CloseSession);
    CHECK(plan(host, "Enter", "please /close confirm").delivery != Delivery::CloseSession);
    // /help opens the help sheet, which leaves /close off (Glenn, 2026-12-02: "like closing session, quit window -- these
    // are just ESC"); typed, it still asks, then closes.
    CHECK(plan(host, "Enter", "/help").delivery == Delivery::Help);
    std::string why;
    const auto sheet = host.decide({}, "app.help", "{}", why);
    CHECK(why.empty() && sheet.find("\"/close\"") == std::string::npos);
    if (failures != 0) {
        std::fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    std::printf("close command: the shipped policy asks, then closes the session through the server\n");
    return 0;
}
