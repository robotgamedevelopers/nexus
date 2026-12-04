// Which audio session the app holds while the voice works (src/voice/speech_apple.mm), and what it goes back to.
// Pure: no OS, so the unit test (tests/voice/test_audio_session.cpp) reads it.
//
// The window's sounds hold an ambient session (platform_ios.mm mixSoundsWithOthers): a cue mixes with what another app
// plays, and the Ring/Silent switch silences it. The voice needs more while it works: record and play to listen, and
// spoken-audio playback to speak, each of which stops another app's music. When the voice stops (a listen ended or
// failed, an utterance finished or was stopped), the session goes back to ambient and is let go, with the other apps
// told, so their music resumes and the next cue mixes again rather than pausing it. Until 2026-12-03 the voice left its
// own category in place, and a cue after a voice turn paused the person's music.
#pragma once

namespace nexus::voice {

enum class AudioSessionMode {
    Ambient,    // the window's cues: mixes with other apps, keeps to the Ring/Silent switch
    Record,     // listening: play and record
    Speak,      // speaking: spoken-audio playback
};

// The session for the voice's state. Listening wins over speaking (a listen starts only after speech is stopped).
constexpr AudioSessionMode audioSessionFor(bool listening, bool speaking) {
    if (listening) return AudioSessionMode::Record;
    if (speaking) return AudioSessionMode::Speak;
    return AudioSessionMode::Ambient;
}

} // namespace nexus::voice
