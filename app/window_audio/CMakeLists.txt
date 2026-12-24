# The window's sounds (roadmap row 4.6): v1.0.80's UI voice carried into v2 (src/ui_audio*, src/sound_choices.*). No
# Prax, and no audio library linked: the platform's is loaded when the first cue opens the device, which only the window
# role's voice can (ui_audio_output.h).
if(MSVC)
    set(window_audio_warnings /W4 /WX /permissive- /utf-8)
else()
    set(window_audio_warnings -Wall -Wextra -Wpedantic -Werror)
endif()

if(APPLE)
    set(window_audio_output ui_audio_queue.cpp)
elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    set(window_audio_output ui_audio_linux.cpp)
else()
    set(window_audio_output ui_audio_none.cpp)
endif()

find_package(Threads REQUIRED)
add_library(nexus_app_window_audio STATIC
    sound_choices.h
    sound_choices.cpp
    ui_audio.h
    ui_audio.cpp
    ui_audio_cue.h
    ui_audio_cue.cpp
    ui_audio_output.h
    ui_audio_pcm.h
    ui_audio_pcm.cpp
    ui_audio_session.h
    ui_audio_session.cpp
    ${window_audio_output})
target_include_directories(nexus_app_window_audio PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/../..)
target_link_libraries(nexus_app_window_audio PUBLIC Threads::Threads ${CMAKE_DL_LIBS})
target_compile_options(nexus_app_window_audio PRIVATE ${window_audio_warnings})

function(app_window_audio_program name source)
    add_executable(${name} ${source})
    target_link_libraries(${name} PRIVATE nexus_app_window_audio)
    target_compile_options(${name} PRIVATE ${window_audio_warnings})
endfunction()

if(NEXUS_APP_TESTS)
    # No test opens a device: a silent output stands in for it, and the system's is off for every test
    # (cmake/v2_silent_tests.cmake), which output_test checks.
    foreach(part choices cue output pcm session thread voice)
        app_window_audio_program(app_window_audio_${part}_test tests/${part}_test.cpp)
        target_compile_definitions(app_window_audio_${part}_test PRIVATE
            NEXUS_APP_SOURCES="${CMAKE_CURRENT_SOURCE_DIR}/.."
            NEXUS_WINDOW_SOUNDS_FIXTURE="${CMAKE_CURRENT_SOURCE_DIR}/../../tests/fixtures/window-sounds")
        add_test(NAME app_window_audio_${part}_test COMMAND app_window_audio_${part}_test)
        set_tests_properties(app_window_audio_${part}_test PROPERTIES LABELS "unit" TIMEOUT 30)
    endforeach()
    # The voice's own worker thread.
    set_tests_properties(app_window_audio_thread_test PROPERTIES LABELS "functional" TIMEOUT 60)
endif()

# UiAudio.tla (the session and its worker) and UiAudioSlots.tla (the ring of slots), their reversed witnesses, and the
# traces of the real voice (tests/ui_audio_walk.cpp). With app/window's models: APP_WINDOW_MODELS.
if(APP_WINDOW_MODELS)
    app_window_audio_program(app_ui_audio_walk tests/ui_audio_walk.cpp)
    app_window_audio_program(app_ui_audio_slots_walk tests/ui_audio_walk.cpp)
    target_compile_definitions(app_ui_audio_slots_walk PRIVATE UI_AUDIO_WALK_SLOTS=1)

    function(app_window_audio_tlc name module cfg expect)
        cmake_parse_arguments(T "" "PROPERTY;WALK;DATA;SEED;STEPS;FAULTY" "" ${ARGN})
        set(defs -DWORK=${CMAKE_CURRENT_BINARY_DIR}/work/${name} -DMODELS=${CMAKE_CURRENT_SOURCE_DIR}/models
                 -DMODULE=${module} -DCFG=${cfg} -DEXPECT=${expect})
        if(T_PROPERTY)
            list(APPEND defs -DPROPERTY=${T_PROPERTY})
        endif()
        if(T_WALK)
            list(APPEND defs -DWALK=$<TARGET_FILE:${T_WALK}> -DDATA=${T_DATA} -DSEED=${T_SEED} -DSTEPS=${T_STEPS})
            if(T_FAULTY)
                list(APPEND defs -DFAULTY=${T_FAULTY})
            endif()
        endif()
        add_test(NAME ${name} COMMAND ${CMAKE_COMMAND} ${defs} -P ${CMAKE_CURRENT_SOURCE_DIR}/../../core/cmake/tlc.cmake)
        if(NEXUS_TLC_UNCAPPED OR APP_WINDOW_TLC_UNCAPPED)
            set(timeout 0)
        else()
            set(timeout 120)
        endif()
        set_tests_properties(${name} PROPERTIES LABELS model TIMEOUT ${timeout})
    endfunction()

    app_window_audio_tlc(app_window_audio_tlc_session UiAudio UiAudio.cfg pass)
    app_window_audio_tlc(app_window_audio_tlc_session_nowatchdog UiAudio witnesses/WUiAudioNoWatchdog.cfg temporal
                         PROPERTY LostLetGo)
    app_window_audio_tlc(app_window_audio_tlc_slots UiAudioSlots UiAudioSlots.cfg pass)
    foreach(fault NoLook OneLook NoZero)
        app_window_audio_tlc(app_window_audio_tlc_slots_${fault} UiAudioSlots witnesses/WUiAudioSlots${fault}.cfg invariant
                             PROPERTY OwnCue)
    endforeach()
    foreach(seed 1 2 3)
        app_window_audio_tlc(app_window_audio_tlc_session_trace_${seed} UiAudioTrace UiAudioTrace.cfg pass
                             WALK app_ui_audio_walk DATA UiAudioTraceData SEED ${seed} STEPS 600)
        app_window_audio_tlc(app_window_audio_tlc_slots_trace_${seed} UiAudioSlotsTrace UiAudioSlotsTrace.cfg pass
                             WALK app_ui_audio_slots_walk DATA UiAudioSlotsTraceData SEED ${seed} STEPS 300)
    endforeach()
    app_window_audio_tlc(app_window_audio_tlc_session_trace_faulty UiAudioTrace UiAudioTrace.cfg deadlock
                         WALK app_ui_audio_walk DATA UiAudioTraceData SEED 1 STEPS 600 FAULTY untaken)
    app_window_audio_tlc(app_window_audio_tlc_slots_trace_faulty UiAudioSlotsTrace UiAudioSlotsTrace.cfg deadlock
                         WALK app_ui_audio_slots_walk DATA UiAudioSlotsTraceData SEED 1 STEPS 300 FAULTY claim)
endif()
