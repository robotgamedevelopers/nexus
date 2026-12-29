// The window's sounds (roadmap row 4.6; v1.0.80 src/ui_sounds.h): what the shell and the engine raise
// (app/window/sound_events.h) is asked of the game, which answers with actions, {"do": "sound", "cue": "tab"}; a cue's
// shape is the game's too (scripts/views/window_sounds.star, over the settings layer's `sounds`); and the UI voice
// (app/window_audio) plays it. Both are asked on the press and nothing is kept, so an edit of the script or of the
// layer is heard on the next press.
//
// It also holds the person's quiet choices, /quiet and /loud, for the selected conversation (v1.0.80
// src/sound_choices.h), kept in the client's home as v1 kept them.
#pragma once

#include "app/broker/json.h"
#include "app/window_audio/sound_choices.h"
#include "app/window_audio/ui_audio.h"

#include <functional>
#include <memory>
#include <optional>
#include <string>

namespace nexus::app::engine {

inline constexpr char kWindowSoundsModule[] = "scripts/views/window_sounds.star";

class WindowSounds {
public:
    struct Host {
        // A function of the game's: its result's JSON in `out`, or false with the reason there.
        std::function<bool(const std::string& module, const std::string& fn, const std::string& args_json, std::string& out)>
            call;
        std::function<std::string()> layer_json;    // the settings layer's settings, {} for none
        std::function<std::string()> scope;         // the selected AI conversation (its id, AI and account), or empty
        std::function<bool()> draws_content;        // false while the window is locked
        std::function<std::string()> server;    // the id of the server this window is on; empty: not heard
    };
    // `open` empty: no voice, and the game is never asked. `threaded` false: a test takes the voice's turns.
    WindowSounds(window_audio::UiAudioOpen open, bool threaded, Host host);
    ~WindowSounds();    // what was chosen last is on disk

    // The person's quiet choices for `server`, kept in `home` (quiet.txt, session-quiet.txt). Without a call every
    // conversation is loud and /quiet is refused.
    void keep(const std::string& home, const std::string& server);
    void read_again() { if (!home_.empty()) keep(std::string(home_), std::string(server_)); }

    // Something happened: the game's actions for it are carried out. The overlay's own events (launched, shown, hidden)
    // are heard over the lock screen, as v1's were; every other needs the window unlocked.
    void raise(const std::string& event, bool overlay = false);
    // The action {"do": "sound", "cue": name}. False with the reason in `error` for a cue the game does not give.
    bool play(const std::string& cue, std::string& error, bool overlay = false);

    // A line typed at the prompt: not a sound command (nullopt); one carried out (empty); or one refused, with the words
    // for it.
    std::optional<std::string> command(const std::string& text);
    // Whether the selected conversation is quiet.
    [[nodiscard]] bool quiet() const;

    // The person's choices are on disk when it returns: before another window takes over.
    void settle();

    window_audio::UiAudio& voice() noexcept { return voice_; }

private:
    bool call(const char* fn, const std::string& args_json, broker::JsonValue& out, std::string& error) const;
    void report(const std::string& error);
    std::string key() const;

    bool sounding_;     // there is an output
    Host host_;
    window_audio::UiAudio voice_;
    window_audio::SoundChoices choices_;
    std::string home_;
    std::string server_;            // the one keep() named, while the window has not heard which it is on
    class Keeper;                   // writes the choices, off the window's loop (v1's StoreWriter)
    std::unique_ptr<Keeper> keeper_;    // null: no home
    std::string reported_;          // the last error said, so a broken script says its line once
};

// A cue as the game gives it, {"parts": [{"from_hz", "to_hz", "duration_ms", "gain", "synth", "notes", "attack_ms",
// "decay_ms", "sweep_ms", "gap_ms", "noise"}, ...]}, each field left out taking v1's default, in v1's ranges (v1.0.80
// src/window_app.cpp, `sounds`); no part is a cue with no sound. False with the reason in `error`.
[[nodiscard]] bool read_cue(const broker::JsonValue& cue, window_audio::Chirp& out, std::string& error);

}  // namespace nexus::app::engine
