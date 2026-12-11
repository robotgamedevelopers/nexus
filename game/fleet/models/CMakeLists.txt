if("$ENV{TLA2TOOLS_JAR}" STREQUAL "" OR NOT EXISTS "$ENV{TLA2TOOLS_JAR}")
    message(FATAL_ERROR "NEXUS_GAME_FLEET_MODELS is ON but TLA2TOOLS_JAR ('$ENV{TLA2TOOLS_JAR}') is not tla2tools.jar")
endif()
find_program(fleet_java java)
if(NOT fleet_java AND "$ENV{JAVA}" STREQUAL "")
    message(FATAL_ERROR "NEXUS_GAME_FLEET_MODELS is ON but there is no java on PATH (or JAVA)")
endif()

function(game_fleet_tlc name module cfg expect)
    cmake_parse_arguments(T "NODEADLOCK" "PROPERTY;WALK;DATA;SEED;STEPS;FAULTY" "" ${ARGN})
    set(defs -DWORK=${CMAKE_CURRENT_BINARY_DIR}/work/${name} -DMODELS=${CMAKE_CURRENT_SOURCE_DIR}
             -DMODULE=${module} -DCFG=${cfg} -DEXPECT=${expect})
    if(T_PROPERTY)
        list(APPEND defs -DPROPERTY=${T_PROPERTY})
    endif()
    if(T_NODEADLOCK)
        list(APPEND defs -DNODEADLOCK=ON)
    endif()
    if(T_WALK)
        list(APPEND defs -DWALK=$<TARGET_FILE:${T_WALK}> -DSTARLARK_DIR=${PROJECT_SOURCE_DIR}
                 -DDATA=${T_DATA} -DSEED=${T_SEED} -DSTEPS=${T_STEPS})
        if(T_FAULTY)
            list(APPEND defs -DFAULTY=${T_FAULTY})
        endif()
    endif()
    add_test(NAME ${name} COMMAND ${CMAKE_COMMAND} ${defs} -P ${PROJECT_SOURCE_DIR}/cmake/tlc.cmake)
    set_tests_properties(${name} PROPERTIES LABELS model TIMEOUT 120)
endfunction()

game_fleet_tlc(game_fleet_tlc GameFleet GameFleet.cfg pass)
game_fleet_tlc(game_fleet_tlc_unauthwrite GameFleet witnesses/WGameFleetUnauthWrite.cfg invariant PROPERTY AuthWriteOnly)
game_fleet_tlc(game_fleet_tlc_unhistoredmutation GameFleet witnesses/WGameFleetUnhistoredMutation.cfg invariant PROPERTY HistoryExact)
game_fleet_tlc(game_fleet_tlc_duplicaterunid GameFleet witnesses/WGameFleetDuplicateRunId.cfg invariant PROPERTY IdempotentRunId)
game_fleet_tlc(game_fleet_tlc_unapprovedapply GameFleet witnesses/WGameFleetUnapprovedApply.cfg invariant PROPERTY ApprovedAndGuardedApply)
game_fleet_tlc(game_fleet_tlc_overdueignored GameFleet witnesses/WGameFleetOverdueIgnored.cfg invariant PROPERTY OverdueAlerted)
game_fleet_tlc(game_fleet_tlc_nonadminplay GameFleet witnesses/WGameFleetNonAdminPlay.cfg invariant PROPERTY AuthorizedPlayOnly)

foreach(seed 1 2 3)
    game_fleet_tlc(game_fleet_tlc_trace_${seed} GameFleetTrace GameFleetTrace.cfg pass
                   WALK nexus_game_fleet DATA GameFleetTraceData SEED ${seed} STEPS 300)
endforeach()
game_fleet_tlc(game_fleet_tlc_trace_faulty GameFleetTrace witnesses/WGameFleetTraceUnhistoredMutation.cfg invariant PROPERTY HistoryExact NODEADLOCK
               WALK nexus_game_fleet DATA GameFleetTraceData SEED 1 STEPS 300 FAULTY unhistoredmutation)
game_fleet_tlc(game_fleet_tlc_trace_faulty_unauthwrite GameFleetTrace witnesses/WGameFleetTraceUnauthWrite.cfg invariant PROPERTY AuthWriteOnly NODEADLOCK
               WALK nexus_game_fleet DATA GameFleetTraceData SEED 1 STEPS 300 FAULTY unauthwrite)
game_fleet_tlc(game_fleet_tlc_trace_faulty_duplicaterunid GameFleetTrace witnesses/WGameFleetTraceDuplicateRunId.cfg invariant PROPERTY IdempotentRunId NODEADLOCK
               WALK nexus_game_fleet DATA GameFleetTraceData SEED 1 STEPS 300 FAULTY duplicaterunid)
game_fleet_tlc(game_fleet_tlc_trace_faulty_unapprovedapply GameFleetTrace witnesses/WGameFleetTraceUnapprovedApply.cfg invariant PROPERTY ApprovedAndGuardedApply NODEADLOCK
               WALK nexus_game_fleet DATA GameFleetTraceData SEED 1 STEPS 300 FAULTY unapprovedapply)
game_fleet_tlc(game_fleet_tlc_trace_faulty_overdueignored GameFleetTrace witnesses/WGameFleetTraceOverdueIgnored.cfg invariant PROPERTY OverdueAlerted NODEADLOCK
               WALK nexus_game_fleet DATA GameFleetTraceData SEED 1 STEPS 300 FAULTY overdueignored)
game_fleet_tlc(game_fleet_tlc_trace_faulty_nonadminplay GameFleetTrace witnesses/WGameFleetTraceNonAdminPlay.cfg invariant PROPERTY AuthorizedPlayOnly NODEADLOCK
               WALK nexus_game_fleet DATA GameFleetTraceData SEED 1 STEPS 300 FAULTY nonadminplay)
