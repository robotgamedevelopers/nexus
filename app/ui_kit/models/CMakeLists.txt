set(TLC "${CMAKE_CURRENT_SOURCE_DIR}/tlc.cmake")
set(MODELS "${CMAKE_CURRENT_SOURCE_DIR}")
set(WORK_BASE "${CMAKE_CURRENT_BINARY_DIR}/work")

if("$ENV{TLA2TOOLS_JAR}" STREQUAL "" OR NOT EXISTS "$ENV{TLA2TOOLS_JAR}")
    message(FATAL_ERROR "APP_UI_KIT_MODELS is ON but TLA2TOOLS_JAR is not set or does not exist")
endif()
find_program(NEXUS_TLC_JAVA java PATHS /opt/nova/sdk/bin /home/glenn/sdk/bin /usr/bin)
if(NOT NEXUS_TLC_JAVA)
    message(FATAL_ERROR "APP_UI_KIT_MODELS is ON but java was not found")
endif()

function(add_ui_kit_tlc_test name module cfg expect)
    cmake_parse_arguments(ARG "" "PROPERTY;WALK;DATA;SEED;STEPS;FAULTY;NODEADLOCK" "" ${ARGN})
    set(args
        -DWORK=${WORK_BASE}/${name}
        -DMODELS=${MODELS}
        -DMODULE=${module}
        -DCFG=${cfg}
        -DEXPECT=${expect}
        -DJAVA=${NEXUS_TLC_JAVA})
    if(ARG_PROPERTY)
        list(APPEND args -DPROPERTY=${ARG_PROPERTY})
    endif()
    if(ARG_NODEADLOCK)
        list(APPEND args -DNODEADLOCK=${ARG_NODEADLOCK})
    endif()
    if(ARG_WALK)
        list(APPEND args -DWALK=$<TARGET_FILE:${ARG_WALK}> -DDATA=${ARG_DATA} -DSEED=${ARG_SEED} -DSTEPS=${ARG_STEPS})
        if(ARG_FAULTY)
            list(APPEND args -DFAULTY=${ARG_FAULTY})
        endif()
    endif()
    add_test(NAME ${name} COMMAND ${CMAKE_COMMAND} ${args} -P "${TLC}")
    set_tests_properties(${name} PROPERTIES LABELS model)
    if(NOT NEXUS_TLC_UNCAPPED)
        set_tests_properties(${name} PROPERTIES TIMEOUT 120)
    endif()
endfunction()

add_ui_kit_tlc_test(ui_kit_model_game_ui_surface GameUiSurface GameUiSurface.cfg pass)
add_ui_kit_tlc_test(ui_kit_witness_broken_drops_last_good GameUiSurface witnesses/WGameUiBrokenDropsLastGood.cfg invariant PROPERTY LastGoodPreserved)
add_ui_kit_tlc_test(ui_kit_witness_reload_loses_draft GameUiSurface witnesses/WGameUiReloadLosesDraft.cfg invariant PROPERTY DraftPreservedAcrossReload)
add_ui_kit_tlc_test(ui_kit_witness_locked_rule_bypass GameUiSurface witnesses/WGameUiLockedRuleBypass.cfg invariant PROPERTY LockedRulesAlwaysIntact)
add_ui_kit_tlc_test(ui_kit_witness_unwatched_wake GameUiSurface witnesses/WGameUiUnwatchedWake.cfg invariant PROPERTY UnwatchedMutationNoEval)

foreach(seed IN ITEMS 1 2 3)
    add_ui_kit_tlc_test(ui_kit_trace_seed_${seed} GameUiSurfaceTrace GameUiSurfaceTrace.cfg pass
        WALK nexus_ui_kit_walk DATA GameUiSurfaceTraceData SEED ${seed} STEPS 30)
endforeach()

add_ui_kit_tlc_test(ui_kit_trace_faulty_broken_drops_last_good GameUiSurfaceTrace
    witnesses/WGameUiTraceBrokenDropsLastGood.cfg invariant
    PROPERTY LastGoodPreserved NODEADLOCK ON
    WALK nexus_ui_kit_walk DATA GameUiSurfaceTraceData SEED 1 STEPS 10 FAULTY broken_drops_last_good)
add_ui_kit_tlc_test(ui_kit_trace_faulty_unwatched_wake GameUiSurfaceTrace
    witnesses/WGameUiTraceUnwatchedWake.cfg invariant
    PROPERTY UnwatchedMutationNoEval NODEADLOCK ON
    WALK nexus_ui_kit_walk DATA GameUiSurfaceTraceData SEED 2 STEPS 10 FAULTY unwatched_wake)
add_ui_kit_tlc_test(ui_kit_trace_faulty_reload_loses_draft GameUiSurfaceTrace
    witnesses/WGameUiTraceReloadLosesDraft.cfg invariant
    PROPERTY DraftPreservedAcrossReload NODEADLOCK ON
    WALK nexus_ui_kit_walk DATA GameUiSurfaceTraceData SEED 1 STEPS 10 FAULTY reload_loses_draft)
add_ui_kit_tlc_test(ui_kit_trace_faulty_locked_rule_bypass GameUiSurfaceTrace
    witnesses/WGameUiTraceLockedRuleBypass.cfg invariant
    PROPERTY LockedRulesAlwaysIntact NODEADLOCK ON
    WALK nexus_ui_kit_walk DATA GameUiSurfaceTraceData SEED 2 STEPS 10 FAULTY locked_rule_bypass)
