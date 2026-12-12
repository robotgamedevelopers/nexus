// Every slash command runs on each of the prompt's three send keys, Enter, Command-Enter and Command-Shift-Enter, as
// Enter runs it (Glenn, 2026-12-08: "if I go just "/info" and then try to full send cmd-shift-enter, it wont send.
// please make sure any slash command can do enter, cmd-enter, cmd-shift-enter."). A slash command is local: there is no
// queue to send nor AI to interrupt for it, so the shipped client policy (policy/rules/client/window.star
// _slash_command, at the top of prompt_key) makes the other two keys Enter, in one place, and the C++ plan
// (src/policy/host.cpp messagePlan) takes the window's own ops on any of the three. The commands come from the help
// sheet (app.help), so a command added later is driven here with nothing more; the bindings a typed command makes
// (/account, /model and /effort alone) are checked for all three chords. Pure logic: no files, no clock, no network.
//
// Plants: drop the _slash_command check at the top of prompt_key (Command-Shift-Enter on /info plans nothing, and
// Command-Enter queues it); put back `intent == "Enter"` on sign_out in host.cpp (/logout fails on the other keys);
// bind /account to Enter and Command-Enter only (the chord check goes red).
#include "policy/application.h"
#include "policy/host.h"

#include <cstdio>
#include <string>
#include <vector>

namespace {
int failures = 0;

#define CHECK(cond)                                                                       \
    do {                                                                                  \
        if (!(cond)) {                                                                    \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                                   \
        }                                                                                 \
    } while (0)

using nexus::policy::Delivery;
using nexus::policy::MessagePlan;

const char* const kKeys[] = {"Enter", "Command+Enter", "Command+Shift+Enter"};

struct Situation {
    std::size_t queued;
    bool busy, held, signedOut;
};

// Idle and working, with nothing waiting, with prompts sent and unread, and with a held (orange dashed) bubble.
const Situation kSituations[] = {
    {0, false, false, false}, {0, true, false, false}, {2, true, false, false},
    {0, false, true, false},  {2, true, true, false},  {0, false, false, true},
};

bool plan(nexus::policy::Host& host, const char* key, const std::string& text, const Situation& at, MessagePlan& out) {
    const std::string ai = "rowan", model = "m";
    nexus::policy::MessageState state{text, ai, model, at.queued, at.busy};
    state.held = at.held;
    state.signedOut = at.signedOut;
    std::string why;
    const bool ok = nexus::policy::messagePlan(host, {}, true, key, state, out, why);
    if (!ok) std::fprintf(stderr, "messagePlan(%s, %s): %s\n", key, text.c_str(), why.c_str());
    return ok;
}

bool same(const MessagePlan& a, const MessagePlan& b) {
    return a.delivery == b.delivery && a.service == b.service && a.text == b.text && a.notices == b.notices && a.nudge == b.nudge &&
           a.interrupt == b.interrupt;
}

// Ran: something the window or the server does with the command, never the prompt's queue (held, released, queued
// behind a turn) and never the nudge or the full send's interrupt.
bool ran(const MessagePlan& p) {
    return p.delivery != Delivery::None && p.delivery != Delivery::Hold && p.delivery != Delivery::Release &&
           p.delivery != Delivery::Queue && p.delivery != Delivery::TakeQueue && !p.nudge && !p.interrupt;
}

// Every command the help sheet lists (each _COMMANDS row has one), in its order.
std::vector<std::string> sheet(nexus::policy::Host& host) {
    std::string why;
    const auto text = host.decide({}, "app.help", "{}", why);
    CHECK(why.empty());
    std::vector<std::string> out;
    for (std::size_t at = text.find("\"id\""); at != std::string::npos; at = text.find("\"id\"", at + 4)) {
        const auto open = text.find('"', text.find(':', at) + 1);
        const auto close = text.find('"', open + 1);
        if (open == std::string::npos || close == std::string::npos) break;
        const auto id = text.substr(open + 1, close - open - 1);
        if (id.starts_with("/") && id.find(' ') == std::string::npos) {
            bool seen = false;
            for (const auto& c : out) seen |= c == id;
            if (!seen) out.push_back(id);
        }
    }
    return out;
}

// The shortcuts app.window binds with this draft in an AI's open prompt.
std::string window(nexus::policy::Host& host, const std::string& draft) {
    std::string why;
    const auto answer = host.decide({}, "app.window",
        R"({"tab":"ai","type":"","prompt_open":true,"has_status":false,"active_tab":0,"account_picker_open":false,)"
        R"("needs_sign_in":false,"tab_count":1,"group":"","sign_in_account":null,"ui":{"draft":")" + draft +
            R"(","catalog":{"models":{"sonnet":["low","high"],"vendor-opus-4-8":["low"],"vendor-opus-5-1":["medium"]},)"
            R"("order":["sonnet","vendor-opus-4-8","vendor-opus-5-1"],"resolved":{"sonnet":"vendor-sonnet-5"}},"model":"sonnet",)"
            R"("login_accounts":["a@example.test"]}})",
        why);
    if (!why.empty()) std::fprintf(stderr, "app.window (%s): %s\n", draft.c_str(), why.c_str());
    CHECK(why.empty());
    return answer;
}

bool binds(const std::string& answer, const std::string& chord, const std::string& action) {
    // ["<chord>", "<action>", ...] with the policy host's JSON spacing either way.
    for (const auto& gap : {std::string(", "), std::string(",")})
        if (answer.find("[\"" + chord + "\"" + gap + "\"" + action + "\"") != std::string::npos) return true;
    return false;
}
} // namespace

int main() {
    nexus::policy::Host host("client");
    // Effort completion and submission resolve the same model. Keep the person's spelling in the draft.
    for (const std::string completed : {"/model opus medium", "/model vendor-sonnet-5 high", "/model sonnet high"}) {
        const auto answer = window(host, completed.substr(0, completed.size() - 1));
        CHECK(binds(answer, "Tab", "replace_draft") && answer.find("\"" + completed + "\"") != std::string::npos);
    }
    CHECK(!binds(window(host, "/model opus l"), "Tab", "replace_draft"));  // only the older Opus has low
    CHECK(!binds(window(host, "/model unknown h"), "Tab", "replace_draft"));
    // The sheet's commands, each alone, and the forms with words the sheet and the command table name.
    std::vector<std::string> texts = sheet(host);
    CHECK(texts.size() >= 20);
    for (const char* hidden : {"/secrets", "/restart", "/close", "/quit"}) texts.push_back(hidden);
    for (const char* form : {"/model sonnet", "/model sonnet high", "/effort high", "/account a@example.test",
                             "/goal tidy up", "/goal clear", "/name the big refactor", "/name clear", "/new the big one",
                             "/close all", "/close confirm", "/quiet on", "/quiet off", "/stop now", "/help me",
                             "/info please", "/usage now", "/select a@example.test", "/switch", "/login"})
        texts.push_back(form);
    bool infoForced = false;
    for (const auto& text : texts) {
        for (const auto& at : kSituations) {
            MessagePlan enter;
            CHECK(plan(host, "Enter", text, at, enter));
            for (const char* key : kKeys) {
                MessagePlan p;
                CHECK(plan(host, key, text, at, p));
                if (!same(p, enter))
                    std::fprintf(stderr, "%s on %s (busy %d, queued %zu, held %d, signed out %d) is not Enter's\n",
                                 key, text.c_str(), at.busy, at.queued, at.held, at.signedOut);
                CHECK(same(p, enter));
                // It runs, or answers with one line where the window says what is wrong with the words: the account
                // command with its picker up (its keys are bindings, checked below) and the commands taken out, which name the one to use.
                const bool line = p.delivery == Delivery::None && p.notices.size() == 1 && !p.nudge && !p.interrupt;
                const bool answered = text.starts_with("/account") || text == "/select a@example.test" ||
                                      text == "/switch" || text == "/login";
                if (!(answered ? line : ran(p)))
                    std::fprintf(stderr, "%s on %s (busy %d, queued %zu, held %d) did not run\n", key, text.c_str(),
                                 at.busy, at.queued, at.held);
                CHECK(answered ? line : ran(p));
                if (text == "/info" && std::string_view(key) == "Command+Shift+Enter") {
                    // Glenn's case: /info and the force full send, in every state: it goes to the server as Enter's
                    // does, which answers it (server/conversation.star), never held, queued or an interrupt.
                    CHECK(p.delivery == Delivery::Send && p.text.value_or("/info") == "/info");
                    infoForced = true;
                }
            }
        }
    }
    CHECK(infoForced);
    // What the window's own commands do on each key, named, so a row that stops running is seen by name.
    const Situation idle{0, false, false, false}, working{2, true, true, false}, signedOut{0, false, false, true};
    for (const char* key : kKeys) {
        for (const auto& at : {idle, working}) {
            MessagePlan p;
            const auto runs = [&](const char* text, Delivery want) {
                CHECK(plan(host, key, text, at, p));
                if (p.delivery != want) std::fprintf(stderr, "%s on %s\n", key, text);
                CHECK(p.delivery == want);
            };
            runs("/info", Delivery::Send);
            runs("/usage", Delivery::Send);
            runs("/agents", Delivery::Send);
            runs("/update", Delivery::Send);
            runs("/clear", Delivery::Send);
            runs("/compact", Delivery::Send);
            runs("/model sonnet high", Delivery::Send);
            runs("/effort high", Delivery::Send);
            runs("/goal tidy up", Delivery::Send);
            runs("/name the big refactor", Delivery::Send);
            runs("/help", Delivery::Help);
            runs("/merge", Delivery::Merge);
            runs("/close all", Delivery::CloseAll);
            runs("/close", Delivery::Close);
            runs("/close confirm", Delivery::CloseSession);
            runs("/new", Delivery::NewSession);
            runs("/terminal", Delivery::OpenTerminal);
            runs("/load", Delivery::Load);
            runs("/stop", Delivery::Stop);
            runs("/quiet", Delivery::Quiet);
            runs("/loud", Delivery::Loud);
            runs("/restart", Delivery::Restart);
            runs("/quit", Delivery::Quit);
            runs("/stop all", Delivery::StopAll);
            runs("/stop now", Delivery::Stop);
            runs("  /restart  ", Delivery::Restart);
            const auto beforeVault = host.decisions();
            runs("/secrets", Delivery::Vault);
            CHECK(host.decisions() == beforeVault + 1 && p.service == "names" && !p.text);
            runs("  /secrets\t_ENTRY1  ", Delivery::Vault);
            CHECK(p.service == "show" && p.text == "_ENTRY1");
            runs("/secrets set EXAMPLE", Delivery::Vault);
            CHECK(p.service == "set" && p.text == "EXAMPLE");
            runs("/secrets set", Delivery::VaultUsage);
            const std::string longest(128, 'X');
            runs(("/secrets " + longest).c_str(), Delivery::Vault);
            CHECK(p.service == "show" && p.text == longest);
            const auto beforeMalformed = host.decisions();
            runs(("/secrets " + longest + "X").c_str(), Delivery::VaultUsage);
            runs("/secrets set 1bad", Delivery::VaultUsage);
            runs("/secrets bad-name", Delivery::VaultUsage);
            runs("/secrets show NAME", Delivery::VaultUsage);
            runs("/secrets set NAME extra", Delivery::VaultUsage);
            CHECK(host.decisions() == beforeMalformed && !p.text && p.service.empty());
            runs("/logout", Delivery::SignOut);
        }
        MessagePlan p;
        CHECK(plan(host, key, "/clear", signedOut, p) && p.delivery == Delivery::ClearLocal);
    }
    // A "/" line that is no command is a prompt, and keeps the LOCKED table (AGENTS.md "Prompts and sending"): Enter
    // queues it, Command-Enter with a held bubble is the full send, Command-Shift-Enter while working the force full send.
    {
        MessagePlan p;
        CHECK(plan(host, "Enter", "/review this", idle, p) && p.delivery == Delivery::Hold);
        CHECK(plan(host, "Command+Enter", "/review this", working, p) && p.delivery == Delivery::Release && p.nudge &&
              p.interrupt);
        CHECK(plan(host, "Command+Shift+Enter", "/review this", {0, true, false, false}, p) &&
              p.delivery == Delivery::Release && p.nudge && p.interrupt);
    }
    // The commands whose keys are bindings, typed alone: /account opens its card, /model and /effort their pickers, on
    // each of the three chords.
    for (const char* chord : kKeys) {
        const auto account = window(host, "/account");
        CHECK(binds(account, chord, "account_menu"));
        for (const char* picker : {"/model", "/effort"}) {
            const auto answer = window(host, picker);
            if (!binds(answer, chord, "account_action")) std::fprintf(stderr, "%s on %s is not bound\n", chord, picker);
            CHECK(binds(answer, chord, "account_action"));
        }
    }
    if (failures != 0) {
        std::fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    std::printf("slash send keys: every slash command runs on Enter, Command-Enter and Command-Shift-Enter as on Enter\n");
    return 0;
}
