# Game Layers S3 & S9 (UI) TLA+ model checks, reversed witnesses, and live Starlark+C++ trace checks.
if("$ENV{TLA2TOOLS_JAR}" STREQUAL "" OR NOT EXISTS "$ENV{TLA2TOOLS_JAR}")
    message(FATAL_ERROR "NEXUS_VIEWS_MODELS is ON but TLA2TOOLS_JAR ('$ENV{TLA2TOOLS_JAR}') is not tla2tools.jar")
endif()
find_program(views_java java)
if(NOT views_java AND "$ENV{JAVA}" STREQUAL "")
    message(FATAL_ERROR "NEXUS_VIEWS_MODELS is ON but there is no java on PATH (or JAVA)")
endif()

set(VIEWS_REPO_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../..")
set(SPRINT_MODELS_DIR "${VIEWS_REPO_ROOT}/scripts/sprint/models")

function(views_tlc name models_dir module cfg expect)
    cmake_parse_arguments(T "" "PROPERTY" "" ${ARGN})
    set(defs -DWORK=${CMAKE_CURRENT_BINARY_DIR}/work/${name} -DMODELS=${models_dir}
             -DMODULE=${module} -DCFG=${cfg} -DEXPECT=${expect})
    if(T_PROPERTY)
        list(APPEND defs -DPROPERTY=${T_PROPERTY})
    endif()
    add_test(NAME ${name} COMMAND ${CMAKE_COMMAND} ${defs} -P ${PROJECT_SOURCE_DIR}/cmake/tlc.cmake)
    set_tests_properties(${name} PROPERTIES LABELS model TIMEOUT 120)
endfunction()

# S3: GameViewsReload + 4 reversed witnesses
views_tlc(game_views_tlc "${CMAKE_CURRENT_SOURCE_DIR}" GameViewsReload GameViewsReload.cfg pass)
views_tlc(game_views_tlc_untestedlive "${CMAKE_CURRENT_SOURCE_DIR}" GameViewsReload witnesses/WGameViewsUntestedLive.cfg invariant PROPERTY TestedBeforeLive)
views_tlc(game_views_tlc_droplastgood "${CMAKE_CURRENT_SOURCE_DIR}" GameViewsReload witnesses/WGameViewsDropLastGood.cfg invariant PROPERTY LastGoodPreserved)
views_tlc(game_views_tlc_lockedbypass "${CMAKE_CURRENT_SOURCE_DIR}" GameViewsReload witnesses/WGameViewsLockedBypass.cfg invariant PROPERTY LockedSettingsPreserved)
views_tlc(game_views_tlc_tornuistate "${CMAKE_CURRENT_SOURCE_DIR}" GameViewsReload witnesses/WGameViewsTornUiState.cfg invariant PROPERTY AtomicReaderAndCleanEphemeral)

foreach(seed 1 2 3)
    add_test(
        NAME game_views_tlc_trace_${seed}
        COMMAND ${CMAKE_COMMAND}
            -DWORK=${CMAKE_CURRENT_BINARY_DIR}/work/game_views_tlc_trace_${seed}
            -DMODELS=${CMAKE_CURRENT_SOURCE_DIR}
            -DMODULE=GameViewsReloadTrace
            -DCFG=GameViewsReloadTrace.cfg
            -DEXPECT=pass
            -DWALK_CMD=$<TARGET_FILE:nexus_game_views_walk>
            -DREPO_ROOT=${VIEWS_REPO_ROOT}
            -DDATA=GameViewsReloadTraceData
            -DSEED=${seed}
            -DSTEPS=20
            -P ${PROJECT_SOURCE_DIR}/cmake/views_trace.cmake
    )
    set_tests_properties(game_views_tlc_trace_${seed} PROPERTIES LABELS model TIMEOUT 120)
endforeach()

add_test(
    NAME game_views_tlc_trace_faulty
    COMMAND ${CMAKE_COMMAND}
        -DWORK=${CMAKE_CURRENT_BINARY_DIR}/work/game_views_tlc_trace_faulty
        -DMODELS=${CMAKE_CURRENT_SOURCE_DIR}
        -DMODULE=GameViewsReloadTrace
        -DCFG=GameViewsReloadTrace.cfg
        -DEXPECT=deadlock
        -DWALK_CMD=$<TARGET_FILE:nexus_game_views_walk>
        -DREPO_ROOT=${VIEWS_REPO_ROOT}
        -DDATA=GameViewsReloadTraceData
        -DSEED=1
        -DSTEPS=10
        -DFAULTY=lockedbypass
        -P ${PROJECT_SOURCE_DIR}/cmake/views_trace.cmake
)
set_tests_properties(game_views_tlc_trace_faulty PROPERTIES LABELS model TIMEOUT 120)

# S9 UI: SprintDashboard + 3 reversed witnesses + live Starlark+C++ trace verification
views_tlc(sprint_dash_tlc "${SPRINT_MODELS_DIR}" SprintDashboard SprintDashboard.cfg pass)
views_tlc(sprint_dash_tlc_greywait "${SPRINT_MODELS_DIR}" SprintDashboard witnesses/WSprintDashGreyWait.cfg invariant PROPERTY R239WaitPrecedence)
views_tlc(sprint_dash_tlc_postdoneretry "${SPRINT_MODELS_DIR}" SprintDashboard witnesses/WSprintDashPostDoneRetry.cfg invariant PROPERTY NoPostDoneRetry)
views_tlc(sprint_dash_tlc_staleaction "${SPRINT_MODELS_DIR}" SprintDashboard witnesses/WSprintDashStaleAction.cfg invariant PROPERTY NoStaleAction)

foreach(seed 1 2 3)
    add_test(
        NAME sprint_dash_tlc_trace_${seed}
        COMMAND ${CMAKE_COMMAND}
            -DWORK=${CMAKE_CURRENT_BINARY_DIR}/work/sprint_dash_tlc_trace_${seed}
            -DMODELS=${SPRINT_MODELS_DIR}
            -DMODULE=SprintDashboardTrace
            -DCFG=SprintDashboardTrace.cfg
            -DEXPECT=pass
            -DWALK_CMD=$<TARGET_FILE:nexus_sprint_dash_walk>
            -DREPO_ROOT=${VIEWS_REPO_ROOT}
            -DDATA=SprintDashboardTraceData
            -DSEED=${seed}
            -DSTEPS=20
            -P ${PROJECT_SOURCE_DIR}/cmake/views_trace.cmake
    )
    set_tests_properties(sprint_dash_tlc_trace_${seed} PROPERTIES LABELS model TIMEOUT 120)
endforeach()

add_test(
    NAME sprint_dash_tlc_trace_faulty
    COMMAND ${CMAKE_COMMAND}
        -DWORK=${CMAKE_CURRENT_BINARY_DIR}/work/sprint_dash_tlc_trace_faulty
        -DMODELS=${SPRINT_MODELS_DIR}
        -DMODULE=SprintDashboardTrace
        -DCFG=SprintDashboardTrace.cfg
        -DEXPECT=deadlock
        -DWALK_CMD=$<TARGET_FILE:nexus_sprint_dash_walk>
        -DREPO_ROOT=${VIEWS_REPO_ROOT}
        -DDATA=SprintDashboardTraceData
        -DSEED=1
        -DSTEPS=10
        -DFAULTY=greywait
        -P ${PROJECT_SOURCE_DIR}/cmake/views_trace.cmake
)
set_tests_properties(sprint_dash_tlc_trace_faulty PROPERTIES LABELS model TIMEOUT 120)
