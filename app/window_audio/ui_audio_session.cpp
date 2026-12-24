// Carried from v1.0.80 src/ui_audio_session.cpp.
#include "app/window_audio/ui_audio_session.h"

namespace nexus::app::window_audio {

void UiAudioSession::request(std::uint64_t cue) {
    if (cue && !quiet_) queued_ = cue;
}

void UiAudioSession::setQuiet(bool quiet) {
    quiet_ = quiet;
    if (quiet) queued_ = 0;
}

void UiAudioSession::opened(bool started, double nowMs) {
    if (!started) {
        queued_ = 0;
        replays_ = 0;
        if (refusals_++ == 0) note_ = Note::Refused;
        return;
    }
    if (refusals_) note_ = Note::Recovered;
    refusals_ = 0;
    open_ = true;
    heard_ = 0;
    heardAt_ = nowMs;
}

std::uint64_t UiAudioSession::take() {
    if (!open_ || quiet_) return 0;
    const auto cue = queued_;
    queued_ = 0;
    return cue;
}

UiAudioSession::Check UiAudioSession::check(std::uint64_t renders, bool busy, bool timedOut, double nowMs) {
    if (quiet_) return Check::Quiet;
    if (renders != heard_) {
        heard_ = renders;
        heardAt_ = nowMs;
        replays_ = 0;
    }
    if ((busy || queued_) && nowMs - heardAt_ >= kUiAudioStallMs) return Check::Lost;
    if (timedOut && !busy && !queued_) return Check::Drained;
    return Check::Keep;
}

void UiAudioSession::closed(Check why, std::uint64_t untaken) {
    open_ = false;
    // Quiet dropped what waited when it was turned on; a cue that waits now was asked for after /loud, while the worker
    // destroyed the output without the lock, and opens the next output (app/window_audio/models/UiAudio.tla, Closed).
    if (why != Check::Lost) return;
    note_ = Note::Lost;
    // The newest cue not yet played (one waiting, else the one the lost output never took) goes to the next output; an
    // output that keeps opening and never renders gets kUiAudioReplays tries, each counted, and then the cue is dropped
    // (the next request opens again). Quiet may have come since the look, while the worker destroyed the output without
    // the lock: nothing goes then.
    const auto cue = queued_ ? queued_ : untaken;
    if (cue && !quiet_ && replays_ < kUiAudioReplays) {
        queued_ = cue;
        ++replays_;
    } else {
        queued_ = 0;
        replays_ = 0;
    }
}

UiAudioSession::Note UiAudioSession::note() {
    const auto n = note_;
    note_ = Note::None;
    return n;
}

}  // namespace nexus::app::window_audio
