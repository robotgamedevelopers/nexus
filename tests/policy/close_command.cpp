// The shipped client prompt policy (policy/rules/client/window.star, run with no applied bundle) answers /close with
// the client-only `close` operation, at once and never a confirm (Glenn, 2026-12-08: "please add /close which means
// close the current AI tab session. When done this way there is no confirm dialog."): no draft, no notice, nothing sent.
// The window closes the session the tab shows, or on the AI's last does what /clear does (src/view.cpp
// closeShownSession and tests/window/test_session_menu.cpp slashCloseClosesAtOnce). Only /close all accepts
// an argument. Other arguments must show the same hint on all three keys. /help leaves /close off. Plant: put back
// the /close draft-and-notice answer in prompt_key (the first checks go red).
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
    for (const char* key : {"Enter", "Command+Enter", "Command+Shift+Enter"}) {
        for (const char* typed : {"/close", "  /close "}) {
            const auto close = plan(host, key, typed);
            CHECK(close.delivery == Delivery::Close && !close.text && close.notices.empty());
        }
        CHECK(plan(host, key, "/close all").delivery == Delivery::CloseAll);
        for (const char* typed : {"/close confirm", "/close everything", "/close all now"}) {
            const auto extra = plan(host, key, typed);
            CHECK(extra.delivery == Delivery::None && !extra.text && !extra.nudge && !extra.interrupt);
            CHECK(extra.notices.size() == 1 && extra.notices[0] ==
                  "/close takes nothing after it but all: /close all closes every session of this AI.");
        }
    }
    CHECK(plan(host, "Enter", "/closer").delivery == Delivery::Hold);
    CHECK(plan(host, "Enter", "please /close confirm").delivery == Delivery::Hold);
    // /help opens the help sheet, which leaves /close off (Glenn, 2026-12-02: "like closing session, quit window -- these
    // are just ESC"); typed, it closes.
    CHECK(plan(host, "Enter", "/help").delivery == Delivery::Help);
    std::string why;
    const auto sheet = host.decide({}, "app.help", "{}", why);
    CHECK(why.empty() && sheet.find("\"/close\"") == std::string::npos);
    if (failures != 0) {
        std::fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    std::printf("close command: the shipped policy closes at once and rejects unknown arguments\n");
    return 0;
}
