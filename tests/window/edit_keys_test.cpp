// Mac mode (edit_keys.h; ui_flags.mac_mode; Glenn, 2026-12-02: "I would like a mode personally (mac mode), where on
// windows and PC, all editing uses ALT instead of CTRL", "Make it on by default."), chord by chord, with the setting on
// and off, for the platform values "linux" and "windows", and "macos" as the reference it never changes:
//   - a focused text field's keys (editKey): with mac mode on, Alt (the key left of space) edits as the Mac's Command
//     and the Windows (Super) key as Option, and Control's editing letters do nothing; off, Control edits as on a PC,
//     Control+Y redoes, and Alt or Super edit nothing; on macOS every key passes as it came;
//   - the copy of the transcript's selection (outputCopyModifiers): the mode's editing key;
//   - the shipped policy (client/window.star with policy/rules/config.json, the setting turned off in a person's layer):
//     mac mode on by default; the prompt's copy, cut and paste keys on Command (Alt) with it, Control's without on a
//     PC and Command's on a Mac; and nexus's own chords on Command in every mode and platform, ahead of the field's
//     keys as on macOS: Command-Left/Right switch tabs, Command-Up/Down (and Control-Up/Down) go to the transcript's
//     top and bottom, Command-Backspace/Delete clear the prompt, Command-Shift-Left/Right select to the prompt's ends.
// Pure logic: no files written, no clock, no sockets, no network.

#include <cstdio>
#include <string>
#include <vector>

#include "edit_keys.h"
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

using nexus::EditKey;
using nexus::EditKeyAction;

constexpr PrAppModifierFlags kNone = 0;
constexpr PrAppModifierFlags kAlt = PrAppModifierFlag_Alt;
constexpr PrAppModifierFlags kSuper = PrAppModifierFlag_Super;
constexpr PrAppModifierFlags kCtrl = PrAppModifierFlag_Control;
constexpr PrAppModifierFlags kShift = PrAppModifierFlag_Shift;

EditKey pass() { return {}; }
EditKey drop() { return {EditKeyAction::Drop, 0}; }
EditKey as(PrAppModifierFlags modifiers) { return {EditKeyAction::Rewrite, modifiers}; }

// One chord as a PC keyboard sends it (Alt left of space, Super left of that), and what the field gets.
struct Row {
    const char* chord;   // as the person presses it on a PC keyboard
    PrAppKey key;
    PrAppModifierFlags modifiers;
    EditKey on, off;     // mac mode on, off
};

const Row kRows[] = {
    // Mac Command, by position: Alt.
    {"Alt+A (select all)", PrAppKey('A'), kAlt, as(kSuper), drop()},
    {"Alt+C (copy)", PrAppKey('C'), kAlt, as(kSuper), drop()},
    {"Alt+X (cut)", PrAppKey('X'), kAlt, as(kSuper), drop()},
    {"Alt+V (paste)", PrAppKey('V'), kAlt, as(kSuper), drop()},
    {"Alt+Z (undo)", PrAppKey('Z'), kAlt, as(kSuper), drop()},
    {"Alt+Shift+Z (redo)", PrAppKey('Z'), kAlt | kShift, as(kSuper | kShift), drop()},
    {"Alt+Left (line start)", PrAppKey_Left, kAlt, as(kSuper), drop()},
    {"Alt+Right (line end)", PrAppKey_Right, kAlt, as(kSuper), drop()},
    {"Alt+Shift+Left (select to line start)", PrAppKey_Left, kAlt | kShift, as(kSuper | kShift), drop()},
    {"Alt+Up (text start)", PrAppKey_Up, kAlt, as(kSuper), drop()},
    {"Alt+Down (text end)", PrAppKey_Down, kAlt, as(kSuper), drop()},
    {"Alt+Backspace", PrAppKey_Backspace, kAlt, as(kSuper), drop()},
    {"Alt+Delete", PrAppKey_Delete, kAlt, as(kSuper), drop()},
    {"Alt+Home", PrAppKey_Home, kAlt, as(kSuper), drop()},
    // Mac Option, by position: the Windows (Super) key.
    {"Super+Left (word left)", PrAppKey_Left, kSuper, as(kAlt), drop()},
    {"Super+Right (word right)", PrAppKey_Right, kSuper, as(kAlt), drop()},
    {"Super+Shift+Right (select word)", PrAppKey_Right, kSuper | kShift, as(kAlt | kShift), drop()},
    {"Super+Backspace (delete word)", PrAppKey_Backspace, kSuper, as(kAlt), drop()},
    {"Super+Delete (delete word after)", PrAppKey_Delete, kSuper, as(kAlt), drop()},
    // Both, by position: Command-Option.
    {"Alt+Super+Left", PrAppKey_Left, kAlt | kSuper, as(kAlt | kSuper), drop()},
    // Control's editing acts: none on a Mac, a PC's without mac mode.
    {"Ctrl+A", PrAppKey('A'), kCtrl, drop(), pass()},
    {"Ctrl+C", PrAppKey('C'), kCtrl, drop(), pass()},
    {"Ctrl+X", PrAppKey('X'), kCtrl, drop(), pass()},
    {"Ctrl+V", PrAppKey('V'), kCtrl, drop(), pass()},
    {"Ctrl+Z", PrAppKey('Z'), kCtrl, drop(), pass()},
    {"Ctrl+Shift+Z", PrAppKey('Z'), kCtrl | kShift, drop(), pass()},
    {"Ctrl+Y (a PC's redo)", PrAppKey('Y'), kCtrl, drop(), as(kCtrl | kShift)},
    // Control's word step: Prax's on every platform, so as on macOS with mac mode, and a PC's without.
    {"Ctrl+Left", PrAppKey_Left, kCtrl, pass(), pass()},
    {"Ctrl+Right", PrAppKey_Right, kCtrl, pass(), pass()},
    {"Ctrl+Backspace", PrAppKey_Backspace, kCtrl, pass(), pass()},
    {"Ctrl+Delete", PrAppKey_Delete, kCtrl, pass(), pass()},
    {"Ctrl+Home", PrAppKey_Home, kCtrl, pass(), pass()},
    // Unmodified and Shift keys: the field's own, in every mode.
    {"Left", PrAppKey_Left, kNone, pass(), pass()},
    {"Shift+Right", PrAppKey_Right, kShift, pass(), pass()},
    {"Home", PrAppKey_Home, kNone, pass(), pass()},
    {"End", PrAppKey_End, kNone, pass(), pass()},
    {"Backspace", PrAppKey_Backspace, kNone, pass(), pass()},
    {"Shift+A (a capital)", PrAppKey('A'), kShift, pass(), pass()},
    // Keys that are not editing keys: never touched (nexus's chords on them route as they are).
    {"Alt+T", PrAppKey('T'), kAlt, pass(), pass()},
    {"Alt+Enter", PrAppKey_Enter, kAlt, pass(), pass()},
    {"Ctrl+R", PrAppKey('R'), kCtrl, pass(), pass()},
    {"Super+Tab", PrAppKey_Tab, kSuper, pass(), pass()},
};

bool same(const EditKey& a, const EditKey& b) {
    return a.action == b.action && (a.action != EditKeyAction::Rewrite || a.modifiers == b.modifiers);
}

const char* name(const EditKey& e) {
    return e.action == EditKeyAction::Pass ? "pass" : e.action == EditKeyAction::Drop ? "drop" : "rewrite";
}

int chordChecks = 0;

void fieldKeys() {
    for (const char* platform : {"linux", "windows"}) {
        for (const Row& row : kRows) {
            for (const bool macMode : {true, false}) {
                const EditKey got = nexus::editKey(platform, macMode, row.key, row.modifiers);
                const EditKey& want = macMode ? row.on : row.off;
                ++chordChecks;
                if (!same(got, want)) {
                    std::fprintf(stderr, "%s, mac mode %s, %s: got %s %u, want %s %u\n", platform, macMode ? "on" : "off",
                        row.chord, name(got), unsigned(got.modifiers), name(want), unsigned(want.modifiers));
                    ++failures;
                }
                // Caps Lock rides along and changes nothing.
                const EditKey caps = nexus::editKey(platform, macMode, row.key,
                    PrAppModifierFlags(row.modifiers | PrAppModifierFlag_CapsLock));
                CHECK(caps.action == want.action);
                if (want.action == EditKeyAction::Rewrite)
                    CHECK(caps.modifiers == PrAppModifierFlags(want.modifiers | PrAppModifierFlag_CapsLock));
            }
        }
    }
    // A Mac's keys (and an iPad's) pass as they came in both modes: the setting does nothing there.
    for (const char* platform : {"macos", "ios"})
        for (const Row& row : kRows)
            for (const bool macMode : {true, false}) {
                ++chordChecks;
                CHECK(nexus::editKey(platform, macMode, row.key, row.modifiers).action == EditKeyAction::Pass);
            }
}

void outputCopy() {
    for (const char* platform : {"linux", "windows"}) {
        CHECK(nexus::outputCopyModifiers(platform, true, kAlt));
        CHECK(!nexus::outputCopyModifiers(platform, true, kCtrl));
        CHECK(!nexus::outputCopyModifiers(platform, true, kSuper));
        CHECK(nexus::outputCopyModifiers(platform, false, kCtrl));
        CHECK(!nexus::outputCopyModifiers(platform, false, kAlt));
        CHECK(!nexus::outputCopyModifiers(platform, false, kSuper));
        CHECK(nexus::outputCopyModifiers(platform, true, PrAppModifierFlags(kAlt | PrAppModifierFlag_CapsLock)));
    }
    for (const bool macMode : {true, false}) {
        CHECK(nexus::outputCopyModifiers("macos", macMode, kSuper));
        CHECK(nexus::outputCopyModifiers("macos", macMode, kCtrl));
        CHECK(!nexus::outputCopyModifiers("macos", macMode, kAlt));
    }
}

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

bool is(const nexus::Shortcut* s, nexus::WindowCommand command, const std::string& type = {}) {
    return s != nullptr && s->command == command && (type.empty() || s->type == type);
}

void policyKeys() {
    using nexus::WindowCommand;
    const std::string ui = R"({"tabs":[{"kind":"ai","label":"a","group":"","type":""},{"kind":"ai","label":"b","group":"","type":""}],)"
        R"("dismissed":false,"goal_active":false,"help_visible":false,"logout":false,"output_focused":false,"draft":"text"})";
    for (const char* platform : {"linux", "windows", "macos"}) {
        const bool pc = std::string(platform) != "macos";
        for (const bool macMode : {true, false}) {
            nexus::policy::Host host("client");
            std::string why;
            if (!macMode)
                CHECK(host.adoptLayer("policy.bundle.json",
                    R"({"version":1,"settings":{"ui_flags":{"mac_mode":false}}})", why) != 0 && why.empty());
            nexus::WindowApplication window;
            window.update(host, "ai", "", true, false, 0, 2, "", {}, false, {}, ui, platform);
            CHECK(!window.shortcuts.empty());
            CHECK(window.surface.flags.mac_mode == macMode);
            // The prompt's own copy, cut and paste: Command's (Alt on a PC) with mac mode or on a Mac, else Control's.
            const bool control = pc && !macMode;
            CHECK(window.surface.keys.copy == (control ? "Control+C" : "Command+C"));
            CHECK(window.surface.keys.cut == (control ? "Control+X" : "Command+X"));
            CHECK(window.surface.keys.paste == (control ? "Control+V" : "Command+V"));
            CHECK(window.surface.keys.queue == "Command+Enter");
            // Nexus's chords, in every mode: they win over the field's keys, as on macOS.
            CHECK(is(bound(window, "Command+ArrowLeft"), WindowCommand::SelectTab));
            CHECK(is(bound(window, "Command+ArrowRight"), WindowCommand::SelectTab));
            CHECK(is(bound(window, "Command+ArrowUp"), WindowCommand::StepSession));
            CHECK(is(bound(window, "Command+ArrowDown"), WindowCommand::StepSession));
            CHECK(is(bound(window, "Command+Option+ArrowUp"), WindowCommand::ScrollTranscript));
            CHECK(is(bound(window, "Command+Option+ArrowDown"), WindowCommand::ScrollTranscript));
            CHECK(is(bound(window, "Control+ArrowUp"), WindowCommand::ScrollTranscript));
            CHECK(is(bound(window, "Control+ArrowDown"), WindowCommand::ScrollTranscript));
            CHECK(is(bound(window, "Command+Backspace"), WindowCommand::ClearComposer));
            CHECK(is(bound(window, "Command+Delete"), WindowCommand::ClearComposer));
            CHECK(is(bound(window, "Command+Shift+ArrowLeft"), WindowCommand::SelectPrompt));
            CHECK(is(bound(window, "Command+Shift+ArrowRight"), WindowCommand::SelectPrompt));
            // The editing letters and the word keys are the field's: no window chord takes them.
            for (const char* chord : {"Command+A", "Command+C", "Command+X", "Command+V", "Command+Z",
                     "Command+Shift+Z", "Control+A", "Control+C", "Control+V", "Control+Z", "Control+Y",
                     "Control+ArrowLeft",
                     "Control+ArrowRight", "Control+Backspace"})
                CHECK(bound(window, chord) == nullptr);
            ++chordChecks;
        }
    }
}

} // namespace

int main() {
    fieldKeys();
    outputCopy();
    policyKeys();
    if (failures) {
        std::fprintf(stderr, "edit_keys_unit: %d failure(s)\n", failures);
        return 1;
    }
    std::printf("edit_keys_unit: %d chord checks passed\n", chordChecks);
    return 0;
}
