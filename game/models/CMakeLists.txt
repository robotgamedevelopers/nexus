# Game Layer S2+S4 TLA+ model checks: GamePolicyBus.tla, 7 reversed witnesses, and traced Starlark walks.
if("$ENV{TLA2TOOLS_JAR}" STREQUAL "" OR NOT EXISTS "$ENV{TLA2TOOLS_JAR}")
    message(FATAL_ERROR "NEXUS_GAME_MODELS is ON but TLA2TOOLS_JAR ('$ENV{TLA2TOOLS_JAR}') is not tla2tools.jar")
endif()
find_program(game_java java)
if(NOT game_java AND "$ENV{JAVA}" STREQUAL "")
    message(FATAL_ERROR "NEXUS_GAME_MODELS is ON but there is no java on PATH (or JAVA)")
endif()

set(game_tlc_script "${PROJECT_SOURCE_DIR}/../core/cmake/tlc.cmake")
set(game_walk_shim "${CMAKE_CURRENT_BINARY_DIR}/game_trace_walk.sh")
file(WRITE "${game_walk_shim}" "#!/bin/sh\nexec \"${GAME_RUNNER_BIN}\" trace \"${PROJECT_SOURCE_DIR}\" \"$@\"\n")
file(CHMOD "${game_walk_shim}" PERMISSIONS OWNER_READ OWNER_WRITE OWNER_EXECUTE GROUP_READ GROUP_EXECUTE WORLD_READ WORLD_EXECUTE)

function(game_tlc name module cfg expect)
    cmake_parse_arguments(T "NODEADLOCK" "PROPERTY;WALK_DATA;SEED;STEPS;FAULTY" "" ${ARGN})
    set(defs -DWORK=${CMAKE_CURRENT_BINARY_DIR}/work/${name} -DMODELS=${CMAKE_CURRENT_SOURCE_DIR}
             -DMODULE=${module} -DCFG=${cfg} -DEXPECT=${expect})
    if(T_PROPERTY)
        list(APPEND defs -DPROPERTY=${T_PROPERTY})
    endif()
    if(T_NODEADLOCK)
        list(APPEND defs -DNODEADLOCK=ON)
    endif()
    if(T_WALK_DATA)
        list(APPEND defs -DWALK=${game_walk_shim} -DDATA=${T_WALK_DATA} -DSEED=${T_SEED} -DSTEPS=${T_STEPS})
        if(T_FAULTY)
            list(APPEND defs -DFAULTY=${T_FAULTY})
        endif()
    endif()
    add_test(NAME ${name} COMMAND ${CMAKE_COMMAND} ${defs} -P ${game_tlc_script})
    if(NEXUS_TLC_UNCAPPED)
        set(timeout 0)
    else()
        set(timeout 120)
    endif()
    set_tests_properties(${name} PROPERTIES LABELS model TIMEOUT ${timeout})
endfunction()

game_tlc(game_tlc_policy_bus GamePolicyBus GamePolicyBus.cfg pass)
game_tlc(game_tlc_child_widen GamePolicyBus witnesses/WGameChildWidenWall.cfg invariant PROPERTY ChildWallBounded)
game_tlc(game_tlc_wrong_owner GamePolicyBus witnesses/WGameWrongOwnerKey.cfg invariant PROPERTY OwnerScopedCreds)
game_tlc(game_tlc_roadmap_prose GamePolicyBus witnesses/WGameRoadmapProseEdit.cfg invariant PROPERTY RoadmapProseIntact)
game_tlc(game_tlc_quiet_peer GamePolicyBus witnesses/WGameQuietPeerLeak.cfg invariant PROPERTY QuietPeerTurn)
game_tlc(game_tlc_cairn_overwrite GamePolicyBus witnesses/WGameCairnOverwrite.cfg invariant PROPERTY CairnAppendImmutable)
game_tlc(game_tlc_secrets_set GamePolicyBus witnesses/WGameSecretsSetLeak.cfg invariant PROPERTY SecretsSetSafe)
game_tlc(game_tlc_session_focus GamePolicyBus witnesses/WGameSessionStealFocus.cfg invariant PROPERTY SessionOpenSafe)

foreach(seed 1 2 3)
    game_tlc(game_tlc_trace_${seed} GamePolicyBusTrace GamePolicyBusTrace.cfg pass
             WALK_DATA GamePolicyBusTraceData SEED ${seed} STEPS 400)
endforeach()
game_tlc(game_tlc_trace_faulty GamePolicyBusTrace GamePolicyBusTrace.cfg invariant PROPERTY CairnAppendImmutable
         WALK_DATA GamePolicyBusTraceData SEED 1 STEPS 400 FAULTY overwrite)
game_tlc(game_tlc_trace_faulty_wrongowner GamePolicyBusTrace GamePolicyBusTrace.cfg invariant PROPERTY OwnerScopedCreds
         WALK_DATA GamePolicyBusTraceData SEED 1 STEPS 400 FAULTY wrongowner)
game_tlc(game_tlc_trace_faulty_childwiden GamePolicyBusTrace GamePolicyBusTrace.cfg invariant PROPERTY ChildWallBounded
         WALK_DATA GamePolicyBusTraceData SEED 1 STEPS 400 FAULTY childwiden)
game_tlc(game_tlc_trace_faulty_proseedit GamePolicyBusTrace GamePolicyBusTrace.cfg invariant PROPERTY RoadmapProseIntact
         WALK_DATA GamePolicyBusTraceData SEED 1 STEPS 400 FAULTY proseedit)
game_tlc(game_tlc_trace_faulty_quietleak GamePolicyBusTrace GamePolicyBusTrace.cfg invariant PROPERTY QuietPeerTurn
         WALK_DATA GamePolicyBusTraceData SEED 1 STEPS 400 FAULTY quietleak)
game_tlc(game_tlc_trace_faulty_rawsecret GamePolicyBusTrace GamePolicyBusTrace.cfg invariant PROPERTY SecretsSetSafe
         WALK_DATA GamePolicyBusTraceData SEED 1 STEPS 400 FAULTY rawsecret)
game_tlc(game_tlc_trace_faulty_stealfocus GamePolicyBusTrace GamePolicyBusTrace.cfg invariant PROPERTY SessionOpenSafe
         WALK_DATA GamePolicyBusTraceData SEED 1 STEPS 400 FAULTY stealfocus)
