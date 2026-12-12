// How the on-screen keyboard rises on iOS and iPadOS (main_ios.cpp laidOut). Prax's UIKit view stays the first responder
// while nothing is edited, with an empty input view that keeps the keyboard down, and when a frame starts editing text
// it swaps that view for the keyboard in place (uikit_view.mm setEditing, reloadInputViews). The system then slides
// the keyboard's panel up empty and its keys come in after, as no other app's keyboard does. A view that is not the
// first responder is made it instead (becomeFirstResponder), and the system presents the keyboard whole, keys and all,
// as it does for a text field. So the window lets the view go as the first responder in the frame that starts editing,
// before Prax raises the keyboard at the frame's end. Pure, for the unit test (tests/ios/keyboard_unit.cpp).

#pragma once

namespace nexus {

// Runs before Prax calls setEditing. The callbacks set UIKit first responder and ask whether the
// window already wants another frame. The headless unit and the model walk drive this same ordering.
struct TextInputStart {
    bool editing = false;

    template<class Responder, class WantsFrame>
    bool laidOut(bool text, bool page, bool hardware, Responder setResponder, WantsFrame wantsFrame) {
        const bool wasEditing = editing;
        editing = text;
        if (editing) {
            if (!wasEditing) setResponder(false); // present the keyboard whole
        } else if (page) {
            if (hardware) {
                // Prax hides the shortcuts bar with hardware keys. Keep delivery of pressesBegan,
                // including when a keyboard is attached after a touch-only frame resigned.
                setResponder(true);
            } else if (wasEditing) {
                // setEditing would take first responder straight back. Resign on the next frame.
                return true;
            } else {
                setResponder(false);
            }
        }
        return wantsFrame();
    }
};

} // namespace nexus
