// The window's sounds, one path for every client: the desktop window (main.cpp: macOS, Windows, Linux), the iOS and
// iPadOS app (main_ios.cpp) and the Android app (main_android.cpp), and any client after them. It owns the UI voice (src/ui_audio.h, over the platform's output,
// src/ui_audio_output.h) and the person's quiet choices (src/sound_choices.h), and wires a View to them: View::playChirp,
// which every `sounds` cue goes through (View::chirp mutes it while locked), and View::setQuiet, the /quiet and /loud
// of the selected conversation.
//
// A client that does not attach a View here plays nothing: until 2026-12-03 the iOS and iPadOS app never set playChirp,
// and every cue was silent there. cmake/ui_audio_packaged.cmake fails the link of any app whose binary has no voice.
#pragma once

#include <functional>
#include <memory>
#include <string>

#include "sound_choices.h"
#include "tab_order.h"
#include "ui_audio.h"

namespace nexus {

struct View;

class UiSounds {
public:
    // `scope`: the selected conversation's sound scope (FrameHost::soundScope). `held`, when set and true, plays nothing
    // (the desktop while a restart hands the window over: the new window plays from there on).
    void attach(View& view, std::function<std::string()> scope, std::function<bool()> held = nullptr);
    // The person's choices for `server`, kept in `home` (quiet.txt, session-quiet.txt). Without a call (no home, or a
    // window that shows a state file) every conversation plays at the default, loud, and /quiet is not offered.
    void keep(const std::string& home, const std::string& server);
    void play(const Chirp& cue);

private:
    void wireQuiet();   // View::setQuiet, once both the view and the choices' home are known
    UiAudio audio_;
    SoundChoices choices_;
    std::string server_;
    std::function<std::string()> scope_;
    std::function<bool()> held_;
    std::unique_ptr<StoreWriter> writer_;   // outlives store_ (destroyed after it)
    TabOrderStore store_;
    bool kept_ = false;
    View* view_ = nullptr;
};

} // namespace nexus
