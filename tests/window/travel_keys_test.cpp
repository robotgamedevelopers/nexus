// The MacBook travel keys and commands, as the shipped profile gives them (policy/rules/client/window.star with the
// shipped policy/rules/config.json, no applied bundle), read through the window's own validator (window_app.h): a
// description it rejects keeps none of its keys, so each check below also proves this binary accepts the packaged rules.
//   - ArrowUp / ArrowDown on an empty prompt switch the conversation to the previous / next signed-in account
//     (account_switch_keys), wrapping, and never to the account already in use.
//   - Shift+ArrowUp / Shift+ArrowDown move an AI output selection, Escape dismisses it and Enter quotes it into the
//     prompt (output_selection_keys), ahead of /select's Enter.
//   - /select, typed, binds Enter and Command+Enter to the account menu's select ("account_menu", "select").
//   - With a draft typed, plain arrows stay the prompt's (no account switch).
//   - Command+F opens the find bar (find_keys); while it is open Enter / Shift+Enter and Command+G / Command+Shift+G
//     step through its matches and Escape closes it (find_bar_keys), and plain arrows switch no account.
//   - Command+Shift+C copies a message (copy_message_keys).
// Pure logic: no files, no clock, no network. tests/window/test_account_menu.cpp drives /select through the window.

#include <cstdio>
#include <string>

#include "policy/host.h"
#include "window_app.h"

namespace {

int failures = 0;

#define CHECK(cond)                                                                       \
    do {                                                                                  \
        if (!(cond)) {                                                                    \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                                   \
        }                                                                                 \
    } while (0)

// The binding of `chord` in the window's keys, or null.
const nexus::Shortcut* bound(const nexus::WindowApplication& window, const char* chord) {
    PrAppKey key{};
    PrAppModifierFlags modifiers{};
    if (!nexus::uiChord(chord, key, modifiers)) {
        std::fprintf(stderr, "not a chord: %s\n", chord);
        ++failures;
        return nullptr;
    }
    for (const auto& s : window.shortcuts)
        if (s.key == key && s.modifiers == modifiers) return &s;
    return nullptr;
}

bool is(const nexus::Shortcut* s, nexus::WindowCommand command, const std::string& type) {
    return s != nullptr && s->command == command && s->type == type;
}

// The window as the view describes an AI tab (view.cpp's ui object) with `extra` fields added.
void describe(nexus::policy::Host& host, nexus::WindowApplication& window, const std::string& extra) {
    const std::string ui = R"({"tabs":[{"kind":"ai","label":"rowan","group":"","type":""}],)"
        R"("dismissed":false,"goal_active":false,"help_visible":false,"output_focused":false,"logout":false,)" + extra + "}";
    window.update(host, "ai", "", true, false, 0, 1, "", {}, false, {}, ui);
}

} // namespace

int main() {
    using nexus::WindowCommand;
    nexus::policy::Host host("client");

    // Three signed-in accounts, the conversation on the middle one, nothing typed.
    {
        nexus::WindowApplication window;
        describe(host, window, R"("signed_in_accounts":["a1","a2","a3"],"current":"a2","ai_selection":false,"draft":"")");
        CHECK(!window.shortcuts.empty());
        CHECK(is(bound(window, "ArrowUp"), WindowCommand::AccountAction, "switch:a1"));
        CHECK(is(bound(window, "ArrowDown"), WindowCommand::AccountAction, "switch:a3"));
    }
    // On the last account, ArrowDown wraps to the first.
    {
        nexus::WindowApplication window;
        describe(host, window, R"("signed_in_accounts":["a1","a2","a3"],"current":"a3","ai_selection":false,"draft":"")");
        CHECK(is(bound(window, "ArrowDown"), WindowCommand::AccountAction, "switch:a1"));
        CHECK(is(bound(window, "ArrowUp"), WindowCommand::AccountAction, "switch:a2"));
    }
    // One signed-in account, the one in use: nothing to switch to.
    {
        nexus::WindowApplication window;
        describe(host, window, R"("signed_in_accounts":["a1"],"current":"a1","ai_selection":false,"draft":"")");
        CHECK(!window.shortcuts.empty());
        CHECK(!is(bound(window, "ArrowUp"), WindowCommand::AccountAction, "switch:a1"));
        CHECK(!is(bound(window, "ArrowDown"), WindowCommand::AccountAction, "switch:a1"));
    }
    // A draft typed: the arrows are the prompt's.
    {
        nexus::WindowApplication window;
        describe(host, window, R"("signed_in_accounts":["a1","a2"],"current":"a1","ai_selection":false,"draft":"hello")");
        const auto* up = bound(window, "ArrowUp");
        CHECK(up == nullptr || up->command != WindowCommand::AccountAction);
    }
    // An AI output selection: Shift+arrows move it, Escape dismisses it.
    {
        nexus::WindowApplication window;
        describe(host, window, R"("signed_in_accounts":["a1"],"current":"a1","ai_selection":true,"draft":"")");
        CHECK(is(bound(window, "Shift+ArrowUp"), WindowCommand::OutputSelection, "previous"));
        CHECK(is(bound(window, "Shift+ArrowDown"), WindowCommand::OutputSelection, "next"));
        CHECK(is(bound(window, "Escape"), WindowCommand::OutputSelection, "dismiss"));
        CHECK(is(bound(window, "Enter"), WindowCommand::OutputSelection, "quote"));
    }
    // A focused AI selection keeps Enter for its quote even with /select in the draft; Command+Enter stays /select's.
    {
        nexus::WindowApplication window;
        describe(host, window, R"("signed_in_accounts":["a1","a2"],"current":"a1","ai_selection":true,"draft":"/select")");
        CHECK(is(bound(window, "Enter"), WindowCommand::OutputSelection, "quote"));
        CHECK(is(bound(window, "Command+Enter"), WindowCommand::AccountMenu, "select"));
    }
    // /select or /switch (the same command, Glenn 2026-11-30: "switching did not work") typed: Enter and Command+Enter open the account menu's select, and the description is accepted.
    for (const char* draft : {"/select", "/select a2@example.test", "/switch", "/switch a2@example.test"}) {
        nexus::WindowApplication window;
        describe(host, window, std::string(R"("signed_in_accounts":["a1","a2"],"current":"a1","ai_selection":false,"draft":")") +
            draft + "\"");
        CHECK(!window.shortcuts.empty());
        CHECK(is(bound(window, "Enter"), WindowCommand::AccountMenu, "select"));
        CHECK(is(bound(window, "Command+Enter"), WindowCommand::AccountMenu, "select"));
    }
    // Signed out with the sign-in reminder's card up, /switch or /select with an email typed (Glenn, 2026-12-01:
    // "/switch glenn.fiedler@gmail.com" never ran): Enter is still the account menu's select, not the card's sign-in
    // and never a send. Plant: guard the account-command block in window.star with `not window.get("account_items")`
    // again.
    for (const char* draft : {"/switch a2@example.test", "/select a2@example.test", "/switch", "/login", "/account"}) {
        nexus::WindowApplication window;
        nexus::SignInAccount account{"a1", "A1", "a1@example.test"};
        const std::string ui = R"({"tabs":[{"kind":"ai","label":"rowan","group":"","type":""}],)"
            R"("dismissed":false,"goal_active":false,"help_visible":false,"output_focused":false,"logout":false,)"
            R"("accounts":[{"name":"a1","label":"a1@example.test"},{"name":"a2","label":"a2@example.test"}],)"
            R"("current":"a1","highlighted":"a1","signed_in_accounts":["a2"],"ai_selection":false,"draft":")" +
            std::string(draft) + "\"}";
        window.update(host, "ai", "", true, false, 0, 1, "", account, false, {}, ui);
        CHECK(!window.shortcuts.empty());
        const std::string verb = std::string(draft).substr(1, std::string(draft).find(' ') - 1);
        const std::string type = verb == "switch" ? "select" : verb;
        CHECK(is(bound(window, "Enter"), WindowCommand::AccountMenu, type));
        CHECK(is(bound(window, "Command+Enter"), WindowCommand::AccountMenu, type));
    }
    // The card up and nothing typed: Enter is still the card's (a Nexus command alone moves it).
    {
        nexus::WindowApplication window;
        nexus::SignInAccount account{"a1", "A1", "a1@example.test"};
        const std::string ui = R"({"tabs":[{"kind":"ai","label":"rowan","group":"","type":""}],)"
            R"("dismissed":false,"goal_active":false,"help_visible":false,"output_focused":false,"logout":false,)"
            R"("accounts":[{"name":"a1","label":"a1@example.test"},{"name":"a2","label":"a2@example.test"}],)"
            R"("current":"a1","highlighted":"a1","signed_in_accounts":["a2"],"ai_selection":false,"draft":""})";
        window.update(host, "ai", "", true, false, 0, 1, "", account, false, {}, ui);
        const auto* enter = bound(window, "Enter");
        CHECK(enter != nullptr && enter->command == WindowCommand::AccountAction && enter->type.starts_with("sign_in:"));
    }
    // Reading keys on an AI tab: Command+F opens the find bar, Command+Shift+C copies a message; Command+G is not taken
    // until the bar is open, and Command+Shift+E folds nothing (a bus message always shows whole).
    {
        nexus::WindowApplication window;
        describe(host, window, R"("signed_in_accounts":["a1","a2"],"current":"a1","ai_selection":false,"draft":"")");
        CHECK(is(bound(window, "Command+F"), WindowCommand::Find, "open"));
        CHECK(bound(window, "Command+G") == nullptr);
        const auto* copy = bound(window, "Command+Shift+C");
        CHECK(copy != nullptr && copy->command == WindowCommand::CopyMessage);
        CHECK(bound(window, "Command+Shift+E") == nullptr);     // a bus message is never folded
        CHECK(is(bound(window, "ArrowUp"), WindowCommand::AccountAction, "switch:a2"));
        CHECK(window.panels.empty() || window.panels.front() != nexus::Panel::Find);
    }
    // The find bar open: its keys win over holding, the selection's Enter and the overlay's Escape; plain arrows stay
    // out of account switching; the bar stands above the transcript.
    {
        nexus::WindowApplication window;
        describe(host, window, R"("signed_in_accounts":["a1","a2"],"current":"a1","ai_selection":true,"find_open":true,"draft":"")");
        CHECK(is(bound(window, "Enter"), WindowCommand::Find, "next"));
        CHECK(is(bound(window, "Shift+Enter"), WindowCommand::Find, "previous"));
        CHECK(is(bound(window, "Command+G"), WindowCommand::Find, "next"));
        CHECK(is(bound(window, "Command+Shift+G"), WindowCommand::Find, "previous"));
        CHECK(is(bound(window, "Escape"), WindowCommand::Find, "close"));
        const auto* up = bound(window, "ArrowUp");
        CHECK(up == nullptr || up->command != WindowCommand::AccountAction);
        CHECK(is(bound(window, "Shift+ArrowUp"), WindowCommand::OutputSelection, "previous"));
        bool findBeforeTranscript = false;
        for (std::size_t i = 0; i + 1 < window.panels.size(); ++i)
            findBeforeTranscript |= window.panels[i] == nexus::Panel::Find && window.panels[i + 1] == nexus::Panel::Transcript;
        CHECK(findBeforeTranscript);
    }
    if (failures != 0) {
        std::fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    std::printf("travel keys: account switching, output selection, /select and the reading keys in the shipped profile\n");
    return 0;
}
