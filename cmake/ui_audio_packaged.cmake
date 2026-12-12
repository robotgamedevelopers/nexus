# Every app that ships plays the window's sounds: run as `cmake -DBINARY=<the app's executable> -P ui_audio_packaged.cmake`,
# after every link of an app (nexus on macOS, Windows and Linux; nexus_ios on iOS and iPadOS; libnexus.so, nexus_android,
# on Android) and as the unit test build_unit_ui_audio_packaged (_ios, _android on those builds). The sounds are synthesised (src/ui_audio_cue.h), so no sound file ships: what has to be
# in the package is the voice (src/ui_audio.cpp) over a real output. A linker keeps the voice's words only when the app
# reaches it, so a binary holds both of these only when its sounds are wired:
#   - the voice's own line, "nexus: ui audio: the output (", which src/ui_audio.cpp prints when its output refuses;
#   - the output's name, "nexus ui audio output: <which>" (src/ui_audio_output.h uiAudioOutputBackend), which that line
#     names: an AudioQueue, WASAPI, a PulseAudio or ALSA stream, or an AAudio stream, and never Prax's memory backend,
#     which plays nothing.
# It fails, loudly, on a binary without them (an app whose window never set View::playChirp: iOS and iPadOS until
# 2026-12-03, and Android's libnexus.so, which linked no voice, until the same day; or a Linux build over Prax's silent
# default), and on a binary it cannot read. Run on a file without the words, it fails: the test build_unit_ui_audio_packaged_detects shows that the check can fail.
if(NOT DEFINED BINARY OR NOT EXISTS "${BINARY}" OR IS_DIRECTORY "${BINARY}")
    message(FATAL_ERROR "ui_audio_packaged:MISSING not a readable binary (BINARY=${BINARY})")
endif()
file(STRINGS "${BINARY}" voice REGEX "nexus: ui audio: the output \\(")
file(STRINGS "${BINARY}" output
    REGEX "nexus ui audio output: (apple audioqueue|windows wasapi|linux pulse or alsa|android aaudio)")
if(NOT voice OR NOT output)
    # The first word is one token, so that CMake's wrapping of the message never splits what the test looks for.
    message(FATAL_ERROR "ui_audio_packaged:MISSING ${BINARY} has no UI voice over a real output (voice: "
        "${voice}; output: ${output}), so its window plays no sound. Attach the window's View to UiSounds (src/ui_sounds.h) "
        "and link the platform's output (src/ui_audio_output.h)")
endif()
message(STATUS "ui_audio_packaged: ${BINARY} has its voice and its output (${output})")
