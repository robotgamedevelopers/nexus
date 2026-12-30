# The server's terminals (roadmap row 4.19; docs/terminals.md "nexus 2"): what they are (terminal_book), the shells and their
# screens on a thread of their own (terminal_shells, terminal_runner), and the link to a window (terminal_link). No
# Prax: the emulator comes through terminal_screen.h, from vterm/ where the build has Prax. POSIX only, as the unified
# engine is.
if(CMAKE_CXX_COMPILER_ID STREQUAL "MSVC")
    message(FATAL_ERROR "app/terminals is POSIX only")
endif()
set(terminals_warnings -Wall -Wextra -Wpedantic -Werror -Wconversion -Wswitch-enum)

add_library(nexus_app_terminals STATIC
    foreground.h
    foreground.cpp
    remote_label.h
    remote_label.cpp
    terminal_book.h
    terminal_book.cpp
    terminal_history.h
    terminal_history.cpp
    terminal_host.h
    terminal_link.h
    terminal_link.cpp
    terminal_modes.h
    terminal_modes.cpp
    terminal_runner.h
    terminal_runner.cpp
    terminal_screen.h
    terminal_shells.h
    terminal_shells.cpp)
# What a window holds of a terminal and how it paints it, alone: the window's module links this and no more of the engine.
add_library(nexus_app_terminal_view STATIC terminal_view.h terminal_view.cpp)
target_include_directories(nexus_app_terminal_view PUBLIC ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/../..)
target_compile_options(nexus_app_terminal_view PRIVATE ${terminals_warnings})
target_include_directories(nexus_app_terminals PUBLIC ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/../..)
set(THREADS_PREFER_PTHREAD_FLAG ON)
find_package(Threads REQUIRED)
target_link_libraries(nexus_app_terminals PUBLIC nexus_app_terminal_view nexus_app_sync nexus_core_platform Threads::Threads ${CMAKE_DL_LIBS})
target_compile_options(nexus_app_terminals PRIVATE ${terminals_warnings})

# Where the build has Prax (app/window_prax), the emulator: Prax's lib/vterm, v1.0.80's, in a module of its own whose
# bytes go inside what links nexus_app_terminal_screens (vterm/vterm_module.h).
if(NEXUS_PRAX_WINDOW)
    add_subdirectory(vterm)
endif()

if(NEXUS_APP_TESTS)
    add_executable(app_terminals_test tests/terminals_test.cpp)
    target_link_libraries(app_terminals_test PRIVATE nexus_app_terminals)
    target_compile_options(app_terminals_test PRIVATE ${terminals_warnings})
    add_test(NAME app_terminals_test COMMAND app_terminals_test)
    set_tests_properties(app_terminals_test PROPERTIES LABELS unit TIMEOUT 30)

    add_executable(app_terminal_label_test tests/terminal_label_test.cpp)
    target_link_libraries(app_terminal_label_test PRIVATE nexus_app_terminals)
    target_compile_options(app_terminal_label_test PRIVATE ${terminals_warnings})
    add_test(NAME app_terminal_label_test COMMAND app_terminal_label_test)
    set_tests_properties(app_terminal_label_test PROPERTIES LABELS unit TIMEOUT 30)

    add_executable(app_terminals_functional_test tests/terminals_functional_test.cpp)
    target_link_libraries(app_terminals_functional_test PRIVATE nexus_app_terminals)
    target_compile_options(app_terminals_functional_test PRIVATE ${terminals_warnings})
    if(TARGET nexus_app_terminal_screens)
        target_link_libraries(app_terminals_functional_test PRIVATE nexus_app_terminal_screens)
        target_compile_definitions(app_terminals_functional_test PRIVATE NEXUS_TERMINAL_VTERM=1)
    endif()
    file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run)
    foreach(group create modes resize exit close env relink flood paste stop asks late ssh held none)
        if(group MATCHES "^(modes|asks|ssh)$" AND NOT TARGET nexus_app_terminal_screens)
            continue()      # it asks the emulator, which this build does not have
        endif()
        add_test(NAME app_terminals_functional_${group} COMMAND app_terminals_functional_test ${group}
                 WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run)
        set_tests_properties(app_terminals_functional_${group} PROPERTIES LABELS functional TIMEOUT 60)
    endforeach()
    if(TARGET nexus_app_terminal_screens)
        add_executable(app_terminals_vterm_test tests/vterm_screen_test.cpp)
        target_link_libraries(app_terminals_vterm_test PRIVATE nexus_app_terminals nexus_app_terminal_screens)
        target_compile_options(app_terminals_vterm_test PRIVATE ${terminals_warnings})
        add_test(NAME app_terminals_vterm_test COMMAND app_terminals_vterm_test)
        set_tests_properties(app_terminals_vterm_test PROPERTIES LABELS unit TIMEOUT 30)
    endif()
endif()

if(NEXUS_APP_TESTS OR NEXUS_APP_MODELS)
    add_executable(app_terminals_walk tests/terminals_walk.cpp)
    target_link_libraries(app_terminals_walk PRIVATE nexus_app_terminals)
    target_compile_options(app_terminals_walk PRIVATE ${terminals_warnings})
    add_executable(app_terminal_history_walk tests/terminal_history_walk.cpp)
    target_link_libraries(app_terminal_history_walk PRIVATE nexus_app_terminals)
    target_compile_options(app_terminal_history_walk PRIVATE ${terminals_warnings})
    add_executable(app_terminal_label_walk tests/terminal_label_walk.cpp)
    target_link_libraries(app_terminal_label_walk PRIVATE nexus_app_terminals)
    target_compile_options(app_terminal_label_walk PRIVATE ${terminals_warnings})
    foreach(seed 1 2 3)
        add_test(NAME app_terminal_label_walk_${seed}
                 COMMAND app_terminal_label_walk ${seed} 1000 ${CMAKE_CURRENT_BINARY_DIR}/label_walk_${seed}.tla)
        set_tests_properties(app_terminal_label_walk_${seed} PROPERTIES LABELS unit TIMEOUT 30)
    endforeach()
    foreach(seed 1 2 3 4)
        add_test(NAME app_terminal_history_walk_${seed}
                 COMMAND app_terminal_history_walk ${seed} 1000 ${CMAKE_CURRENT_BINARY_DIR}/history_walk_${seed}.tla)
        set_tests_properties(app_terminal_history_walk_${seed} PROPERTIES LABELS unit TIMEOUT 30)
    endforeach()
    set(terminals_trace_seeds 2 7 8)    # the walks TLC checks below: together they do every step undo close has
    add_test(NAME app_terminals_walk_covers COMMAND app_terminals_walk --covers 200 ${terminals_trace_seeds})
    add_executable(app_terminal_frames_walk tests/terminal_frames_walk.cpp)
    target_link_libraries(app_terminal_frames_walk PRIVATE nexus_app_terminals)
    target_compile_options(app_terminal_frames_walk PRIVATE ${terminals_warnings})
    foreach(seed 1 2 3 4)
        add_test(NAME app_terminal_frames_walk_${seed}
                 COMMAND app_terminal_frames_walk ${seed} 2000 ${CMAKE_CURRENT_BINARY_DIR}/frames_walk_${seed}.tla)
        set_tests_properties(app_terminal_frames_walk_${seed} PROPERTIES LABELS unit TIMEOUT 30)
    endforeach()
    set_tests_properties(app_terminals_walk_covers PROPERTIES LABELS unit TIMEOUT 30)
    # The walk itself, without TLC: what a window holds is what the server shows, at every quiet link.
    foreach(seed 1 2 3 4 5 6 7 8)
        add_test(NAME app_terminals_walk_${seed}
                 COMMAND app_terminals_walk ${seed} 400 ${CMAKE_CURRENT_BINARY_DIR}/walk_${seed}.tla)
        set_tests_properties(app_terminals_walk_${seed} PROPERTIES LABELS unit TIMEOUT 30)
    endforeach()
endif()

if(NEXUS_APP_MODELS)
    function(app_terminals_tlc name module cfg expect)
        cmake_parse_arguments(T "" "PROPERTY;SEED;STEPS;FAULTY;WALK;DATA" "" ${ARGN})
        set(defs -DWORK=${CMAKE_CURRENT_BINARY_DIR}/work/${name} -DMODELS=${CMAKE_CURRENT_SOURCE_DIR}/models
                 -DMODULE=${module} -DCFG=${cfg} -DEXPECT=${expect} -DNODEADLOCK=ON)
        if(T_PROPERTY)
            list(APPEND defs -DPROPERTY=${T_PROPERTY})
        endif()
        if(T_SEED)
            if(NOT T_WALK)
                set(T_WALK app_terminals_walk)
                set(T_DATA AppTerminalsTraceData)
            endif()
            list(APPEND defs -DWALK=$<TARGET_FILE:${T_WALK}> -DDATA=${T_DATA} -DSEED=${T_SEED} -DSTEPS=${T_STEPS})
            if(T_FAULTY)
                list(APPEND defs -DFAULTY=${T_FAULTY})
            endif()
        endif()
        add_test(NAME ${name} COMMAND ${CMAKE_COMMAND} ${defs} -P ${CMAKE_CURRENT_SOURCE_DIR}/../sync/cmake/tlc.cmake)
        set(timeout 120)
        if(NEXUS_TLC_UNCAPPED)
            set(timeout 0)
        endif()
        set_tests_properties(${name} PROPERTIES LABELS model TIMEOUT ${timeout})
    endfunction()

    # One slot, taken again after a restart: a window's three actions across a restart, two windows' two each without
    # one, and liveness with one window; two slots, for the order of the kept ones and what goes past the most (_kept);
    # and, in the nightly, which has no limit, two windows across a restart. A resize is in the first alone, and liveness with two windows has no undo close: with both, its graph passed 9 GB in an hour.
    app_terminals_tlc(app_terminals_tlc_model AppTerminals AppTerminals.cfg pass)
    app_terminals_tlc(app_terminals_tlc_two AppTerminals AppTerminalsTwo.cfg pass)
    app_terminals_tlc(app_terminals_tlc_kept AppTerminals AppTerminalsKept.cfg pass)
    app_terminals_tlc(app_terminals_tlc_live AppTerminals AppTerminalsLive.cfg pass)
    app_terminals_tlc(app_terminals_tlc_model_full AppTerminals AppTerminalsFull.cfg pass)
    app_terminals_tlc(app_terminals_tlc_live_full AppTerminals AppTerminalsLiveFull.cfg pass)
    set_tests_properties(app_terminals_tlc_model_full app_terminals_tlc_live_full PROPERTIES
                         LABELS "model;nightly" TIMEOUT 0)
    # Reversed witnesses: each a broken server or window that must be refused.
    set(w witnesses/WAppTerminals)
    app_terminals_tlc(app_terminals_tlc_replay AppTerminals ${w}Replay.cfg invariant PROPERTY InputOnceInOrder)
    app_terminals_tlc(app_terminals_tlc_replay_create AppTerminals ${w}ReplayCreate.cfg invariant PROPERTY CreateOnce)
    app_terminals_tlc(app_terminals_tlc_resend AppTerminals ${w}ResendToNewRun.cfg invariant PROPERTY CreateOnce)
    app_terminals_tlc(app_terminals_tlc_any_epoch AppTerminals ${w}AnyEpoch.cfg invariant PROPERTY InputOnlyToItsRun)
    app_terminals_tlc(app_terminals_tlc_after_end AppTerminals ${w}InputAfterEnd.cfg action
                      PROPERTY NoInputUnlessRunning)
    app_terminals_tlc(app_terminals_tlc_detach_kills AppTerminals ${w}DetachKills.cfg action PROPERTY DetachKeepsRunning)
    app_terminals_tlc(app_terminals_tlc_restart_silent AppTerminals ${w}RestartSilent.cfg action PROPERTY RestartShown)
    app_terminals_tlc(app_terminals_tlc_reopen_gone AppTerminals ${w}ReopenGone.cfg action PROPERTY ReopenedLives)
    app_terminals_tlc(app_terminals_tlc_reopen_oldest AppTerminals ${w}ReopenOldest.cfg action PROPERTY NewestFirst)
    app_terminals_tlc(app_terminals_tlc_restart_kept AppTerminals ${w}RestartKept.cfg liveness
                      PROPERTY RestartNeverSilent)
    app_terminals_tlc(app_terminals_tlc_exit_hidden AppTerminals ${w}ExitHidden.cfg liveness PROPERTY ExitShown)
    app_terminals_tlc(app_terminals_tlc_apply_stalls AppTerminals ${w}ApplyStalls.cfg liveness PROPERTY ActionsApplied)
    foreach(seed ${terminals_trace_seeds})
        app_terminals_tlc(app_terminals_trace_${seed} AppTerminalsTrace AppTerminalsTrace.cfg pass
                          SEED ${seed} STEPS 200)
    endforeach()
    foreach(fault count fate epoch)
        app_terminals_tlc(app_terminals_trace_faulty_${fault} AppTerminalsTrace AppTerminalsTrace.cfg invariant
                          PROPERTY TraceMatches SEED 1 STEPS 200 FAULTY ${fault})
    endforeach()

    # The lines that left the screen, in the four places that hold them, at capacity 3 (4 in the nightly).
    app_terminals_tlc(app_terminal_history_tlc_model AppTerminalHistory AppTerminalHistory.cfg pass)
    app_terminals_tlc(app_terminal_history_tlc_model_full AppTerminalHistory AppTerminalHistoryFull.cfg pass)
    set_tests_properties(app_terminal_history_tlc_model_full PROPERTIES LABELS "model;nightly" TIMEOUT 0)
    set(w witnesses/WAppTerminalHistory)
    app_terminals_tlc(app_terminal_history_tlc_no_revision AppTerminalHistory ${w}NoRevision.cfg invariant
                      PROPERTY FollowIsExact)
    app_terminals_tlc(app_terminal_history_tlc_from_the_first AppTerminalHistory ${w}FromTheFirst.cfg invariant
                      PROPERTY SendIsExact)
    app_terminals_tlc(app_terminal_history_tlc_no_clear AppTerminalHistory ${w}NoClear.cfg invariant PROPERTY PaintIsExact)
    app_terminals_tlc(app_terminal_history_tlc_alt_blind AppTerminalHistory ${w}AltBlind.cfg invariant
                      PROPERTY PaintIsExact)
    foreach(seed 1 2 3)
        app_terminals_tlc(app_terminal_history_trace_${seed} AppTerminalHistoryTrace AppTerminalHistoryTrace.cfg pass
                          SEED ${seed} STEPS 300 WALK app_terminal_history_walk DATA AppTerminalHistoryTraceData)
    endforeach()
    app_terminals_tlc(app_terminal_history_trace_faulty AppTerminalHistoryTrace AppTerminalHistoryTrace.cfg invariant
                      PROPERTY TraceMatches SEED 1 STEPS 300 FAULTY paint WALK app_terminal_history_walk
                      DATA AppTerminalHistoryTraceData)

    # The title of a terminal across ssh sessions.
    app_terminals_tlc(app_terminal_label_tlc_model AppTerminalLabel AppTerminalLabel.cfg pass)
    set(w witnesses/WAppTerminalLabel)
    app_terminals_tlc(app_terminal_label_tlc_before AppTerminalLabel ${w}BeforeAtStart.cfg action PROPERTY BeforeIsOwn)
    app_terminals_tlc(app_terminal_label_tlc_sticks AppTerminalLabel ${w}MaskSticks.cfg action PROPERTY MaskEnds)
    app_terminals_tlc(app_terminal_label_tlc_no_mask AppTerminalLabel ${w}NoMask.cfg action PROPERTY EndRestores)
    app_terminals_tlc(app_terminal_label_tlc_no_tail AppTerminalLabel ${w}NoTail.cfg action PROPERTY TailRestores)
    foreach(seed 1 2 3)
        app_terminals_tlc(app_terminal_label_trace_${seed} AppTerminalLabelTrace AppTerminalLabelTrace.cfg pass
                          SEED ${seed} STEPS 300 WALK app_terminal_label_walk DATA AppTerminalLabelTraceData)
    endforeach()
    app_terminals_tlc(app_terminal_label_trace_faulty AppTerminalLabelTrace AppTerminalLabelTrace.cfg invariant
                      PROPERTY TraceMatches SEED 2 STEPS 300 FAULTY before WALK app_terminal_label_walk
                      DATA AppTerminalLabelTraceData)

    # The frames of a state: how far the server goes ahead of what the window has taken, over new links and second hellos.
    app_terminals_tlc(app_terminal_frames_tlc_model AppTerminalFrames AppTerminalFrames.cfg pass)
    app_terminals_tlc(app_terminal_frames_tlc_more AppTerminalFrames AppTerminalFramesMore.cfg pass)
    set(w witnesses/WAppTerminalFrames)
    app_terminals_tlc(app_terminal_frames_tlc_hello_keeps AppTerminalFrames ${w}HelloKeeps.cfg liveness PROPERTY Newest)
    app_terminals_tlc(app_terminal_frames_tlc_stale_word AppTerminalFrames ${w}StaleWord.cfg invariant PROPERTY Bounded)
    app_terminals_tlc(app_terminal_frames_tlc_no_wait AppTerminalFrames ${w}NoWait.cfg invariant PROPERTY Bounded)
    foreach(seed 1 2 3)
        app_terminals_tlc(app_terminal_frames_trace_${seed} AppTerminalFramesTrace AppTerminalFramesTrace.cfg pass
                          SEED ${seed} STEPS 300 WALK app_terminal_frames_walk DATA AppTerminalFramesTraceData)
    endforeach()
    app_terminals_tlc(app_terminal_frames_trace_faulty AppTerminalFramesTrace AppTerminalFramesTrace.cfg invariant
                      PROPERTY TraceMatches SEED 1 STEPS 300 FAULTY ack WALK app_terminal_frames_walk
                      DATA AppTerminalFramesTraceData)
endif()
