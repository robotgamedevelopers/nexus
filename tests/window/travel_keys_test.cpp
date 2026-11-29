// The MacBook travel keys and commands, as the shipped profile gives them (policy/rules/client/window.star with the
// shipped policy/rules/config.json, no applied bundle), read through the window's own validator (window_app.h): a
// description it rejects keeps none of its keys, so each check below also proves this binary accepts the packaged rules.
//   - ArrowUp / ArrowDown on an empty prompt switch the conversation to the previous / next signed-in account
//     (account_switch_keys), wrapping, and never to the account already in use.
//   - Shift+ArrowUp / Shift+ArrowDown move an AI output selection, and Escape dismisses it (output_selection_keys).
//   - /select, typed, binds Enter and Command+Enter to the account menu's select ("account_menu", "select").
//   - With a draft typed, plain arrows stay the prompt's (no account switch).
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
    }
    // /select typed: Enter and Command+Enter open the account menu's select, and the description is accepted.
    for (const char* draft : {"/select", "/select a2@example.test"}) {
        nexus::WindowApplication window;
        describe(host, window, std::string(R"("signed_in_accounts":["a1","a2"],"current":"a1","ai_selection":false,"draft":")") +
            draft + "\"");
        CHECK(!window.shortcuts.empty());
        CHECK(is(bound(window, "Enter"), WindowCommand::AccountMenu, "select"));
        CHECK(is(bound(window, "Command+Enter"), WindowCommand::AccountMenu, "select"));
    }
    if (failures != 0) {
        std::fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    std::printf("travel keys: account switching, output selection and /select in the shipped profile\n");
    return 0;
}
