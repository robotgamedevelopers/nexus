// The UI voice's session (UiAudio, src/ui_audio.h): when its worker opens the output, hands it a cue, and lets it go.
// Pure logic: no device, no thread, no clock (the time is passed in, in milliseconds on a monotonic clock), so the
// unit tests (tests/window/test_ui_audio_session.cpp) drive it. models/UiAudio.tla is its model.
//
// The worker opens the output only while a cue waits and the voice is not quiet, and lets it go once the last tone has
// drained: nothing runs between bursts. An output is opened afresh for each burst (Core Audio's default output, which
// follows the default device), so a device changed, a sleep or the audio service restarted between bursts needs
// nothing of its own. Two things can still go wrong, and neither may leave the voice silent for the rest of the run:
//
//   - The output does not start (Core Audio refuses: the system out of wired memory, coreaudiod busy). The cue is
//     dropped, a late cue being worse than none, and the next cue opens again. The first refusal of a streak, and the
//     recovery after it, are reported once each.
//   - The output started but stopped rendering with a tone in hand: its device went away mid-burst, the machine slept,
//     or the audio service restarted under it. A worker that waited for that tone to drain would wait for ever, and
//     every cue after it would go to a dead device (the latch this replaces). When no render has been heard for
//     kUiAudioStallMs with work in hand, the output is lost: it is let go, and the cue it never took is handed to a
//     fresh output, at most kUiAudioReplays times in a row without a render, then dropped.
//
// Quiet (the session's /quiet) drops what waits and lets the output go; it holds only until it is turned off, and
// UiAudio::play sets it from the session's flag before every cue. Nothing about power (savingPower) reaches the voice.

#pragma once

#include <cstdint>

namespace nexus {

inline constexpr double kUiAudioStallMs = 300;  // two of the worker's 150 ms waits; a render comes every ~10 ms
inline constexpr int kUiAudioReplays = 2;

class UiAudioSession {
public:
    enum class Check : std::uint8_t { Keep, Drained, Quiet, Lost };
    enum class Note : std::uint8_t { None, Refused, Recovered, Lost };

    // The person's side. A cue of 0 is none. The newest cue wins over one still waiting; one is dropped while quiet.
    void request(std::uint64_t cue);
    // The launch's cue (the startup chirp): requested as request() does the first time, refused every time after, so
    // it is cued at most once in the process (the client's one UiAudio, main.cpp App). Nothing but the launch asks for
    // it; a policy bundle adopted live, a reconnect, a module swap or a restart's re-show never cues it again (the owner,
    // 2026-11-30: 3, then 4, startup chirps heard as client policy bundles were applied to a running client). False
    // when refused.
    bool requestStartup(std::uint64_t cue);
    void setQuiet(bool quiet);
    bool quiet() const { return quiet_; }
    bool waiting() const { return queued_ != 0; }

    // The worker's side.
    bool open() const { return open_; }
    bool wantsOpen() const { return !open_ && queued_ && !quiet_; }
    // The output was created and started (started), or not. Not started drops the cue. `renders`: its count of render calls
    // already, which are not heard as a sign of life: the macOS output renders each of its buffers once as it starts
    // (src/ui_audio_queue.cpp start), before its device has asked for any. Heard, they reset the replays at the first
    // look, so a cue on an output whose device never ran was replayed for ever, every ~450 ms (2026-11-30, a launch
    // with the default output a USB interface).
    void opened(bool started, std::uint64_t renders, double nowMs);
    // The cue to hand the open output now, or 0.
    std::uint64_t take();
    // One look at the open output: `renders` is its count of render calls so far, `busy` whether it has a cue in hand
    // or a tone playing, `timedOut` whether the worker's wait ran out (no request or quiet woke it).
    Check check(std::uint64_t renders, bool busy, bool timedOut, double nowMs);
    // The output was let go; `untaken` is a cue handed to it that it never took (0 if none).
    void closed(Check why, std::uint64_t untaken);

    // What to report since the last call, at most one line per change: a refusal starting a streak, a recovery, a loss.
    Note note();
    int refusals() const { return refusals_; }
    // For the model's walk (tests/model/ui_audio_walk.cpp): the replays of the cue in a row without a render heard, and
    // the count of renders the last look heard.
    int replays() const { return replays_; }
    std::uint64_t heard() const { return heard_; }

private:
    std::uint64_t queued_ = 0, heard_ = 0;
    double heardAt_ = 0;
    bool open_ = false, quiet_ = false, startupAsked_ = false;
    int refusals_ = 0, replays_ = 0;
    Note note_ = Note::None;
};

}
