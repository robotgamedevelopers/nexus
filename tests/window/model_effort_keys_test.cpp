// The model and effort keys, as the shipped profile gives them (policy/rules/client/window.star with the shipped
// policy/rules/config.json, no applied bundle), read through the window's own validator (window_app.h): a description it
// rejects keeps none of its keys, so each check below also proves this binary accepts the packaged rules.
//   - Command+M and Command+E on an AI's open prompt open the model and effort pickers ("account_action",
//     "picker:model" / "picker:effort"), whatever the draft holds (the window keeps the draft: view.cpp).
//   - With a picker open, a repeat of its own key steps to the next choice, wrapping ("point:<next>"); the other key
//     changes to the other picker.
//   - Neither key is bound on a terminal tab, while the account picker is open, or when the fork's model_effort_keys
//     turns them off; and they leave the travel keys (account_switch_keys, output_selection_keys) as they are.
//   - /help lists both keys.
// Pure logic: no files, no clock, no network.

#include <cstdio>
#include <string>

#include "policy/application.h"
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

// The catalog a Claude session advertises: three models, each with its efforts.
const char* kCatalog = R"("catalog":{"order":["opus","sonnet","haiku"],)"
    R"("models":{"opus":["low","medium","high"],"sonnet":["low","high"],"haiku":[]}},"model":"sonnet","effort":"high")";

// The catalog Claude's driver writes from the rows supportedModels() gives with Fable (drivers/claude discovery.test.ts
// "keeps Fable"): Fable's value is its 1M-context variant, with a bracketed suffix.
const char* kFableCatalog = R"("catalog":{"order":["opus","claude-fable-5-2[1m]","sonnet","haiku"],)"
    R"("models":{"opus":["low","high"],"claude-fable-5-2[1m]":["low","high"],"sonnet":["low","high"],"haiku":["low","high"]},)"
    R"("resolved":{"opus":"claude-opus-5-5","claude-fable-5-2[1m]":"claude-fable-5-2","sonnet":"claude-sonnet-5-5",)"
    R"("haiku":"claude-haiku-5-5"}},"model":"opus","effort":"high")";

void describe(nexus::policy::Host& host, nexus::WindowApplication& window, const std::string& extra,
              const char* tab = "ai", bool pickerOpen = false, const char* catalog = kCatalog) {
    const std::string ui = R"({"tabs":[{"kind":"ai","label":"rowan","group":"","type":""}],)"
        R"("dismissed":false,"goal_active":false,"help_visible":false,"output_focused":false,"logout":false,)" +
        std::string(catalog) + "," + extra + "}";
    window.update(host, tab, "", true, false, 0, 1, "", {}, pickerOpen, {}, ui);
}

} // namespace

int main() {
    using nexus::WindowCommand;
    nexus::policy::Host host("client");

    // Nothing typed, or a draft typed: the keys open the pickers either way.
    for (const char* draft : {"", "half a thought"}) {
        nexus::WindowApplication window;
        describe(host, window, std::string(R"("signed_in_accounts":["a1","a2"],"current":"a1","ai_selection":false,"draft":")") +
            draft + "\"");
        CHECK(!window.shortcuts.empty());
        CHECK(is(bound(window, "Command+M"), WindowCommand::AccountAction, "picker:model"));
        CHECK(is(bound(window, "Command+E"), WindowCommand::AccountAction, "picker:effort"));
        CHECK(is(bound(window, "Command+Escape"), WindowCommand::Stop, ""));
    }
    // The travel keys are untouched: ArrowUp/Down are bound to nothing on an empty prompt (no fast account switch,
    // Glenn 2026-12-02), and Command-Option-Up/Down stay the transcript's top and bottom.
    {
        nexus::WindowApplication window;
        describe(host, window, R"("signed_in_accounts":["a1","a2"],"current":"a1","ai_selection":false,"draft":"")");
        CHECK(bound(window, "ArrowDown") == nullptr);
        CHECK(is(bound(window, "Command+Option+ArrowDown"), WindowCommand::ScrollTranscript, "bottom"));
    }
    // The model picker open on sonnet: Command+M steps to haiku, and from haiku wraps to opus; Command+E changes to
    // the effort picker; the arrows still point and Escape closes.
    {
        nexus::WindowApplication window;
        describe(host, window, R"("ai_selection":false,"draft":"","choice_kind":"model")");
        CHECK(is(bound(window, "Command+M"), WindowCommand::AccountAction, "point:haiku"));
        CHECK(is(bound(window, "Command+E"), WindowCommand::AccountAction, "picker:effort"));
        CHECK(is(bound(window, "ArrowDown"), WindowCommand::AccountAction, "point:haiku"));
        CHECK(is(bound(window, "Escape"), WindowCommand::AccountAction, "picker:close"));
    }
    {
        nexus::WindowApplication window;
        describe(host, window, R"("ai_selection":false,"draft":"","choice_kind":"model","choice_value":"haiku")");
        CHECK(is(bound(window, "Command+M"), WindowCommand::AccountAction, "point:opus"));
    }
    // Fable, whose value ends in "[1m]": the window takes the picker's rows and keys (window_app.cpp modelValue), so
    // the picker lists it beside what it resolves to and steps to it from opus, and Enter on it chooses it.
    {
        nexus::WindowApplication window;
        describe(host, window, R"("ai_selection":false,"draft":"","choice_kind":"model")", "ai", false, kFableCatalog);
        CHECK(is(bound(window, "Command+M"), WindowCommand::AccountAction, "point:claude-fable-5-2[1m]"));
        CHECK(is(bound(window, "ArrowDown"), WindowCommand::AccountAction, "point:claude-fable-5-2[1m]"));
        CHECK(window.surface.items.has_value());
        bool listed = false;
        if (window.surface.items)
            for (const auto& item : *window.surface.items)
                listed |= item.action == "choose:claude-fable-5-2[1m]" && item.text == "claude-fable-5-2[1m] \u2192 claude-fable-5-2";
        CHECK(listed);
    }
    {
        nexus::WindowApplication window;
        describe(host, window, R"("ai_selection":false,"draft":"","choice_kind":"model","choice_value":"claude-fable-5-2[1m]")",
                 "ai", false, kFableCatalog);
        CHECK(is(bound(window, "Enter"), WindowCommand::AccountAction, "choose:claude-fable-5-2[1m]"));
    }
    // The name stays strict: a value with a space, a shell metacharacter or a bracket other than one closing suffix is
    // no choice the window takes, so a description that lists one is refused whole (it keeps none of its keys).
    for (const char* bad : {"a b", "x[$(id)]", "x;y", "x[1m]y", "x[]", "x[1m][2m]"}) {
        const std::string catalog = std::string(R"("catalog":{"order":[")") + bad + R"("],"models":{")" + bad +
            R"(":[]}},"model":"opus","effort":"")";
        nexus::WindowApplication window;
        describe(host, window, R"("ai_selection":false,"draft":"","choice_kind":"model")", "ai", false, catalog.c_str());
        CHECK(window.shortcuts.empty());
    }
    // The effort picker open on sonnet's high: Command+E wraps to low; Command+M changes to the model picker.
    {
        nexus::WindowApplication window;
        describe(host, window, R"("ai_selection":false,"draft":"","choice_kind":"effort")");
        CHECK(is(bound(window, "Command+E"), WindowCommand::AccountAction, "point:low"));
        CHECK(is(bound(window, "Command+M"), WindowCommand::AccountAction, "picker:model"));
    }
    // A terminal tab, and an open account picker, take neither key.
    {
        nexus::WindowApplication window;
        describe(host, window, R"("ai_selection":false,"draft":"")", "terminal");
        CHECK(!is(bound(window, "Command+M"), WindowCommand::AccountAction, "picker:model"));
        CHECK(!is(bound(window, "Command+E"), WindowCommand::AccountAction, "picker:effort"));
    }
    {
        nexus::WindowApplication window;
        describe(host, window, R"("ai_selection":false,"draft":"")", "ai", true);
        CHECK(!is(bound(window, "Command+M"), WindowCommand::AccountAction, "picker:model"));
    }
    // /help lists both keys.
    {
        const std::string text = "/help", ai = "rowan", model = "m";
        const nexus::policy::MessageState state{text, ai, model, 0, false};
        nexus::policy::MessagePlan plan;
        std::string why;
        CHECK(nexus::policy::messagePlan(host, {}, true, "Enter", state, plan, why));
        CHECK(plan.delivery == nexus::policy::Delivery::Help);
        const std::string sheet = host.decide({}, "app.help", "{}", why);
        CHECK(why.empty());
        CHECK(sheet.find("\"Command+M\"") != std::string::npos);
        CHECK(sheet.find("\"Command+E\"") != std::string::npos);
    }
    if (failures != 0) {
        std::fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    std::printf("model and effort keys: Command+M and Command+E open and step the pickers in the shipped profile\n");
    return 0;
}
