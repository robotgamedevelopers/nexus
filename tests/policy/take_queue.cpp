// The shipped server policy's take_queue (policy/rules/server.star, run with no applied bundle), which decides an empty
// Enter while the AI works (sync::ActionKind::TakeQueue): with a turn open and prompts queued, the queue is taken,
// joined by a blank line (config.json take_queue.join); idle, or working with nothing queued, nothing is taken and
// nothing fails. Pure logic: no files, no clock, no network. The supervisor's side is tests/server/supervisor_test.cpp
// take_queue.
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
    std::string join, why;
    CHECK(nexus::policy::takeQueue(server, {}, true, 3, join, why));
    CHECK(join == "\n\n" && why.empty());
    CHECK(!nexus::policy::takeQueue(server, {}, true, 0, join, why));
    CHECK(why.empty() && join.empty());
    CHECK(!nexus::policy::takeQueue(server, {}, false, 2, join, why));
    CHECK(why.empty() && join.empty());
    CHECK(!nexus::policy::takeQueue(server, {}, false, 0, join, why));
    CHECK(why.empty());
    // The client's prompt_key (policy/rules/client/window.star): an empty Enter, working, with prompts queued and
    // nothing held, is the take; with nothing queued, the nudge (Glenn, 2026-12-02); otherwise it is what it was
    // (release, hold).
    nexus::policy::Host client("client");
    bool nudged = false;    // the last plan's nudge: its sound and the scanner's flash
    bool interrupted = false;   // the last plan's full send: the take after the release
    const auto plan = [&](const char* key, const std::string& text, std::size_t queued, bool busy, bool held) {
        const std::string ai = "rowan", model = "m";
        nexus::policy::MessageState state{text, ai, model, queued, busy};
        state.held = held;
        nexus::policy::MessagePlan out;
        std::string failed;
        CHECK(nexus::policy::messagePlan(client, {}, true, key, state, out, failed));
        CHECK(failed.empty());
        nudged = out.nudge;
        interrupted = out.interrupt;
        return out.delivery;
    };
    using nexus::policy::Delivery;
    // Glenn, 2026-12-02, in steps: the AI busy, the held (orange dashed) bubble's Enter sends it, and it waits on the
    // server; Enter again, with that waiting, nudges the AI: the take, with the nudge's sound and flash; with nothing
    // waiting, the nudge as feedback only; idle, the nudge as feedback only.
    CHECK(plan("Enter", "", 2, true, true) == Delivery::Release && !nudged);        // held: sent, no interrupt  // behaviour: empty-enter-sends-held-bubble
    CHECK(plan("Enter", "", 0, true, true) == Delivery::Release && !nudged);
    CHECK(plan("Enter", "", 2, true, false) == Delivery::TakeQueue && nudged);      // waiting: the take, nudged  // behaviour: empty-enter-nudge-takes-the-queue
    CHECK(plan("Enter", "  \n ", 1, true, false) == Delivery::TakeQueue && nudged);  // behaviour: whitespace-prompt-counts-as-empty
    CHECK(plan("Enter", "", 0, true, false) == Delivery::None && nudged);           // nothing waiting: feedback only  // behaviour: empty-enter-nothing-unread-cosmetic-nudge
    CHECK(plan("Enter", " ", 0, true, false) == Delivery::None && nudged);
    // Idle: the nudge, cosmetic (Glenn, 2026-12-02: "(and cosmetic, if notihng to interrupt... ai is not working)").
    CHECK(plan("Enter", "", 0, false, false) == Delivery::None && nudged);  // behaviour: empty-enter-idle-cosmetic-nudge
    CHECK(plan("Enter", "", 2, false, false) == Delivery::None && nudged);
    CHECK(plan("Enter", "more", 2, true, false) == Delivery::Hold && !nudged);  // behaviour: enter-with-text-queues
    // Command-Enter on nothing is the same nudge (Glenn, 2026-12-03: "cmd-enter on nothing." "--> cosmetic nudge.").
    CHECK(plan("Command+Enter", "", 2, true, false) == Delivery::TakeQueue && nudged && !interrupted);  // behaviour: command-enter-on-nothing-cosmetic-nudge
    CHECK(plan("Command+Enter", "", 0, true, false) == Delivery::None && nudged && !interrupted);
    CHECK(plan("Command+Enter", "", 0, false, false) == Delivery::None && nudged && !interrupted);
    CHECK(plan("Command+Enter", " ", 2, false, false) == Delivery::TakeQueue && nudged && !interrupted);
    // The full send (Glenn, 2026-12-02: "if i have a bubble, and I go cmd-enter, that's a "full send" which is send the
    // queue + interrupt (one step)"): working, Command-Enter with a bubble or a draft releases and takes, with the
    // nudge; idle, the nudge is cosmetic (Glenn, 2026-12-02: "If there is NOTHING to interrupt the AI for. play the
    // fucking sound and thing and make it cosmetic."; "i did a full send on a queue of 3 bubbles. no nudge."). There is
    // no silent full send.
    CHECK(plan("Command+Enter", "", 0, true, true) == Delivery::Release && nudged && interrupted);  // behaviour: full-send-interrupts-while-working
    CHECK(plan("Command+Enter", "more", 2, true, false) == Delivery::Release && nudged && interrupted);
    // No queue: an ordinary send ("when i go cmd-enter, but there is no *queue*, ... it just means send normally").
    CHECK(plan("Command+Enter", "more", 0, true, false) == Delivery::Release && !nudged && !interrupted);  // behaviour: command-enter-text-no-queue-sends-normally
    CHECK(plan("Command+Enter", "", 0, false, true) == Delivery::Release && nudged && interrupted);  // behaviour: full-send-idle-is-cosmetic
    CHECK(plan("Enter", "", 0, true, true) == Delivery::Release && !nudged && !interrupted);
    // The force full send (Glenn, 2026-12-02: "if i have no queued bubbles and i go cmd-shift-enter, that is force
    // full send"): working, the typed prompt is sent and interrupts; idle, the cosmetic nudge with the send.
    CHECK(plan("Command+Shift+Enter", "now", 0, true, false) == Delivery::Release && nudged && interrupted);  // behaviour: force-full-send-interrupts-while-working
    CHECK(plan("Command+Shift+Enter", "", 0, true, true) == Delivery::Release && nudged && interrupted);
    CHECK(plan("Command+Shift+Enter", "now", 0, false, false) == Delivery::Release && nudged && !interrupted);  // behaviour: force-full-send-idle-is-cosmetic
    CHECK(plan("Command+Shift+Enter", "", 0, false, true) == Delivery::Release && nudged && !interrupted);
    // A line starting with "/" that is no nexus command is a prompt like any other, and keeps every row of the LOCKED
    // table (AGENTS.md "Prompts and sending"; "a `/` line nexus does not know goes to the AI as any prompt"): Enter
    // holds it, Command-Enter with a bubble is the full send, with none a send, and Command-Shift-Enter the force full
    // send. Plant: hold_on_enter's rows skipping every draft that starts with "/" (as v1.0.19 did), and this fails.
    for (const std::string text : {"/usr/local is full", "/frobnicate", "  /tmp/x.log"}) {
        CHECK(plan("Enter", text, 0, true, false) == Delivery::Hold && !nudged && !interrupted);
        CHECK(plan("Enter", text, 0, false, true) == Delivery::Hold && !nudged && !interrupted);
        CHECK(plan("Command+Enter", text, 0, true, true) == Delivery::Release && nudged && interrupted);
        CHECK(plan("Command+Enter", text, 0, false, true) == Delivery::Release && nudged && interrupted);
        CHECK(plan("Command+Enter", text, 0, true, false) == Delivery::Release && !nudged && !interrupted);
        CHECK(plan("Command+Shift+Enter", text, 0, true, false) == Delivery::Release && nudged && interrupted);
        CHECK(plan("Command+Shift+Enter", text, 0, false, false) == Delivery::Release && nudged && !interrupted);
    }
    // A nexus command (window.star _COMMANDS) runs directly, never held or queued behind a bubble (AGENTS.md "Slash
    // commands run directly"; "A command nexus answers ... is never sent to the AI as a prompt and runs in every
    // state"): Enter sends it at once, and Command-Enter and Command-Shift-Enter run it as Enter does, with no nudge and
    // no interrupt (Glenn, 2026-12-08: "please make sure any slash command can do enter, cmd-enter, cmd-shift-enter";
    // window.star _slash_command; every command and key in policy_unit_slash_send_keys).
    for (const std::string text : {"/info", "/model opus", "/goal ship it", "/usage"}) {
        CHECK(plan("Enter", text, 0, true, true) == Delivery::Send && !nudged && !interrupted);
        CHECK(plan("Enter", text, 0, false, false) == Delivery::Send && !nudged && !interrupted);
        CHECK(plan("Command+Enter", text, 0, true, true) == Delivery::Send && !nudged && !interrupted);
        CHECK(plan("Command+Shift+Enter", text, 2, true, true) == Delivery::Send && !nudged && !interrupted);
        CHECK(plan("Command+Shift+Enter", text, 0, false, false) == Delivery::Send && !nudged && !interrupted);
    }
    // The one interrupt (Glenn, 2026-12-02: "I should only be able to interrupt, if there are queued up messages
    // ready to send, and I have sent them, but the AI has not actually processed them yet."): over every prompt key,
    // draft, queue, working or idle, and held or not, the client plans the take only for an empty Enter while the AI
    // works with prompts the server holds and nothing held, and never a stop; and the server takes only with a turn
    // open and prompts queued. Plant: drop `queued > 0` from window.star's take, or the server's, and this fails.
    for (const char* key : {"Enter", "Command+Enter"})
        for (const std::string text : {"", "  \n", "more"})
            for (std::size_t queued : {std::size_t{0}, std::size_t{1}, std::size_t{3}})
                for (bool busy : {false, true})
                    for (bool held : {false, true}) {
                        const Delivery d = plan(key, text, queued, busy, held);
                        const bool sent = text.find_first_not_of(" \n") == std::string::npos && queued > 0 && !held &&
                            (busy || std::string(key) == "Command+Enter");
                        CHECK((d == Delivery::TakeQueue) == sent);  // behaviour: only-empty-enter-with-unread-interrupts
                        CHECK(d != Delivery::Stop);
                    }
    for (bool open : {false, true})
        for (std::size_t queued : {std::size_t{0}, std::size_t{1}, std::size_t{3}}) {
            join.clear();
            CHECK(nexus::policy::takeQueue(server, {}, open, queued, join, why) == (open && queued > 0));  // behaviour: server-takes-only-with-turn-and-queue
        }
    if (failures != 0) {
        std::fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    std::printf("take queue: the shipped policies take the queue only on an empty Enter with a turn open and prompts queued\n");
    return 0;
}
