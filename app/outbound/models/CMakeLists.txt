# OutboundCall.tla (label model): the model at capacity, its reversed witnesses, and the trace walk of the real client.
if("$ENV{TLA2TOOLS_JAR}" STREQUAL "" OR NOT EXISTS "$ENV{TLA2TOOLS_JAR}")
    message(FATAL_ERROR "NEXUS_OUTBOUND_MODELS is ON but TLA2TOOLS_JAR ('$ENV{TLA2TOOLS_JAR}') is not tla2tools.jar")
endif()

set(outbound_tlc_script "${CMAKE_CURRENT_SOURCE_DIR}/../../../core/cmake/tlc.cmake")

function(outbound_tlc name module cfg expect)
    cmake_parse_arguments(T "" "PROPERTY;WALK;DATA;SEED;STEPS;FAULTY" "" ${ARGN})
    set(defs -DWORK=${CMAKE_CURRENT_BINARY_DIR}/work/${name} -DMODELS=${CMAKE_CURRENT_SOURCE_DIR}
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
    add_test(NAME ${name} COMMAND ${CMAKE_COMMAND} ${defs} -P ${outbound_tlc_script})
    if(NEXUS_TLC_UNCAPPED)
        set(timeout 0)
    else()
        set(timeout 120)
    endif()
    set_tests_properties(${name} PROPERTIES LABELS model TIMEOUT ${timeout})
endfunction()

outbound_tlc(app_outbound_tlc OutboundCall OutboundCall.cfg pass)
outbound_tlc(app_outbound_tlc_lease_early OutboundCall witnesses/WOutboundLeaseEarly.cfg invariant
             PROPERTY PostQuantumBeforeSecret)
outbound_tlc(app_outbound_tlc_send_classical OutboundCall witnesses/WOutboundSendClassical.cfg invariant
             PROPERTY PostQuantumBeforeBytes)
outbound_tlc(app_outbound_tlc_keep_secret OutboundCall witnesses/WOutboundKeepSecret.cfg invariant
             PROPERTY SecretWipedWhenDone)
outbound_tlc(app_outbound_tlc_unbounded OutboundCall witnesses/WOutboundUnbounded.cfg invariant
             PROPERTY KeptWithinBound)
outbound_tlc(app_outbound_tlc_late OutboundCall witnesses/WOutboundLate.cfg invariant PROPERTY NoLateProgress)
outbound_tlc(app_outbound_tlc_unredacted OutboundCall witnesses/WOutboundUnredacted.cfg invariant
             PROPERTY ErrorsCarryNoSecret)

foreach(seed 1 2 3)
    outbound_tlc(app_outbound_tlc_trace_${seed} OutboundCallTrace OutboundCallTrace.cfg pass
                 WALK app_outbound_walk DATA OutboundCallTraceData SEED ${seed} STEPS 400)
endforeach()
outbound_tlc(app_outbound_tlc_trace_faulty OutboundCallTrace OutboundCallTrace.cfg invariant PROPERTY Matches
             WALK app_outbound_walk DATA OutboundCallTraceData SEED 1 STEPS 400 FAULTY keep-secret)

# The mail walk: nexus_mail list sessions over the same connection, checked by the same trace module at a bound of 400.
foreach(seed 1 2 3)
    outbound_tlc(app_outbound_tlc_mail_trace_${seed} OutboundCallTrace OutboundCallMailTrace.cfg pass
                 WALK app_outbound_mail_walk DATA OutboundCallTraceData SEED ${seed} STEPS 400)
endforeach()
outbound_tlc(app_outbound_tlc_mail_trace_faulty OutboundCallTrace OutboundCallMailTrace.cfg invariant PROPERTY Matches
             WALK app_outbound_mail_walk DATA OutboundCallTraceData SEED 1 STEPS 400 FAULTY keep-secret)

# AnswerRoom.tla: the memory large answers share, its reversed witnesses, and the walk of the real queue.
outbound_tlc(app_outbound_tlc_room AnswerRoom AnswerRoom.cfg pass)
outbound_tlc(app_outbound_tlc_room_over AnswerRoom witnesses/WAnswerRoomOver.cfg invariant PROPERTY WithinRoom)
outbound_tlc(app_outbound_tlc_room_lost AnswerRoom witnesses/WAnswerRoomLost.cfg invariant PROPERTY WaitsOnlyForRoom)
outbound_tlc(app_outbound_tlc_room_in_order AnswerRoom witnesses/WAnswerRoomInOrderOnly.cfg action PROPERTY TakesTurns)
outbound_tlc(app_outbound_tlc_room_ties AnswerRoom witnesses/WAnswerRoomTiesByAge.cfg action PROPERTY TakesTurns)
foreach(seed 1 2 3)
    outbound_tlc(app_outbound_tlc_room_trace_${seed} AnswerRoomTrace AnswerRoomTrace.cfg pass
                 WALK app_outbound_answer_room_walk DATA AnswerRoomTraceData SEED ${seed} STEPS 100)
endforeach()
outbound_tlc(app_outbound_tlc_room_trace_bad AnswerRoomTrace AnswerRoomTrace.cfg invariant PROPERTY Matches
             WALK app_outbound_answer_room_walk DATA AnswerRoomTraceData SEED 1 STEPS 100 FAULTY stuck)
