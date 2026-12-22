# Scripting Layer S7+S8 TLA+ model checks, reversed witnesses, and live Starlark trace checks.
if("$ENV{TLA2TOOLS_JAR}" STREQUAL "" OR NOT EXISTS "$ENV{TLA2TOOLS_JAR}")
    message(FATAL_ERROR "NEXUS_SPRINT_MODELS is ON but TLA2TOOLS_JAR ('$ENV{TLA2TOOLS_JAR}') is not tla2tools.jar")
endif()
find_program(sprint_java java)
if(NOT sprint_java AND "$ENV{JAVA}" STREQUAL "")
    message(FATAL_ERROR "NEXUS_SPRINT_MODELS is ON but there is no java on PATH (or JAVA)")
endif()

function(sprint_tlc name module cfg expect)
    cmake_parse_arguments(T "" "PROPERTY;WALK_BIN;REPO_ROOT;DATA;SEED;STEPS;FAULTY" "" ${ARGN})
    set(defs -DWORK=${CMAKE_CURRENT_BINARY_DIR}/work/${name} -DMODELS=${CMAKE_CURRENT_SOURCE_DIR}
             -DMODULE=${module} -DCFG=${cfg} -DEXPECT=${expect})
    if(T_PROPERTY)
        list(APPEND defs -DPROPERTY=${T_PROPERTY})
    endif()
    add_test(NAME ${name} COMMAND ${CMAKE_COMMAND} ${defs} -P ${PROJECT_SOURCE_DIR}/cmake/tlc.cmake)
    set_tests_properties(${name} PROPERTIES LABELS model TIMEOUT 120)
endfunction()

sprint_tlc(game_sprint_tlc GameSprint GameSprint.cfg pass)
sprint_tlc(game_sprint_tlc_selfreview GameSprint witnesses/WGameSprintSelfReview.cfg invariant PROPERTY NoSelfReview)
sprint_tlc(game_sprint_tlc_dealtoheld GameSprint witnesses/WGameSprintDealToHeld.cfg invariant PROPERTY NeverDealToHeld)
sprint_tlc(game_sprint_tlc_doubleclaim GameSprint witnesses/WGameSprintDoubleClaim.cfg invariant PROPERTY SingleWorkerPerAttempt)
sprint_tlc(game_sprint_tlc_landunreviewed GameSprint witnesses/WGameSprintLandUnreviewed.cfg invariant PROPERTY LandedRequiresReadAndGate)
sprint_tlc(game_sprint_tlc_pathsviolation GameSprint witnesses/WGameSprintPathsViolation.cfg invariant PROPERTY PathsConfined)
sprint_tlc(game_sprint_tlc_postdoneretry GameSprint witnesses/WGameSprintPostDoneRetry.cfg invariant PROPERTY NoPostDoneLandRateRetry)
sprint_tlc(game_sprint_tlc_selfunhold GameSprint witnesses/WGameSprintSelfUnhold.cfg invariant PROPERTY HeldServerOwned)
sprint_tlc(game_sprint_tlc_rawcardwrite GameSprint witnesses/WGameSprintRawCardWrite.cfg invariant PROPERTY HeldCardStaysHeld)

foreach(seed 1 2 3)
    add_test(
        NAME game_sprint_tlc_trace_${seed}
        COMMAND ${CMAKE_COMMAND}
            -DWORK=${CMAKE_CURRENT_BINARY_DIR}/work/game_sprint_tlc_trace_${seed}
            -DMODELS=${CMAKE_CURRENT_SOURCE_DIR}
            -DMODULE=GameSprintTrace
            -DCFG=GameSprintTrace.cfg
            -DEXPECT=pass
            -DWALK_CMD=${sprint_runner_bin}
            -DREPO_ROOT=${sprint_repo_root}
            -DDATA=GameSprintTraceData
            -DSEED=${seed}
            -DSTEPS=25
            -P ${PROJECT_SOURCE_DIR}/cmake/sprint_trace.cmake
    )
    set_tests_properties(game_sprint_tlc_trace_${seed} PROPERTIES LABELS model TIMEOUT 120)
endforeach()

add_test(
    NAME game_sprint_tlc_trace_faulty
    COMMAND ${CMAKE_COMMAND}
        -DWORK=${CMAKE_CURRENT_BINARY_DIR}/work/game_sprint_tlc_trace_faulty
        -DMODELS=${CMAKE_CURRENT_SOURCE_DIR}
        -DMODULE=GameSprintTrace
        -DCFG=GameSprintTrace.cfg
        -DEXPECT=deadlock
        -DWALK_CMD=${sprint_runner_bin}
        -DREPO_ROOT=${sprint_repo_root}
        -DDATA=GameSprintTraceData
        -DSEED=1
        -DSTEPS=12
        -DFAULTY=dealtoheld
        -P ${PROJECT_SOURCE_DIR}/cmake/sprint_trace.cmake
)
set_tests_properties(game_sprint_tlc_trace_faulty PROPERTIES LABELS model TIMEOUT 120)
