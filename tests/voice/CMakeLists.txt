# Voice (src/voice): which AI a spoken prompt is for, and one voice turn of a client, with three labels:
#   unit   name_match_unit, voice_turn_unit, voice_host_unit (over a fake Speech) and voice_audio_session_unit: pure logic, no OS, no audio, no clock (the time is an argument)
#   model  TLC: VoiceTurn.tla on two AIs: every reversed witness rejected, the code's random walks checked against the spec over several seeds, and
#          a faulty trace rejected. Needs TLA2TOOLS_JAR and java.
# The OS's speech (src/voice/speech.h) is tested on the iOS simulator, with recorded audio (tests/ios/tests.cmake).

add_executable(name_match_test test_name_match.cpp)
target_link_libraries(name_match_test PRIVATE nexus_voice)
target_compile_options(name_match_test PRIVATE ${NEXUS_WARNINGS})
add_test(NAME name_match_unit COMMAND name_match_test)
set_tests_properties(name_match_unit PROPERTIES LABELS unit TIMEOUT 30)

add_executable(voice_turn_test test_voice_turn.cpp)
target_link_libraries(voice_turn_test PRIVATE nexus_voice)
target_compile_options(voice_turn_test PRIVATE ${NEXUS_WARNINGS})
add_test(NAME voice_turn_unit COMMAND voice_turn_test)
set_tests_properties(voice_turn_unit PROPERTIES LABELS unit TIMEOUT 30)

add_executable(voice_host_test test_voice_host.cpp)
target_link_libraries(voice_host_test PRIVATE nexus_voice)
target_compile_options(voice_host_test PRIVATE ${NEXUS_WARNINGS})
add_test(NAME voice_host_unit COMMAND voice_host_test)
set_tests_properties(voice_host_unit PROPERTIES LABELS unit TIMEOUT 30)

# The voice's audio session (src/voice/audio_session.h): back to the window's mixing session whenever the voice stops.
add_executable(audio_session_test test_audio_session.cpp)
target_include_directories(audio_session_test PRIVATE ${PROJECT_SOURCE_DIR}/src)
target_compile_definitions(audio_session_test PRIVATE NEXUS_SRC_ROOT="${PROJECT_SOURCE_DIR}")
target_compile_options(audio_session_test PRIVATE ${NEXUS_WARNINGS})
add_test(NAME voice_audio_session_unit COMMAND audio_session_test)
set_tests_properties(voice_audio_session_unit PROPERTIES LABELS unit TIMEOUT 30)

# SpeechInbox lifetime safety (src/voice/speech.h) and Apple/iOS/Android mobile bridge source-parity invariants.
find_package(Threads REQUIRED)
add_executable(speech_inbox_test test_speech_inbox.cpp)
target_include_directories(speech_inbox_test PRIVATE ${PROJECT_SOURCE_DIR}/src)
target_compile_definitions(speech_inbox_test PRIVATE NEXUS_SRC_ROOT="${PROJECT_SOURCE_DIR}")
target_link_libraries(speech_inbox_test PRIVATE Threads::Threads)
target_compile_options(speech_inbox_test PRIVATE ${NEXUS_WARNINGS})
add_test(NAME speech_inbox_unit COMMAND speech_inbox_test)
set_tests_properties(speech_inbox_unit PROPERTIES LABELS unit TIMEOUT 30)

# Strict iOS launch-argument parsing (src/ios_launch.h) and main_ios.cpp lifecycle/parser source-parity checks.
add_executable(ios_launch_test test_ios_launch.cpp)
target_include_directories(ios_launch_test PRIVATE ${PROJECT_SOURCE_DIR}/src)
target_compile_definitions(ios_launch_test PRIVATE NEXUS_SRC_ROOT="${PROJECT_SOURCE_DIR}")
target_compile_options(ios_launch_test PRIVATE ${NEXUS_WARNINGS})
add_test(NAME ios_launch_unit COMMAND ios_launch_test)
set_tests_properties(ios_launch_unit PROPERTIES LABELS unit TIMEOUT 30)

if(NEXUS_SERVER_PARTS)
    # The walk whose traces VoiceTurnTrace.tla checks.
    add_executable(voice_walk voice_walk.cpp)
    target_link_libraries(voice_walk PRIVATE nexus_voice)
    target_compile_options(voice_walk PRIVATE ${NEXUS_WARNINGS})
    add_dependencies(model_checks name_match_test voice_turn_test voice_host_test voice_walk)
endif()

# A client's voice turn (src/voice/voice_turn.h): VoiceTurn.tla on two AIs, every property; its reversed witnesses,
# each rejected by the property it breaks; the code's walks, each a behaviour of the spec; and a turn that keeps an AI
# awaited after its turn ended, rejected.
tlc_test(tlc_voice_spec MCVoiceTurn MCVoiceTurn.cfg pass)
tlc_test(tlc_voice_witness_listen_over_speech WVoiceListenOverSpeech witnesses/WVoiceListenOverSpeech.cfg invariant
         PROPERTY NeverHearsItself)
tlc_test(tlc_voice_witness_speaks_anything WVoiceSpeaksAnything witnesses/WVoiceSpeaksAnything.cfg action
         PROPERTY SpeaksAnswers)
tlc_test(tlc_voice_witness_fail_loses WVoiceFailLoses witnesses/WVoiceFailLoses.cfg action PROPERTY NothingLost)
tlc_test(tlc_voice_witness_waits_forever WVoiceWaitsForever witnesses/WVoiceWaitsForever.cfg liveness)
tlc_test(tlc_voice_witness_text_speaks WVoiceTextSpeaks witnesses/WVoiceTextSpeaks.cfg invariant PROPERTY TextIsSilent)
tlc_test(tlc_voice_witness_no_default WVoiceNoDefault witnesses/WVoiceNoDefault.cfg action PROPERTY DefaultIsFirst)
tlc_test(tlc_voice_witness_denied_listens WVoiceDeniedListens witnesses/WVoiceDeniedListens.cfg invariant
         PROPERTY DeniedNeverListens)
foreach(seed 1 2 3 4)
    tlc_test(tlc_voice_trace_seed_${seed} VoiceTurnTrace VoiceTurnTrace.cfg pass
             SIMPLEWALK voice_walk DATA VoiceTurnTraceData SEED ${seed} STEPS 600)
endforeach()
tlc_test(tlc_voice_trace_faulty_turn_end_rejected VoiceTurnTrace VoiceTurnTrace.cfg invariant PROPERTY TraceMatches
         SIMPLEWALK voice_walk DATA VoiceTurnTraceData SEED 1 STEPS 600 FAULTY turn-end)

# The iPhone's form as the shipped client policy composes it, read by the window's own reader (src/window_app.h): with
# the desktop's view library here, and the iOS build's in tests/ios/tests.cmake. Pure logic over the packaged Starlark.
if(TARGET nexus_view)
    add_executable(phone_policy_test test_phone_policy.cpp)
    target_link_libraries(phone_policy_test PRIVATE nexus_view)
    target_compile_options(phone_policy_test PRIVATE ${NEXUS_WARNINGS})
    add_test(NAME phone_policy_unit COMMAND phone_policy_test)
    set_tests_properties(phone_policy_unit PROPERTIES LABELS unit TIMEOUT 30)
    # The list's own rows (menu_rows): read, run as shortcuts, refused loudly when malformed.
    add_executable(menu_rows_test test_menu_rows.cpp)
    target_link_libraries(menu_rows_test PRIVATE nexus_view)
    target_compile_options(menu_rows_test PRIVATE ${NEXUS_WARNINGS})
    add_test(NAME menu_rows_unit COMMAND menu_rows_test)
    set_tests_properties(menu_rows_unit PROPERTIES LABELS unit TIMEOUT 30)
    # The phone's voice glue over a fake Speech: dictation into an AI's page's prompt, once, never sent.
    add_executable(voice_window_test test_voice_window.cpp ${PROJECT_SOURCE_DIR}/src/voice_window.cpp)
    target_link_libraries(voice_window_test PRIVATE nexus_view nexus_voice)
    target_compile_options(voice_window_test PRIVATE ${NEXUS_WARNINGS})
    add_test(NAME voice_window_unit COMMAND voice_window_test)
    set_tests_properties(voice_window_unit PROPERTIES LABELS unit TIMEOUT 30)
    # An AI's page on the phone, laid out offscreen: the title centred on the window, the prompt in the room left.
    if(TARGET nexus)
        add_executable(phone_layout_test test_phone_layout.cpp ${PROJECT_SOURCE_DIR}/src/offscreen.cpp)
        target_link_libraries(phone_layout_test PRIVATE nexus_view prax::png prax::studio_app prax::font_select prax::gpu_select
            prax::draw_select prax::image_select prax::compress_select)
        target_compile_options(phone_layout_test PRIVATE ${NEXUS_WARNINGS})
        add_test(NAME phone_layout_unit COMMAND phone_layout_test)
        set_tests_properties(phone_layout_unit PROPERTIES LABELS unit TIMEOUT 30)
    endif()
endif()

# The phone's list under the finger (src/finger_scroll.h): drag, fling, the ends. Pure: the times are the test's numbers.
if(TARGET nexus_scroll)
    add_executable(finger_scroll_test test_finger_scroll.cpp)
    target_link_libraries(finger_scroll_test PRIVATE nexus_scroll)
    target_include_directories(finger_scroll_test PRIVATE ${PROJECT_SOURCE_DIR}/src)
    target_compile_options(finger_scroll_test PRIVATE ${NEXUS_WARNINGS})
    add_test(NAME finger_scroll_unit COMMAND finger_scroll_test)
    set_tests_properties(finger_scroll_unit PROPERTIES LABELS unit TIMEOUT 30)
endif()
