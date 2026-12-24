// What happens in the window that a sound may answer (docs/ui-spec/09-sound.md, 9.5). The shell and the engine raise an
// event by its name; the game says which cue it plays, or none (scripts/views/window_sounds.star EVENT_CUES), and the
// window's WindowSounds (app/engine/window_sounds.h) plays it. No sound and no choice of one is here.
#pragma once

#include <functional>
#include <utility>

namespace nexus::app::window {

// The names EVENT_CUES maps, each raised once, on the press, before the work it starts; never on a key's repeat. Raised
// today: a prompt sent and shown, a tab selected and closed, a session closed, picked, and its menu, a copy, the archive
// question. The others are here for the part of the window that has what they name, and are raised with it: the overlay's
// three by the overlay, the nudge, the held bubble and the clearing by the composer, Command-N by its key, the dialogs
// and the account menu by theirs, and an account signed in by the accounts' facts.
namespace sound_event {
inline constexpr char kLaunched[] = "launched";                 // the overlay window was made and its hotkey registered
inline constexpr char kOverlayShown[] = "overlay_shown";
inline constexpr char kOverlayHidden[] = "overlay_hidden";
inline constexpr char kNudged[] = "nudged";                     // an empty Enter, or a full send
inline constexpr char kPromptHeld[] = "prompt_held";            // Enter on text joined the held bubble
inline constexpr char kPromptSent[] = "prompt_sent";            // a send that goes, on the press
inline constexpr char kPromptShown[] = "prompt_shown";          // a prompt this window did not send shows in the transcript
inline constexpr char kPromptCleared[] = "prompt_cleared";
inline constexpr char kTabSelected[] = "tab_selected";          // the person's selection moved
inline constexpr char kTabClosed[] = "tab_closed";
inline constexpr char kSessionClosed[] = "session_closed";      // closed with no question
inline constexpr char kSessionCreated[] = "session_created";    // Command-N, on the press
inline constexpr char kAccountSignedIn[] = "account_signed_in";
inline constexpr char kCopied[] = "copied";                     // the clipboard took it
inline constexpr char kQuestionShown[] = "question_shown";      // "Archive <session name>?"
inline constexpr char kQuestionAccepted[] = "question_accepted";
inline constexpr char kModalAccepted[] = "modal_accepted";
inline constexpr char kModalCancelled[] = "modal_cancelled";    // Escape or a press outside, in every modal
inline constexpr char kDialogShown[] = "dialog_shown";          // a selection dialog, the account popover, the ask card
inline constexpr char kDialogMoved[] = "dialog_moved";          // its lit row moved
inline constexpr char kSessionMenuOpened[] = "session_menu_opened";
inline constexpr char kSessionMenuMoved[] = "session_menu_moved";   // its light moved
inline constexpr char kSessionPicked[] = "session_picked";          // every pick, the shown session's included
inline constexpr char kSessionMenuDismissed[] = "session_menu_dismissed";   // Escape
inline constexpr char kAccountMenuOpened[] = "account_menu_opened";
inline constexpr char kAccountMenuMoved[] = "account_menu_moved";
inline constexpr char kAccountPicked[] = "account_picked";
}  // namespace sound_event

class SoundEvents {
public:
    using Sink = std::function<void(const char* event)>;

    void set_sink(Sink sink) { sink_ = std::move(sink); }
    // While held nothing is raised: the window puts back a selection it kept, which is no press of the person's.
    void set_held(bool held) noexcept { held_ = held; }

    // Raises `event`, unless the window is locked (`draws_content` false): no sound says what an AI did. Whether it was
    // raised.
    bool raise(const char* event, bool draws_content) {
        if (!draws_content || held_) return false;
        if (sink_) sink_(event);
        return true;
    }

private:
    Sink sink_;
    bool held_ = false;
};

}  // namespace nexus::app::window
