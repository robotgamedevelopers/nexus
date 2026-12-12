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
#include <vector>

#include "policy/application.h"
#include "policy/host.h"
#include "style.h"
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
// "keeps Fable as `fable`"): Fable's row is named `fable`; its SDK value, "claude-fable-5-2[1m]", is in `values`, which
// only the driver reads and nothing shows.
const char* kFableCatalog = R"("catalog":{"order":["opus","fable","sonnet","haiku"],)"
    R"("models":{"opus":["low","high"],"fable":["low","high"],"sonnet":["low","high"],"haiku":["low","high"]},)"
    R"("resolved":{"opus":"claude-opus-5-5","fable":"claude-fable-5-2","sonnet":"claude-sonnet-5-5",)"
    R"("haiku":"claude-haiku-5-5"},"values":{"fable":"claude-fable-5-2[1m]"}},"model":"opus","effort":"high")";

// Two Fables of one version that differ by context alone (discovery.test.ts "labels rows of one version by context"):
// each is labelled with its context.
const char* kTwoFablesCatalog = R"("catalog":{"order":["opus","claude-fable-5-2","fable"],)"
    R"("models":{"opus":["low","high"],"claude-fable-5-2":["low","high"],"fable":["low","high"]},)"
    R"("resolved":{"opus":"claude-opus-5-5","claude-fable-5-2":"claude-fable-5-2","fable":"claude-fable-5-2"},)"
    R"("values":{"fable":"claude-fable-5-2[1m]"},)"
    R"x("labels":{"claude-fable-5-2":"fable (standard)","fable":"fable (1M)"}},"model":"opus","effort":"high")x";

// The picker's rows' texts, in order (the title first).
std::vector<std::string> pickerTexts(const nexus::WindowApplication& window) {
    std::vector<std::string> texts;
    if (window.surface.items)
        for (const auto& item : *window.surface.items) texts.push_back(item.text);
    return texts;
}

// Whether any of the window's picker rows or keys holds a "[": an SDK value a person must never see.
bool showsBracket(const nexus::WindowApplication& window) {
    for (const auto& text : pickerTexts(window)) if (text.find('[') != std::string::npos) return true;
    if (window.surface.items)
        for (const auto& item : *window.surface.items) if (item.action.find('[') != std::string::npos) return true;
    for (const auto& s : window.shortcuts) if (s.type.find('[') != std::string::npos) return true;
    return false;
}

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
    // Fable, named `fable`: the picker lists it as "fable → claude-fable-5-2", steps to it from opus, and Enter on it
    // chooses `fable`; no row, action or key holds the SDK value's "[1m]".
    {
        nexus::WindowApplication window;
        describe(host, window, R"("ai_selection":false,"draft":"","choice_kind":"model")", "ai", false, kFableCatalog);
        CHECK(is(bound(window, "Command+M"), WindowCommand::AccountAction, "point:fable"));
        CHECK(is(bound(window, "ArrowDown"), WindowCommand::AccountAction, "point:fable"));
        CHECK((pickerTexts(window) == std::vector<std::string>{"Model", "opus \u2192 claude-opus-5-5", "fable \u2192 claude-fable-5-2",
            "sonnet \u2192 claude-sonnet-5-5", "haiku \u2192 claude-haiku-5-5"}));
        CHECK(!showsBracket(window));
    }
    {
        nexus::WindowApplication window;
        describe(host, window, R"("ai_selection":false,"draft":"","choice_kind":"model","choice_value":"fable")",
                 "ai", false, kFableCatalog);
        CHECK(is(bound(window, "Enter"), WindowCommand::AccountAction, "choose:fable"));
        CHECK(!showsBracket(window));
    }
    // Two Fables of one version, by context: each row shows its label, and still chooses its own name.
    {
        nexus::WindowApplication window;
        describe(host, window, R"("ai_selection":false,"draft":"","choice_kind":"model","choice_value":"fable")",
                 "ai", false, kTwoFablesCatalog);
        CHECK((pickerTexts(window) == std::vector<std::string>{"Model", "opus \u2192 claude-opus-5-5",
            "fable (standard) \u2192 claude-fable-5-2", "fable (1M) \u2192 claude-fable-5-2"}));
        CHECK(is(bound(window, "Enter"), WindowCommand::AccountAction, "choose:fable"));
        CHECK(is(bound(window, "ArrowUp"), WindowCommand::AccountAction, "point:claude-fable-5-2"));
        CHECK(!showsBracket(window));
    }
    // The window's names stay strict: a catalog name with a bracket, a space or a shell metacharacter is no choice it
    // takes, so a description that lists one is refused whole (it keeps none of its keys but the one no rules remove:
    // Command-Escape, the person's stop, window_app.cpp lockStopKey).
    for (const char* bad : {"a b", "x[$(id)]", "x;y", "claude-fable-5-2[1m]"}) {
        const std::string catalog = std::string(R"("catalog":{"order":[")") + bad + R"("],"models":{")" + bad +
            R"(":[]}},"model":"opus","effort":"")";
        nexus::WindowApplication window;
        describe(host, window, R"("ai_selection":false,"draft":"","choice_kind":"model")", "ai", false, catalog.c_str());
        CHECK(window.shortcuts.size() == 1 && window.shortcuts[0].command == WindowCommand::Stop &&
              window.shortcuts[0].key == PrAppKey_Escape && window.shortcuts[0].modifiers == nexus::style::kCommand);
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
