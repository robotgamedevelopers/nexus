// The MacBook travel keys and commands, as the shipped profile gives them (policy/rules/client/window.star with the
// shipped policy/rules/config.json, no applied bundle), read through the window's own validator (window_app.h): a
// description it rejects keeps none of its keys, so each check below also proves this binary accepts the packaged rules.
//   - No key switches the account (Glenn, 2026-12-02: "I want to remove the fast up/down switching. It's too easy for
//     a casual user to accidentally do it, unintended."): account_switch_keys is empty in the shipped config, so plain
//     Up/Down are the prompt's in every state, with a draft typed (single line or several, the prompt focused or an
//     AI message clicked) or none, and Command+Up/Down stay the transcript's top and bottom (Glenn, 2026-12-02: "we
//     cant use cmd-up/down because that top/bottom of output window").
//   - A person may bind keys for the previous / next account themselves (account_switch_keys in their layer): those
//     switch on an empty prompt only, wrapping and never to the account in use, and never while the draft holds any
//     text, whatever has the focus; the help sheet lists what is bound, and nothing when nothing is.
//   - Shift+ArrowUp / Shift+ArrowDown move an AI output selection, Escape dismisses it and Enter quotes it into the
//     prompt (output_selection_keys), ahead of /select's Enter.
//   - /select, typed, binds Enter and Command+Enter to the account menu's select ("account_menu", "select").
//   - Command+F opens the find bar (find_keys); while it is open Enter / Shift+Enter and Command+G / Command+Shift+G
//     step through its matches and Escape closes it (find_bar_keys), and plain arrows switch no account.
//   - Command+Shift+C copies a message (copy_message_keys).
// Pure logic: no files, no clock, no network. tests/window/test_account_menu.cpp drives /select through the window.

#include <algorithm>
#include <cstdio>
#include <string>

#include "help_sheet.h"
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
void describe(nexus::policy::Host& host, nexus::WindowApplication& window, const std::string& extra,
              bool outputFocused = false) {
    const std::string ui = R"({"tabs":[{"kind":"ai","label":"rowan","group":"","type":""}],)"
        R"("dismissed":false,"goal_active":false,"help_visible":false,"logout":false,"output_focused":)" +
        std::string(outputFocused ? "true," : "false,") + extra + "}";
    window.update(host, "ai", "", true, false, 0, 1, "", {}, false, {}, ui);
}

// Any binding that switches the account, or null.
const nexus::Shortcut* anySwitch(const nexus::WindowApplication& window) {
    for (const auto& s : window.shortcuts)
        if (s.command == nexus::WindowCommand::AccountAction && s.type.starts_with("switch:")) return &s;
    return nullptr;
}

// The help sheet's row with this id, or null.
const nexus::HelpRow* helpRow(const nexus::HelpSheet& sheet, const std::string& id) {
    for (const auto& section : sheet.sections)
        for (const auto& group : section.groups)
            for (const auto& row : group.rows)
                if (row.id == id) return &row;
    return nullptr;
}

// A draft as the ui object's JSON string.
std::string draftField(const std::string& draft) {
    std::string out = R"("draft":")";
    for (char c : draft) out += c == '\n' ? std::string("\\n") : std::string(1, c);
    return out + "\"";
}

// The drafts a person edits: one line, several lines (caret anywhere: the window does not know it, so none may switch).
const char* const kDrafts[] = {"hello", "first line\nsecond line", "a\nb\nc", " "};

} // namespace

int main() {
    using nexus::WindowCommand;
    nexus::policy::Host host("client");

    // Glenn's case first (2026-12-02, "I just did it now trying to edit text"): text in the prompt and an AI message
    // clicked before (output_focused: the click left the prompt dismissed, and on macOS nothing put it back while he
    // edited). The shipped rules bound plain Up/Down to the switch there whatever the draft held. Now no key switches
    // the account with text in the prompt, focused or not, on one line or several: Up/Down are the text area's (Prax
    // moves the caret a line, and on the first or last line to the start or end of the text).
    for (const char* draft : kDrafts) {
        for (bool focusedOutput : {true, false}) {
            for (bool selection : {true, false}) {
                nexus::WindowApplication window;
                describe(host, window, std::string(R"("signed_in_accounts":["a1","a2","a3"],"current":"a2","ai_selection":)") +
                    (selection ? "true," : "false,") + draftField(draft), focusedOutput);
                CHECK(!window.shortcuts.empty());
                CHECK(anySwitch(window) == nullptr);
                CHECK(bound(window, "ArrowUp") == nullptr);
                CHECK(bound(window, "ArrowDown") == nullptr);
            }
        }
    }
    // Nothing typed, the prompt focused or an AI message clicked: still no key switches (the fast switch is gone from
    // the defaults); plain Up/Down are left to the prompt, and Command+Up/Down scroll to the transcript's top and bottom.
    for (bool focusedOutput : {false, true}) {
        nexus::WindowApplication window;
        describe(host, window, R"("signed_in_accounts":["a1","a2","a3"],"current":"a2","ai_selection":false,"draft":"")",
                 focusedOutput);
        CHECK(!window.shortcuts.empty());
        CHECK(anySwitch(window) == nullptr);
        CHECK(bound(window, "ArrowUp") == nullptr);
        CHECK(bound(window, "ArrowDown") == nullptr);
        CHECK(is(bound(window, "Command+ArrowUp"), WindowCommand::ScrollTranscript, "top"));
        CHECK(is(bound(window, "Command+ArrowDown"), WindowCommand::ScrollTranscript, "bottom"));
    }
    // The help sheet names no account-switch key when none is bound. Up/Down as the prompt's line keys and the picker's
    // keys stay bound but are left off the sheet as keys anyone would guess (help.unlisted, #616): they are its
    // unlisted chords, never an account switch.
    {
        nexus::HelpSheet sheet;
        std::string why;
        CHECK(nexus::helpSheetOf(host, sheet, why) && why.empty());
        CHECK(helpRow(sheet, "account_switch") == nullptr);
        CHECK(helpRow(sheet, "line_move") == nullptr && helpRow(sheet, "picker") == nullptr);
        const auto unlisted = [&](const char* chord) {
            return std::count(sheet.unlisted.begin(), sheet.unlisted.end(), std::string(chord));
        };
        CHECK(unlisted("ArrowUp") >= 2 && unlisted("ArrowDown") >= 2);
    }
    // A person's own keys for the previous and next account (account_switch_keys in their layer, docs/ui-configuration.md
    // "Keys for the previous and next account"): they switch on an empty prompt, wrapping, never to the account in use;
    // with text in the draft they are not bound, whatever has the focus; the help sheet lists exactly them.
    for (const char* layer : {R"({"version":1,"settings":{"account_switch_keys":{"Control+Alt+ArrowUp":-1,"Control+Alt+ArrowDown":1}}})",
                              R"({"version":1,"settings":{"account_switch_keys":{"ArrowUp":-1,"ArrowDown":1}}})"}) {
        nexus::policy::Host custom("client");
        std::string why;
        CHECK(custom.adoptLayer("policy.bundle.json", layer, why) != 0 && why.empty());
        const bool plain = std::string(layer).find("Control") == std::string::npos;
        const char* up = plain ? "ArrowUp" : "Control+Alt+ArrowUp";
        const char* down = plain ? "ArrowDown" : "Control+Alt+ArrowDown";
        {
            nexus::WindowApplication window;
            describe(custom, window, R"("signed_in_accounts":["a1","a2","a3"],"current":"a2","ai_selection":false,"draft":"")");
            CHECK(is(bound(window, up), WindowCommand::AccountAction, "switch:a1"));
            CHECK(is(bound(window, down), WindowCommand::AccountAction, "switch:a3"));
            CHECK(is(bound(window, "Command+ArrowUp"), WindowCommand::ScrollTranscript, "top"));
            CHECK(is(bound(window, "Command+ArrowDown"), WindowCommand::ScrollTranscript, "bottom"));
        }
        {
            nexus::WindowApplication window;
            describe(custom, window, R"("signed_in_accounts":["a1","a2","a3"],"current":"a3","ai_selection":false,"draft":"")");
            CHECK(is(bound(window, down), WindowCommand::AccountAction, "switch:a1"));
            CHECK(is(bound(window, up), WindowCommand::AccountAction, "switch:a2"));
        }
        {
            nexus::WindowApplication window;
            describe(custom, window, R"("signed_in_accounts":["a1"],"current":"a1","ai_selection":false,"draft":"")");
            CHECK(anySwitch(window) == nullptr);
        }
        for (const char* draft : kDrafts) {
            for (bool focusedOutput : {true, false}) {
                nexus::WindowApplication window;
                describe(custom, window, R"("signed_in_accounts":["a1","a2","a3"],"current":"a2","ai_selection":false,)" +
                    draftField(draft), focusedOutput);
                CHECK(!window.shortcuts.empty());
                CHECK(anySwitch(window) == nullptr);
            }
        }
        nexus::HelpSheet sheet;
        CHECK(nexus::helpSheetOf(custom, sheet, why) && why.empty());
        const auto* row = helpRow(sheet, "account_switch");
        CHECK(row != nullptr && row->chords == std::vector<std::string>({up, down}));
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
    // /select typed, alone or with an account (Glenn, 2026-12-02: "Standardize on /select <account>", "remove switch"): Enter and Command+Enter open the account menu's select, and the description is accepted.
    for (const char* draft : {"/select", "/select a2@example.test"}) {
        nexus::WindowApplication window;
        describe(host, window, std::string(R"("signed_in_accounts":["a1","a2"],"current":"a1","ai_selection":false,"draft":")") +
            draft + "\"");
        CHECK(!window.shortcuts.empty());
        CHECK(is(bound(window, "Enter"), WindowCommand::AccountMenu, "select"));
        CHECK(is(bound(window, "Command+Enter"), WindowCommand::AccountMenu, "select"));
    }
    // Signed out with the sign-in reminder's card up, /select with an email typed (Glenn, 2026-12-01:
    // "/switch glenn.fiedler@gmail.com" never ran): Enter is still the account menu's select, not the card's sign-in
    // and never a send. Plant: guard the account-command block in window.star with `not window.get("account_items")`
    // again.
    for (const char* draft : {"/select a2@example.test", "/select", "/login", "/account"}) {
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
        CHECK(anySwitch(window) == nullptr);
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
    std::printf("travel keys: no key switches the account by default, a person's own switch keys, output selection, "
                "/select and the reading keys\n");
    return 0;
}
