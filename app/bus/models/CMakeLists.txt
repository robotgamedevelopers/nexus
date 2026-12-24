if("$ENV{TLA2TOOLS_JAR}" STREQUAL "" OR NOT EXISTS "$ENV{TLA2TOOLS_JAR}")
    message(FATAL_ERROR "NEXUS_APP_BUS_MODELS is ON but TLA2TOOLS_JAR ('$ENV{TLA2TOOLS_JAR}') is not tla2tools.jar")
endif()
find_program(bus_java java)
if(NOT bus_java AND "$ENV{JAVA}" STREQUAL "")
    message(FATAL_ERROR "NEXUS_APP_BUS_MODELS is ON but there is no java on PATH (or JAVA)")
endif()

function(app_bus_tlc name module cfg expect)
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
    if(NEXUS_TLC_UNCAPPED)
        set(timeout 0)
    else()
        set(timeout 120)
    endif()
    set_tests_properties(${name} PROPERTIES LABELS model TIMEOUT ${timeout})
endfunction()

app_bus_tlc(app_bus_tlc AppBus AppBus.cfg pass)
app_bus_tlc(app_bus_tlc_silentlylost AppBus witnesses/WAppBusSilentlyLost.cfg invariant PROPERTY NeverSilentlyLost)
# Set aside (row 3.5): with the notice skipped, a set-aside message goes untold.
app_bus_tlc(app_bus_tlc_skipnotice AppBus witnesses/WAppBusSkipNotice.cfg invariant PROPERTY SetAsideNoticed)
app_bus_tlc(app_bus_tlc_doubletake AppBus witnesses/WAppBusDoubleTake.cfg invariant PROPERTY OneTaker)
app_bus_tlc(app_bus_tlc_midturnavailable AppBus witnesses/WAppBusMidTurnAvailable.cfg invariant PROPERTY AvailableNoMidTurn)
app_bus_tlc(app_bus_tlc_deliverwhileoff AppBus witnesses/WAppBusDeliverWhileOff.cfg invariant PROPERTY NoneWhileOff)
app_bus_tlc(app_bus_tlc_secretmessage AppBus witnesses/WAppBusSecretMessage.cfg invariant PROPERTY NoUnredactedSecret)
app_bus_tlc(app_bus_tlc_stackscheduled AppBus witnesses/WAppBusStackScheduled.cfg invariant PROPERTY NoStackedScheduled)
app_bus_tlc(app_bus_tlc_closerestores AppBus witnesses/WAppBusCloseRestores.cfg invariant PROPERTY ArchivedStaysArchived)
app_bus_tlc(app_bus_tlc_migratedrop AppBus witnesses/WAppBusMigrateDrop.cfg invariant PROPERTY NoMessageLostOnMigrate)
app_bus_tlc(app_bus_tlc_dispatchbehind AppBus witnesses/WAppBusDispatchBehind.cfg invariant PROPERTY OneUnconfirmedBatch)
app_bus_tlc(app_bus_tlc_revivebehind AppBus witnesses/WAppBusReviveBehind.cfg invariant PROPERTY OneUnconfirmedBatch)

foreach(seed 1 2 3)
    app_bus_tlc(app_bus_tlc_trace_${seed} AppBusTrace AppBusTrace.cfg pass
                WALK app_bus_walk DATA AppBusTraceData SEED ${seed} STEPS 300)
endforeach()
app_bus_tlc(app_bus_tlc_trace_faulty AppBusTrace AppBusTrace.cfg invariant PROPERTY Matches
            WALK app_bus_walk DATA AppBusTraceData SEED 1 STEPS 300 FAULTY silentlylost)
app_bus_tlc(app_bus_tlc_trace_faulty_migratedrop AppBusTrace AppBusTrace.cfg invariant PROPERTY Matches
            WALK app_bus_walk DATA AppBusTraceData SEED 1 STEPS 300 FAULTY migratedrop)
# The code taking a session's next batch behind its unconfirmed one: AppBus's DispatchSet has no step for it, and
# the trace must stop at the record before the walk's fault. Seed 1, as seeds 2 to 5 never dispatch while a batch is
# unconfirmed (the walk then fails by name: fault never reached).
app_bus_tlc(app_bus_tlc_trace_faulty_dispatchbehind AppBusTrace AppBusTrace.cfg deadlock
            WALK app_bus_walk DATA AppBusTraceData SEED 1 STEPS 300 FAULTY dispatchbehind)
app_bus_tlc(app_bus_tlc_trace_faulty_skipnotice AppBusTrace AppBusTrace.cfg invariant PROPERTY Matches
            WALK app_bus_walk DATA AppBusTraceData SEED 1 STEPS 300 FAULTY skipnotice)

# Swap row 3.1: the records in memory, shared until changed (app/bus/records.h), its reversed witnesses, and the walk of
# the real bus over a store that refuses, conflicts and is written by another.
app_bus_tlc(app_bus_tlc_kept AppBusKept AppBusKept.cfg pass)
app_bus_tlc(app_bus_tlc_kept_inplace AppBusKept witnesses/WAppBusKeptInplace.cfg invariant PROPERTY ReadersKeep)
app_bus_tlc(app_bus_tlc_kept_missed AppBusKept witnesses/WAppBusKeptMissed.cfg invariant PROPERTY KeptIsStore)
app_bus_tlc(app_bus_tlc_kept_keepwork AppBusKept witnesses/WAppBusKeptKeepwork.cfg invariant PROPERTY KeptIsStore)
app_bus_tlc(app_bus_tlc_kept_blind AppBusKept witnesses/WAppBusKeptBlind.cfg invariant PROPERTY KeptIsStore)
foreach(seed 1 2 3)
    app_bus_tlc(app_bus_tlc_kept_trace_${seed} AppBusKeptTrace AppBusKeptTrace.cfg pass
                WALK app_bus_kept_walk DATA AppBusKeptTraceData SEED ${seed} STEPS 120)
endforeach()
# A bus that does not read again after another wrote: the model cannot begin its next operation there.
app_bus_tlc(app_bus_tlc_kept_trace_faulty AppBusKeptTrace AppBusKeptTrace.cfg deadlock
            WALK app_bus_kept_walk DATA AppBusKeptTraceData SEED 1 STEPS 120 FAULTY stale)

# Swap row 3.1: what the bus forgets (app/bus/prune.h), its two reversed witnesses, and the walk of the real code.
app_bus_tlc(app_bus_tlc_prune AppBusPrune AppBusPrune.cfg pass)
app_bus_tlc(app_bus_tlc_prune_timers AppBusPrune AppBusPruneTimers.cfg pass)
app_bus_tlc(app_bus_tlc_prune_live AppBusPrune witnesses/WAppBusPruneLive.cfg invariant PROPERTY NeverPruneUndelivered)
app_bus_tlc(app_bus_tlc_prune_current AppBusPrune witnesses/WAppBusPruneCurrent.cfg invariant PROPERTY FiresOnce)
app_bus_tlc(app_bus_tlc_prune_aside AppBusPrune witnesses/WAppBusPruneAside.cfg invariant PROPERTY FiresOnce)
app_bus_tlc(app_bus_tlc_prune_open AppBusPrune witnesses/WAppBusPruneOpen.cfg invariant PROPERTY PrunedOnlyClosed)
app_bus_tlc(app_bus_tlc_prune_backward AppBusPrune witnesses/WAppBusPruneBackward.cfg invariant
            PROPERTY OccurrenceGivenOnce)
foreach(seed 1 2 3)
    app_bus_tlc(app_bus_tlc_prune_trace_${seed} AppBusPruneTrace AppBusPruneTrace.cfg pass
                WALK app_bus_prune_walk DATA AppBusPruneTraceData SEED ${seed} STEPS 300)
endforeach()
app_bus_tlc(app_bus_tlc_prune_trace_faulty_live AppBusPruneTrace AppBusPruneTrace.cfg invariant PROPERTY Matches
            WALK app_bus_prune_walk DATA AppBusPruneTraceData SEED 1 STEPS 300 FAULTY prunelive)
app_bus_tlc(app_bus_tlc_prune_trace_faulty_current AppBusPruneTrace AppBusPruneTrace.cfg invariant PROPERTY Matches
            WALK app_bus_prune_walk DATA AppBusPruneTraceData SEED 1 STEPS 300 FAULTY prunecurrent)
app_bus_tlc(app_bus_tlc_prune_trace_faulty_aside AppBusPruneTrace AppBusPruneTrace.cfg invariant PROPERTY Matches
            WALK app_bus_prune_walk DATA AppBusPruneTraceData SEED 1 STEPS 300 FAULTY pruneaside)

# The bridge to the outside message bus (bridge.h): the model, its liveness, its reversed witnesses, and the walk of
# the real OutsideBridge and BusEngine checked through BusBridgeTrace.tla; each faulty walk must leave the model.
app_bus_tlc(app_bus_tlc_bridge BusBridge BusBridge.cfg pass)
app_bus_tlc(app_bus_tlc_bridge_live BusBridge BusBridgeLive.cfg pass)
app_bus_tlc(app_bus_tlc_bridge_recordbeforerelay BusBridge witnesses/WBusBridgeRecordBeforeRelay.cfg invariant
            PROPERTY OutNothingLost)
app_bus_tlc(app_bus_tlc_bridge_resend BusBridge witnesses/WBusBridgeResend.cfg invariant PROPERTY OutAppliedOnce)
app_bus_tlc(app_bus_tlc_bridge_nodedupe BusBridge witnesses/WBusBridgeNoDedupe.cfg invariant PROPERTY InAppliedOnce)
app_bus_tlc(app_bus_tlc_bridge_recoverinflight BusBridge witnesses/WBusBridgeRecoverInFlight.cfg invariant
            PROPERTY WatchedIsSending)
app_bus_tlc(app_bus_tlc_bridge_refusedrequeued BusBridge witnesses/WBusBridgeRefusedRequeued.cfg invariant
            PROPERTY RefusedStaysNotSent)
app_bus_tlc(app_bus_tlc_bridge_keywithoutinbox BusBridge witnesses/WBusBridgeKeyWithoutInbox.cfg invariant
            PROPERTY InNothingLost)
foreach(seed 1 2 3)
    app_bus_tlc(app_bus_tlc_bridge_trace_${seed} BusBridgeTrace BusBridgeTrace.cfg pass
                WALK app_bus_bridge_walk DATA BusBridgeTraceData SEED ${seed} STEPS 300)
endforeach()
foreach(fault recordbeforerelay resend nodedupe keywithoutinbox recoverinflight refusedrequeued)
    app_bus_tlc(app_bus_tlc_bridge_trace_faulty_${fault} BusBridgeTrace BusBridgeTrace.cfg deadlock
                WALK app_bus_bridge_walk DATA BusBridgeTraceData SEED 1 STEPS 300 FAULTY ${fault})
endforeach()

# Stop and stay stopped (app/common/stop_rule.h; v1 #1272, #1295): the model, and its negative control.
app_bus_tlc(app_bus_tlc_stophold AppStopHold AppStopHold.cfg pass)
app_bus_tlc(app_bus_tlc_stophold_notrecorded AppStopHold witnesses/WAppStopHoldNotRecorded.cfg invariant
            PROPERTY NoTurnWhileStopped)
# Timers (models/RepeatWakes.tla, v1's model, kept where v1's notes_walk binds it too): the bus's own code walked
# by app_bus_repeat_wakes_walk and checked through models/RepeatWakesTrace.tla; each faulty walk must be rejected.
get_filename_component(app_bus_repo_models ${CMAKE_CURRENT_SOURCE_DIR}/../../../models ABSOLUTE)
function(app_bus_repeat_wakes_tlc name expect seed faulty)
    set(defs -DWORK=${CMAKE_CURRENT_BINARY_DIR}/work/${name} -DMODELS=${app_bus_repo_models}
             -DMODULE=RepeatWakesTrace -DCFG=RepeatWakesTrace.cfg -DEXPECT=${expect}
             -DWALK=$<TARGET_FILE:app_bus_repeat_wakes_walk> -DDATA=RepeatWakesTraceData -DSEED=${seed} -DSTEPS=300)
    if(NOT faulty STREQUAL "")
        list(APPEND defs -DFAULTY=${faulty})
    endif()
    add_test(NAME ${name} COMMAND ${CMAKE_COMMAND} ${defs} -P ${PROJECT_SOURCE_DIR}/cmake/tlc.cmake)
    if(NEXUS_TLC_UNCAPPED)
        set(timeout 0)
    else()
        set(timeout 120)
    endif()
    set_tests_properties(${name} PROPERTIES LABELS model TIMEOUT ${timeout})
endfunction()
foreach(seed 1 2 3)
    app_bus_repeat_wakes_tlc(app_bus_tlc_repeat_wakes_trace_${seed} pass ${seed} "")
endforeach()
app_bus_repeat_wakes_tlc(app_bus_tlc_repeat_wakes_trace_faulty_stack deadlock 1 stack)
app_bus_repeat_wakes_tlc(app_bus_tlc_repeat_wakes_trace_faulty_burst deadlock 1 burst)
