// Typing never waits on the client rules (Glenn, 2026-12-02: "every effect and sound should be triggered
// *immediately*" / "the only thing more painful, is a blocking where inputs can't be applied."). The shipped
// window.star says its app.window answer reads a draft whose first character is neither "/" nor whitespace only as
// "not empty" (draft_commands_only), so WindowApplication::update asks the rules again for a keystroke into such a draft
// only when it starts or stops being one:
//   - a plain character typed into a plain draft runs no Starlark (policy::Host::decisions counts every evaluation);
//   - the answer kept is the one a fresh window computes for that draft: shortcuts, panels and prompt_command alike;
//   - a draft that starts with "/" or whitespace (Unicode's too: a no-break space) is asked about on every keystroke,
//     so the /model, /effort and /select Tab completions and the /select and /account Enter bindings are as they were;
//   - Enter, Command+Enter and Command+Shift+Enter are decided on the press by app.prompt_key, one evaluation each, with
//     the plans they had (tests/policy/take_queue.cpp holds every row of the table).
// Pure logic: the packaged rules, no files, no clock, no network.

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

const std::string kUi = R"({"tabs":[{"kind":"ai","label":"rowan","group":"","type":""}],)"
    R"("dismissed":false,"goal_active":false,"help_visible":false,"output_focused":false,"logout":false,)"
    R"("signed_in_accounts":["a@example.com","b@example.com"],"current":"a@example.com",)"
    R"("login_accounts":["a@example.com","b@example.com"],)"
    R"("catalog":{"order":["opus","sonnet"],"models":{"opus":["low","high"],"sonnet":["low"]}},)"
    R"("model":"sonnet","effort":"low"})";

void describe(nexus::policy::Host& host, nexus::WindowApplication& window, const std::string& draft) {
    window.update(host, "ai", "", true, false, 0, 1, "", {}, false, {}, kUi, nullptr, &draft);
}

bool sameShortcuts(const nexus::WindowApplication& a, const nexus::WindowApplication& b) {
    if (a.shortcuts.size() != b.shortcuts.size()) return false;
    for (std::size_t i = 0; i < a.shortcuts.size(); ++i) {
        const auto& x = a.shortcuts[i];
        const auto& y = b.shortcuts[i];
        if (x.key != y.key || x.modifiers != y.modifiers || x.command != y.command || x.argument != y.argument ||
                x.type != y.type)
            return false;
    }
    return true;
}

// What the window shows for `draft` is what a window that never saw another draft shows for it.
bool asFresh(const nexus::WindowApplication& window, const std::string& draft) {
    nexus::policy::Host host("client");
    nexus::WindowApplication fresh;
    describe(host, fresh, draft);
    return sameShortcuts(window, fresh) && window.panels == fresh.panels &&
        window.surface.promptCommand == fresh.surface.promptCommand &&
        window.surface.draftCommandsOnly == fresh.surface.draftCommandsOnly;
}

bool hasTabCompletion(const nexus::WindowApplication& window) {
    PrAppKey key{};
    PrAppModifierFlags modifiers{};
    if (!nexus::uiChord("Tab", key, modifiers)) return false;
    for (const auto& s : window.shortcuts)
        if (s.key == key && s.modifiers == modifiers && s.command == nexus::WindowCommand::ReplaceDraft) return true;
    return false;
}

} // namespace

int main() {
    nexus::policy::Host host("client");
    nexus::WindowApplication window;

    describe(host, window, "");
    CHECK(window.surface.draftCommandsOnly);   // the shipped rules say it
    CHECK(asFresh(window, ""));

    // The first character makes the draft plain: asked once.
    auto before = host.decisions();
    describe(host, window, "h");
    CHECK(host.decisions() == before + 1);
    CHECK(asFresh(window, "h"));

    // Every further plain keystroke: no Starlark at all, and the window is what it would be.
    before = host.decisions();
    std::string draft = "h";
    for (const char c : std::string("ello, world. This is a long prompt typed one key at a time ")) {
        draft += c;
        describe(host, window, draft);
    }
    draft += "\xc3\xa9t\xc3\xa9 \xe6\x97\xa5\xe6\x9c\xac";   // UTF-8 inside a plain draft
    describe(host, window, draft);
    CHECK(host.decisions() == before);
    CHECK(asFresh(window, draft));
    CHECK(!window.surface.promptCommand);
    // A plain draft that starts with a non-ASCII letter is plain too.
    describe(host, window, "\xc3\xa9");
    before = host.decisions();
    describe(host, window, "\xc3\xa9t\xc3\xa9");
    CHECK(host.decisions() == before);

    // Emptied: asked again (the account keys bind on an empty prompt only).
    before = host.decisions();
    describe(host, window, "");
    CHECK(host.decisions() == before + 1);
    CHECK(asFresh(window, ""));

    // A command draft is read whole: every keystroke asks, and the Tab completion follows it.
    for (const std::string typed : {"/", "/m", "/mo", "/model", "/model ", "/model o", "/model op", "/select ",
             "/select a", "/account", "/logout"}) {
        before = host.decisions();
        describe(host, window, typed);
        CHECK(host.decisions() == before + 1);
        CHECK(asFresh(window, typed));
    }
    describe(host, window, "/model o");
    CHECK(hasTabCompletion(window));
    describe(host, window, "/select a");
    CHECK(hasTabCompletion(window));
    CHECK(window.surface.promptCommand);

    // From a command back to plain text (the slash deleted): asked once, then nothing more.
    describe(host, window, "/x");
    before = host.decisions();
    describe(host, window, "x");
    CHECK(host.decisions() == before + 1);
    CHECK(!hasTabCompletion(window) && asFresh(window, "x"));
    describe(host, window, "xy");
    CHECK(host.decisions() == before + 1);

    // Whitespace first, ASCII or not, is read: " /model o" and a no-break space before /model are commands to split().
    for (const std::string typed : {" ", " /", " /model", "\t/model o", "\xc2\xa0/model", "\xe3\x80\x80/model"}) {
        before = host.decisions();
        describe(host, window, typed);
        CHECK(host.decisions() == before + 1);
        CHECK(asFresh(window, typed));
    }

    // Nothing but the draft changed: asking again with the same draft runs nothing (as before this change).
    describe(host, window, "same");
    before = host.decisions();
    describe(host, window, "same");
    CHECK(host.decisions() == before);

    // Enter and its chords are decided on the press, one evaluation each, with the plans they had.
    using nexus::policy::Delivery;
    const auto press = [&](const char* key, const std::string& text, std::size_t queued, bool busy, bool held,
                           Delivery& delivery, bool& nudge, bool& interrupt) {
        const std::string ai = "rowan", model = "m";
        nexus::policy::MessageState state{text, ai, model, queued, busy};
        state.held = held;
        nexus::policy::MessagePlan plan;
        std::string why;
        const auto was = host.decisions();
        CHECK(nexus::policy::messagePlan(host, {}, true, key, state, plan, why) && why.empty());
        CHECK(host.decisions() == was + 1);
        delivery = plan.delivery;
        nudge = plan.nudge;
        interrupt = plan.interrupt;
    };
    Delivery d{};
    bool nudge = false, interrupt = false;
    press("Enter", "more", 2, true, false, d, nudge, interrupt);
    CHECK(d == Delivery::Hold && !nudge);
    press("Enter", "", 2, true, false, d, nudge, interrupt);
    CHECK(d == Delivery::TakeQueue && nudge);
    press("Command+Enter", "", 0, true, true, d, nudge, interrupt);
    CHECK(d == Delivery::Release && nudge && interrupt);
    press("Command+Enter", "more", 0, true, false, d, nudge, interrupt);
    CHECK(d == Delivery::Release && !nudge && !interrupt);
    press("Command+Shift+Enter", "now", 0, true, false, d, nudge, interrupt);
    CHECK(d == Delivery::Release && nudge && interrupt);
    press("Command+Shift+Enter", "now", 0, false, false, d, nudge, interrupt);
    // Idle: the force full send is cosmetic, the nudge with nothing to interrupt (AGENTS.md, LOCKED table; #724).
    CHECK(d == Delivery::Release && nudge && !interrupt);

    if (failures != 0) {
        std::fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    std::printf("keystroke rules: a plain keystroke runs no Starlark; commands and Enter are decided as before\n");
    return 0;
}
