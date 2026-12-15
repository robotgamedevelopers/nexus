// When the on-screen keyboard comes up and goes down, on a phone or a tablet, apart from any platform, so that it is
// tested with no device (tests/android/soft_keyboard_unit.cpp). Pure: no state but a tap's, no time, no platform.
//
// The rule (Glenn, 2026-12-03): with no hardware keyboard, the soft keyboard comes up when the person taps the prompt,
// and never on its own: not when the app starts, not when it comes back, not when a tab switch or anything else
// focuses the prompt. The prompt keeps its focus all the same, so a hardware keyboard types into it at once; the soft
// keyboard waits for the tap. It goes down when the prompt stops editing, and when a hardware keyboard is attached; a
// hardware keyboard detached leaves it down until the next tap.
//
// Android's activity asks softKeyboardMove at each of these (NexusActivity.java, through main_android.cpp), and
// PromptTap says from the window's events when the person tapped the prompt.

#pragma once

#include "pr/app_event.h"
#include "ui_settings.h"

namespace nexus {

// What happened that could move the soft keyboard.
enum class SoftKeyboardCause {
    PromptTapped,       // the person tapped the prompt's box (PromptTap)
    EditingStarted,     // the prompt took the focus without a tap: the app started or came back, a tab switched, code
    EditingStopped,     // the prompt stopped editing: a tap elsewhere, a tab with no prompt, the window closing
    KeyboardAttached,   // a hardware keyboard was attached
    KeyboardDetached,   // the hardware keyboard was detached
    WindowResumed,      // the app came back to the screen: the system restores the keyboard it last showed, unasked
};

enum class SoftKeyboardMove { Keep, Show, Hide };

inline SoftKeyboardMove softKeyboardMove(SoftKeyboardCause cause, bool hardwareKeyboard) {
    switch (cause) {
        case SoftKeyboardCause::PromptTapped: return hardwareKeyboard ? SoftKeyboardMove::Keep : SoftKeyboardMove::Show;
        case SoftKeyboardCause::EditingStarted: return SoftKeyboardMove::Keep;
        case SoftKeyboardCause::EditingStopped: return SoftKeyboardMove::Hide;
        case SoftKeyboardCause::KeyboardAttached: return SoftKeyboardMove::Hide;
        case SoftKeyboardCause::KeyboardDetached: return SoftKeyboardMove::Keep;
        case SoftKeyboardCause::WindowResumed: return SoftKeyboardMove::Hide;
    }
    return SoftKeyboardMove::Keep;
}

// A tap on the prompt, from the events the window takes: a press of the primary button or a finger that began in the
// prompt's box and lifted within the slop, uncancelled (a finger's drag that pans is cancelled, touch_pan.h). The
// caller says whether a press began in the box, as frame_host.cpp's tap does (FrameHost::watchTap).
class PromptTap {
public:
    static constexpr double kSlop = UiScroll{}.touch_slop;

    // One event the window took; `pressInPrompt` is read on a PointerDown only. True when it ends a tap on the prompt.
    bool event(const PrAppEvent& e, bool pressInPrompt, double slop = kSlop) {
        switch (e.kind) {
            case PrAppEventKind_PointerDown:
                tapping_ = e.pointer.button == 0 && pressInPrompt;
                pointer_ = e.pointer.id;
                down_ = e.pointer.position;
                return false;
            case PrAppEventKind_PointerMove:
                if (tapping_ && e.pointer.id == pointer_) {
                    const float dx = e.pointer.position.x - down_.x, dy = e.pointer.position.y - down_.y;
                    if (dx * dx + dy * dy > slop * slop) tapping_ = false;
                }
                return false;
            case PrAppEventKind_PointerCancel:
            case PrAppEventKind_Scroll:
            case PrAppEventKind_Gesture:
                tapping_ = false;
                return false;
            case PrAppEventKind_PointerUp: {
                const bool tapped = tapping_ && e.pointer.id == pointer_;
                tapping_ = false;
                return tapped;
            }
            default:
                return false;
        }
    }

private:
    bool tapping_ = false;
    uint32_t pointer_ = 0;
    PrVec2 down_{};
};

} // namespace nexus
