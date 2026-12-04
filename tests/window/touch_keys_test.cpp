// The touch forms of the keys (src/touch_keys.h, docs/policy.md "Touch forms of the keys"), as the shipped profile
// binds the keys (policy/rules/client/window.star with the shipped policy/rules/config.json): each row of the account
// menu runs exactly the binding its key has (Command-H hide mode, Command-M and Command-E the model and effort
// pickers), and a row whose key is not bound is not offered. The window's own reader (window_app.h) reads the rules.
// Plant: map a row to another key's command in kTouchMenuKeys; this test fails. Pure logic: no files, no clock, no
// network.

#include <cstdio>
#include <iterator>
#include <optional>
#include <string>

#include "policy/host.h"
#include "touch_keys.h"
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

bool same(const std::optional<nexus::Shortcut>& touch, const nexus::Shortcut* key) {
    return touch && key && touch->key == key->key && touch->modifiers == key->modifiers &&
           touch->command == key->command && touch->argument == key->argument && touch->type == key->type;
}

void describe(nexus::policy::Host& host, nexus::WindowApplication& window, const char* tab = "ai") {
    const std::string ui = R"({"tabs":[{"kind":"ai","label":"rowan","group":"","type":""}],)"
        R"("dismissed":false,"goal_active":false,"help_visible":false,"output_focused":false,"logout":false,)"
        R"("catalog":{"order":["opus","sonnet"],"models":{"opus":["low","high"],"sonnet":["low"]}},)"
        R"("model":"opus","effort":"high","signed_in_accounts":["a1"],"current":"a1","ai_selection":false,"draft":""})";
    window.update(host, tab, "", true, false, 0, 1, "", {}, false, {}, ui);
}

} // namespace

int main() {
    nexus::policy::Host host("client");
    {
        nexus::WindowApplication window;
        describe(host, window);
        CHECK(!window.shortcuts.empty());
        // Each row runs its own key's binding, and the three are three different keys.
        const struct { const char* action; const char* chord; } rows[] = {
            {"hide_mode", "Command+H"}, {"picker:model", "Command+M"}, {"picker:effort", "Command+E"}};
        for (const auto& row : rows) {
            const auto touch = nexus::touchShortcut(window.shortcuts, row.action);
            if (!same(touch, bound(window, row.chord)))
                std::fprintf(stderr, "the %s row does not run %s's binding\n", row.action, row.chord);
            CHECK(same(touch, bound(window, row.chord)));
        }
        // The menu's order: hide mode, the model, the effort.
        CHECK(std::size(nexus::kTouchMenuKeys) == 3);
        CHECK(nexus::kTouchMenuKeys[0].action == "hide_mode" && nexus::kTouchMenuKeys[1].action == "picker:model" &&
              nexus::kTouchMenuKeys[2].action == "picker:effort");
        // Anything else is no row's.
        CHECK(!nexus::touchShortcut(window.shortcuts, "stop"));
        CHECK(!nexus::touchShortcut(window.shortcuts, ""));
    }
    {
        // A terminal's tab binds no picker key, so it offers no picker row; Command-H stays, on every tab.
        nexus::WindowApplication window;
        describe(host, window, "terminal");
        CHECK(!nexus::touchShortcut(window.shortcuts, "picker:model"));
        CHECK(!nexus::touchShortcut(window.shortcuts, "picker:effort"));
        CHECK(same(nexus::touchShortcut(window.shortcuts, "hide_mode"), bound(window, "Command+H")));
    }
    if (failures) {
        std::fprintf(stderr, "%d touch-keys check(s) failed\n", failures);
        return 1;
    }
    std::printf("touch_keys: all checks passed\n");
    return 0;
}
