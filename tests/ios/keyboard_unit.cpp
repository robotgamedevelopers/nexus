// Unit tests of the on-screen keyboard's parts that need no device. The room above it (src/keyboard_room.h): the
// content, which starts at the safe area's top, ends at the keyboard's top, with neither inset counted again. An iPad's
// frame (1376 by 1032 points, 24 at the top and 20 at the foot) is the case that sat the content's foot under the
// keyboard by both insets. And how it rises (src/keyboard_start.h): the calls a frame's end makes to the view, in order,
// against a view that does as Prax's UIKit view does, so that the keyboard is presented whole and never swapped in for
// the empty input view. Pure: no window, no clock.

#include <cstdio>
#include <string>
#include <vector>

#include "keyboard_room.h"
#include "keyboard_start.h"

namespace {

using namespace nexus;

int failures = 0;

#define CHECK(cond)                                                                       \
    do {                                                                                  \
        if (!(cond)) {                                                                    \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                                   \
        }                                                                                 \
    } while (0)

constexpr PrVec2 kIPad{1376, 1032};
constexpr PrAppInsets kIPadSafe{24, 0, 20, 0};

void theContentEndsAtTheKeyboardsTop() {
    // A docked keyboard whose top is at 640: the content runs from 24 to 640, and its foot is the keyboard's top.
    const PrRect keyboard{0, 640, 1376, 1032};
    const float room = roomAboveKeyboard(kIPad, kIPadSafe, keyboard, false);
    CHECK(room == 640 - 24);
    CHECK(kIPadSafe.top + room == keyboard.top);
    // An iPhone's: 402 by 874, 62 at the top and 34 at the foot, a keyboard from 538.
    CHECK(roomAboveKeyboard({402, 874}, {62, 0, 34, 0}, {0, 538, 402, 874}, false) == 538 - 62);
}

void noKeyboardOrNoneOverTheContentLeavesItWhole() {
    CHECK(roomAboveKeyboard(kIPad, kIPadSafe, PrRect{}, false) == 0);
    // A hardware keyboard's bar under the safe area's foot covers none of the content.
    CHECK(roomAboveKeyboard(kIPad, kIPadSafe, {0, 1012, 1376, 1032}, false) == 0);
    CHECK(roomAboveKeyboard(kIPad, kIPadSafe, {0, 1020, 1376, 1032}, false) == 0);
    // A keyboard over the whole content leaves no room, never less.
    CHECK(roomAboveKeyboard(kIPad, kIPadSafe, {0, 10, 1376, 1032}, false) == 0);
}

void theContentBoxIsTheSafeAreaOrTheRoomAboveTheKeyboard() {
    // No keyboard: the viewport less its safe area, never the whole frame, which runs under the home indicator.
    PrVec2 box = contentBox(kIPad, kIPadSafe, 0);
    CHECK(box.x == 1376 && box.y == 1032 - 24 - 20);
    // An iPhone turned: the sensor housing and the home indicator's sides come off the width.
    box = contentBox({874, 402}, {0, 62, 21, 62}, 0);
    CHECK(box.x == 874 - 124 && box.y == 402 - 21);
    // A keyboard over the foot: the room above it.
    box = contentBox(kIPad, kIPadSafe, 640 - 24);
    CHECK(box.x == 1376 && box.y == 640 - 24);
    // Never past the safe area, and never below zero.
    CHECK(contentBox(kIPad, kIPadSafe, 5000).y == 1032 - 44);
    CHECK(contentBox({30, 30}, {24, 0, 20, 0}, 0).y == 0);
}

// The view as Prax's UIKit view is (uikit_view.mm): the first responder from the time it shows, with the empty input
// view while it edits nothing; setEditing, at each frame's end, swaps the input view in place if it is the first
// responder (reloadInputViews) and else becomes it. Each call is logged.
struct PraxView {
    bool firstResponder = false;
    bool editing = false;
    std::vector<std::string> calls;

    void shown() {
        firstResponder = true;
        calls.push_back("become empty");
    }
    void resign() {
        if (!firstResponder) return;
        firstResponder = false;
        calls.push_back("resign");
    }
    void setEditing(bool e) {
        if (e == editing) return;
        editing = e;
        if (firstResponder) {
            calls.push_back(e ? "reload keyboard" : "reload empty");
        } else {
            firstResponder = true;
            calls.push_back(e ? "become keyboard" : "become empty");
        }
    }
};

// One frame's end as main_ios.cpp laidOut and Prax's deliverFrame make it: the window's say, then Prax's setEditing.
bool frameEnds(TextInputStart& start, PraxView& view, bool hasTextInput, bool page = false, bool hardware = false) {
    const bool again = start.laidOut(hasTextInput, page, hardware, [&](bool hold) {
        if (!hold) view.resign();
        else if (!view.firstResponder) view.shown();
    }, [] { return false; });
    view.setEditing(hasTextInput);
    return again;
}

using Calls = std::vector<std::string>;

void theKeyboardIsPresentedWholeEachTimeItRises() {
    TextInputStart start;
    PraxView view;
    view.shown();                       // the window shows: the view is the first responder, with no keyboard
    frameEnds(start, view, false);      // a tab without text
    CHECK((view.calls == Calls{"become empty"}));
    frameEnds(start, view, true);       // an AI's tab: its prompt takes the focus
    CHECK((view.calls == Calls{"become empty", "resign", "become keyboard"}));
    frameEnds(start, view, true);       // and keeps it: nothing more
    frameEnds(start, view, true);
    CHECK(view.calls.size() == 3);
    frameEnds(start, view, false);      // stop editing
    CHECK(view.calls.back() == "reload empty");
    frameEnds(start, view, true);       // and the prompt again: presented whole again
    CHECK((Calls(view.calls.end() - 2, view.calls.end()) == Calls{"resign", "become keyboard"}));
    for (const std::string& call : view.calls) CHECK(call != "reload keyboard");
}

void dashboardReleasesTheEmptyInputView() {
    TextInputStart start;
    PraxView view;
    view.shown();
    CHECK(!frameEnds(start, view, false, true));
    CHECK(!view.firstResponder);
    CHECK(!frameEnds(start, view, true));
    CHECK(view.firstResponder && view.editing);
    CHECK(frameEnds(start, view, false, true));
    CHECK(!frameEnds(start, view, false, true));
    CHECK(!view.firstResponder && !view.editing);
    CHECK((view.calls == Calls{"become empty", "resign", "become keyboard", "reload empty", "resign"}));
    // If a field opens before the requested frame, its keyboard wins.
    frameEnds(start, view, true);
    CHECK(frameEnds(start, view, false, true));
    CHECK(!frameEnds(start, view, true));
    CHECK(view.firstResponder && view.editing && view.calls.back() == "become keyboard");
}

void dashboardKeepsHardwareKeys() {
    TextInputStart start;
    PraxView view;
    view.shown();
    // UIKit sends presses to its first responder. None of these keys needs a text field.
    const auto press = [&](const char* key) {
        if (view.firstResponder) view.calls.push_back(key);
    };
    CHECK(!frameEnds(start, view, false, true, true));
    press("Command-T");
    press("Command-N");
    frameEnds(start, view, true, false, true);
    CHECK(!frameEnds(start, view, false, true, true));
    CHECK(!view.editing);
    press("Command-1");
    press("Command-2");
    press("Command-3");
    CHECK(!frameEnds(start, view, false, true, false)); // disconnect
    CHECK(!view.firstResponder);
    CHECK(!frameEnds(start, view, false, true, true));  // reconnect on the page
    for (const auto key : {"Left", "Right", "Up", "Down"}) press(key);
    CHECK((view.calls == Calls{"become empty", "Command-T", "Command-N", "resign", "become keyboard",
        "reload empty", "Command-1", "Command-2", "Command-3", "resign", "become empty",
        "Left", "Right", "Up", "Down"}));
    CHECK(!view.editing);
}

void theFirstFrameEditingTextPresentsTheKeyboard() {
    // A launch straight onto an AI's tab: the first frame edits text.
    TextInputStart start;
    PraxView view;
    view.shown();
    frameEnds(start, view, true);
    CHECK((view.calls == Calls{"become empty", "resign", "become keyboard"}));
    CHECK(view.firstResponder && view.editing);
}

} // namespace

int main() {
    theContentEndsAtTheKeyboardsTop();
    noKeyboardOrNoneOverTheContentLeavesItWhole();
    theContentBoxIsTheSafeAreaOrTheRoomAboveTheKeyboard();
    theKeyboardIsPresentedWholeEachTimeItRises();
    dashboardReleasesTheEmptyInputView();
    dashboardKeepsHardwareKeys();
    theFirstFrameEditingTextPresentsTheKeyboard();
    if (failures != 0) {
        std::fprintf(stderr, "%d checks failed\n", failures);
        return 1;
    }
    std::printf("keyboard unit tests passed\n");
    return 0;
}
