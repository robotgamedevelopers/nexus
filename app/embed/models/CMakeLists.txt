if("$ENV{TLA2TOOLS_JAR}" STREQUAL "" OR NOT EXISTS "$ENV{TLA2TOOLS_JAR}")
    message(FATAL_ERROR "NEXUS_EMBED_MODELS is ON but TLA2TOOLS_JAR ('$ENV{TLA2TOOLS_JAR}') is not tla2tools.jar")
endif()
find_program(nexus_embed_java java)
if(NOT nexus_embed_java AND "$ENV{JAVA}" STREQUAL "")
    message(FATAL_ERROR "NEXUS_EMBED_MODELS is ON but java is not on PATH")
endif()

function(nexus_embed_tlc name module cfg expect)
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
        list(APPEND defs -DWALK=$<TARGET_FILE:${T_WALK}> -DDATA=${T_DATA} -DSEED=${T_SEED} -DSTEPS=${T_STEPS})
        if(T_FAULTY)
            list(APPEND defs -DFAULTY=${T_FAULTY})
        endif()
    endif()
    add_test(NAME ${name} COMMAND ${CMAKE_COMMAND} ${defs} -P ${PROJECT_SOURCE_DIR}/cmake/tlc.cmake)
    if(NEXUS_EMBED_TLC_UNCAPPED)
        set(timeout 0)
    else()
        set(timeout 600)
    endif()
    set_tests_properties(${name} PROPERTIES LABELS model TIMEOUT ${timeout})
endfunction()

# The model, and its reversed witnesses: each broken variant must break the invariant it names.
nexus_embed_tlc(embed_tlc_outbox EmbedOutbox EmbedOutbox.cfg pass)
nexus_embed_tlc(embed_tlc_outbox_overfill EmbedOutbox witnesses/WEmbedOutboxOverfill.cfg invariant PROPERTY Bounded)
nexus_embed_tlc(embed_tlc_outbox_lifo EmbedOutbox witnesses/WEmbedOutboxLifo.cfg invariant PROPERTY InOrder)
nexus_embed_tlc(embed_tlc_outbox_post_after_close EmbedOutbox witnesses/WEmbedOutboxPostAfterClose.cfg invariant
                PROPERTY NoPostAfterClose)
nexus_embed_tlc(embed_tlc_outbox_frameback EmbedOutbox witnesses/WEmbedOutboxFrameBack.cfg invariant PROPERTY InOrder)

# The code bound to the model: seeded walks of the real Outbox, each step a model step. Never with -deadlock: a step
# the spec cannot take leaves TLC no successor, which must fail the run; the trace's end stutters (UNCHANGED), so a
# trace consumed to its end is no deadlock.
foreach(seed 1 2 3)
    nexus_embed_tlc(embed_tlc_outbox_trace_${seed} EmbedOutboxTrace EmbedOutboxTrace.cfg pass
                    WALK embed_outbox_walk DATA EmbedOutboxTraceData SEED ${seed} STEPS 400)
endforeach()

# The binding is not vacuous: a real walk with one record rewritten into a step the spec cannot take must go red.
nexus_embed_tlc(embed_tlc_outbox_trace_corrupt EmbedOutboxTrace EmbedOutboxTrace.cfg deadlock
                WALK embed_outbox_walk DATA EmbedOutboxTraceData SEED 1 STEPS 400 FAULTY corrupt)

# Reversed trace witnesses: the real Outbox with a fault set must be rejected by the un-faulted model.
nexus_embed_tlc(embed_tlc_outbox_trace_overfill EmbedOutboxTrace EmbedOutboxTrace.cfg deadlock
                WALK embed_outbox_walk DATA EmbedOutboxTraceData SEED 1 STEPS 400 FAULTY overfill)
nexus_embed_tlc(embed_tlc_outbox_trace_lifo EmbedOutboxTrace EmbedOutboxTrace.cfg invariant PROPERTY Matches NODEADLOCK
                WALK embed_outbox_walk DATA EmbedOutboxTraceData SEED 1 STEPS 400 FAULTY lifo)
nexus_embed_tlc(embed_tlc_outbox_trace_post_after_close EmbedOutboxTrace EmbedOutboxTrace.cfg deadlock
                WALK embed_outbox_walk DATA EmbedOutboxTraceData SEED 1 STEPS 400 FAULTY postafterclose)
nexus_embed_tlc(embed_tlc_outbox_trace_frameback EmbedOutboxTrace EmbedOutboxTrace.cfg deadlock
                WALK embed_outbox_walk DATA EmbedOutboxTraceData SEED 1 STEPS 400 FAULTY frameback)
