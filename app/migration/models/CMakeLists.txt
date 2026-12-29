if("$ENV{TLA2TOOLS_JAR}" STREQUAL "" OR NOT EXISTS "$ENV{TLA2TOOLS_JAR}")
    message(FATAL_ERROR "APP_MIGRATION_MODELS is ON but TLA2TOOLS_JAR ('$ENV{TLA2TOOLS_JAR}') is not tla2tools.jar")
endif()
find_program(app_migration_java java)
if(NOT app_migration_java AND "$ENV{JAVA}" STREQUAL "")
    message(FATAL_ERROR "APP_MIGRATION_MODELS is ON but java is not on PATH")
endif()

function(app_migration_tlc name module cfg expect)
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
    if(APP_MIGRATION_TLC_UNCAPPED)
        set(timeout 0)
    else()
        set(timeout 120)
    endif()
    set_tests_properties(${name} PROPERTIES LABELS model TIMEOUT ${timeout})
endfunction()

app_migration_tlc(app_migration_tlc_model V1ToV2Handover V1ToV2Handover.cfg pass)
app_migration_tlc(app_migration_tlc_faulted V1ToV2Handover V1ToV2HandoverFaulted.cfg invariant PROPERTY NoSplitBrainWrites)
app_migration_tlc(app_migration_tlc_mutate_v1 V1ToV2Handover witnesses/WMigMutateV1InPlace.cfg invariant PROPERTY V1ByteIdenticalPreserved)
app_migration_tlc(app_migration_tlc_late_v1_mutation V1ToV2Handover witnesses/WMigLateV1Mutation.cfg invariant PROPERTY V1ByteIdenticalPreserved)
app_migration_tlc(app_migration_tlc_skip_quiesce V1ToV2Handover witnesses/WMigSkipQuiesce.cfg invariant PROPERTY SnapshotQuiesced)
app_migration_tlc(app_migration_tlc_incomplete V1ToV2Handover witnesses/WMigIncompleteImport.cfg invariant PROPERTY ZeroDataLossOnCommit)
app_migration_tlc(app_migration_tlc_unhealthy V1ToV2Handover witnesses/WMigPromoteUnhealthy.cfg invariant PROPERTY HealthGateEnforced)
app_migration_tlc(app_migration_tlc_split_brain V1ToV2Handover witnesses/WMigSplitBrainWrite.cfg invariant PROPERTY NoSplitBrainWrites)
app_migration_tlc(app_migration_tlc_drop_rollback V1ToV2Handover witnesses/WMigDropRollback.cfg invariant PROPERTY FailSafeRollbackOrRescue)
app_migration_tlc(app_migration_tlc_strand_service V1ToV2Handover witnesses/WMigServiceStranded.cfg invariant PROPERTY ServiceUnitConsistent)
app_migration_tlc(app_migration_tlc_early_unit_swap V1ToV2Handover witnesses/WMigEarlyUnitSwap.cfg invariant PROPERTY ServiceUnitConsistent)
app_migration_tlc(app_migration_tlc_marker_write_ignored V1ToV2Handover witnesses/WMigMarkerWriteIgnored.cfg invariant PROPERTY CommittedOnlyWithMarker)
app_migration_tlc(app_migration_tlc_marker_lost_on_boot V1ToV2Handover witnesses/WMigMarkerLostOnBoot.cfg invariant PROPERTY NoRollbackAfterV2Writes)
app_migration_tlc(app_migration_tlc_abort_ignores_unbootable V1ToV2Handover witnesses/WMigAbortIgnoresUnbootable.cfg invariant PROPERTY RollbackNeedsBootableV1)

# Seed 2 makes the committed marker's write uncertain and seed 5 commits cleanly (migration_walk.cpp, attempt 5).
foreach(seed 1 2 3 5)
    app_migration_tlc(app_migration_tlc_trace_${seed} V1ToV2HandoverTrace V1ToV2HandoverTrace.cfg pass
                      WALK app_migration_walk DATA V1ToV2HandoverTraceData SEED ${seed} STEPS 120)
endforeach()

app_migration_tlc(app_migration_tlc_trace_faulty_incomplete V1ToV2HandoverTrace V1ToV2HandoverTrace.cfg deadlock
                  WALK app_migration_walk DATA V1ToV2HandoverTraceData SEED 1 STEPS 60 FAULTY incomplete)
app_migration_tlc(app_migration_tlc_trace_faulty_unhealthy V1ToV2HandoverTrace V1ToV2HandoverTrace.cfg deadlock
                  WALK app_migration_walk DATA V1ToV2HandoverTraceData SEED 1 STEPS 60 FAULTY unhealthy)
app_migration_tlc(app_migration_tlc_trace_faulty_early_swap V1ToV2HandoverTrace V1ToV2HandoverTrace.cfg invariant PROPERTY Matches
                  WALK app_migration_walk DATA V1ToV2HandoverTraceData SEED 1 STEPS 60 FAULTY early_swap)

# The side-by-side importer (row 5.1): its own state machine, its reversed witnesses, and its trace walk.
app_migration_tlc(app_migration_tlc_import V1Import V1Import.cfg pass)
app_migration_tlc(app_migration_tlc_import_open_incomplete V1Import witnesses/WImpOpenIncomplete.cfg invariant PROPERTY NoOpenIncomplete)
app_migration_tlc(app_migration_tlc_import_marker_late V1Import witnesses/WImpMarkerLate.cfg invariant PROPERTY NoOpenPartial)
app_migration_tlc(app_migration_tlc_import_rerun_overwrites V1Import witnesses/WImpRerunOverwrites.cfg invariant PROPERTY CompleteStays)
app_migration_tlc(app_migration_tlc_import_write_v1 V1Import witnesses/WImpWriteV1.cfg invariant PROPERTY V1Untouched)
app_migration_tlc(app_migration_tlc_import_no_verify V1Import witnesses/WImpNoVerify.cfg invariant PROPERTY NoStaleImport)
foreach(seed 1 2 3)
    app_migration_tlc(app_migration_tlc_import_trace_${seed} V1ImportTrace V1ImportTrace.cfg pass
                      WALK app_migration_importer_walk DATA V1ImportTraceData SEED ${seed} STEPS 150)
endforeach()
app_migration_tlc(app_migration_tlc_import_trace_faulty_open V1ImportTrace V1ImportTrace.cfg deadlock
                  WALK app_migration_importer_walk DATA V1ImportTraceData SEED 1 STEPS 40 FAULTY open-incomplete)
# A walk whose v1 changes, unseen by the importer's check, a file the trace says was read: the code takes its snapshot
# where the model must read again, and TLC finds no step for it.
app_migration_tlc(app_migration_tlc_import_trace_faulty_blind V1ImportTrace V1ImportTrace.cfg deadlock
                  WALK app_migration_importer_walk DATA V1ImportTraceData SEED 1 STEPS 40 FAULTY blind-write)
# The real importer with its snapshot check turned off (a test-only option) while v1 changes what it read: the code
# takes a stale snapshot, which the model allows no step for.
app_migration_tlc(app_migration_tlc_import_trace_faulty_no_verify V1ImportTrace V1ImportTrace.cfg deadlock
                  WALK app_migration_importer_walk DATA V1ImportTraceData SEED 1 STEPS 40 FAULTY no-verify)

# The importer's gate (row 5.3): released only under v1's own store lock and as v1 was imported; its reversed witnesses and its trace walk.
app_migration_tlc(app_migration_tlc_import_gate V1Gate V1Gate.cfg pass)
app_migration_tlc(app_migration_tlc_import_gate_no_lock V1Gate witnesses/WGateNoLock.cfg invariant PROPERTY NoBothRun)
app_migration_tlc(app_migration_tlc_import_gate_unlock_first V1Gate witnesses/WGateUnlockFirst.cfg invariant
                  PROPERTY ReleaseUnderLock)
app_migration_tlc(app_migration_tlc_import_gate_stale V1Gate witnesses/WGateStale.cfg invariant PROPERTY NoStaleRelease)
app_migration_tlc(app_migration_tlc_import_gate_part V1Gate witnesses/WGatePart.cfg invariant PROPERTY NoPartRelease)
foreach(seed 1 2 3)
    app_migration_tlc(app_migration_tlc_import_gate_trace_${seed} V1GateTrace V1GateTrace.cfg pass
                      WALK app_migration_importer_gate_walk DATA V1GateTraceData SEED ${seed} STEPS 120)
endforeach()
app_migration_tlc(app_migration_tlc_import_gate_trace_faulty_no_lock V1GateTrace V1GateTrace.cfg deadlock
                  WALK app_migration_importer_gate_walk DATA V1GateTraceData SEED 1 STEPS 30 FAULTY no-lock)
