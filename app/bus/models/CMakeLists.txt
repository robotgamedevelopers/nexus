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

foreach(seed 1 2 3)
    app_bus_tlc(app_bus_tlc_trace_${seed} AppBusTrace AppBusTrace.cfg pass
                WALK app_bus_walk DATA AppBusTraceData SEED ${seed} STEPS 300)
endforeach()
app_bus_tlc(app_bus_tlc_trace_faulty AppBusTrace AppBusTrace.cfg invariant PROPERTY Matches
            WALK app_bus_walk DATA AppBusTraceData SEED 1 STEPS 300 FAULTY silentlylost)
app_bus_tlc(app_bus_tlc_trace_faulty_migratedrop AppBusTrace AppBusTrace.cfg invariant PROPERTY Matches
            WALK app_bus_walk DATA AppBusTraceData SEED 1 STEPS 300 FAULTY migratedrop)
app_bus_tlc(app_bus_tlc_trace_faulty_skipnotice AppBusTrace AppBusTrace.cfg invariant PROPERTY Matches
            WALK app_bus_walk DATA AppBusTraceData SEED 1 STEPS 300 FAULTY skipnotice)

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

# The bridge's inbound side (bus_hooks.h): the hook supervisor's model, its reversed witnesses, and the walk of the
# real BusHooks over the real OutsideBridge and BusEngine checked through BusHooksTrace.tla; each faulty walk must
# leave the model. The model's own check runs without deadlock checking: its time is bounded (MaxTime), so a state
# with every hook waiting past MaxTime has no next step by construction; the trace checks keep it.
app_bus_tlc(app_bus_tlc_hooks BusHooks BusHooks.cfg pass NODEADLOCK)
app_bus_tlc(app_bus_tlc_hooks_ackwithoutcommit BusHooks witnesses/WBusHooksAckWithoutCommit.cfg invariant
            PROPERTY InNothingLost NODEADLOCK)
app_bus_tlc(app_bus_tlc_hooks_restartatonce BusHooks witnesses/WBusHooksRestartAtOnce.cfg invariant
            PROPERTY BackoffKept NODEADLOCK)
app_bus_tlc(app_bus_tlc_hooks_rehookwhilerefused BusHooks witnesses/WBusHooksRehookWhileRefused.cfg invariant
            PROPERTY RehookOnlyOnLiveHook NODEADLOCK)
app_bus_tlc(app_bus_tlc_hooks_startwhilerunning BusHooks witnesses/WBusHooksStartWhileRunning.cfg invariant
            PROPERTY OneHookPerInbox NODEADLOCK)
app_bus_tlc(app_bus_tlc_hooks_releasenokill BusHooks witnesses/WBusHooksReleaseNoKill.cfg invariant
            PROPERTY NoHookOutlives NODEADLOCK)
foreach(seed 1 2 3)
    app_bus_tlc(app_bus_tlc_hooks_trace_${seed} BusHooksTrace BusHooksTrace.cfg pass
                WALK app_bus_hooks_walk DATA BusHooksTraceData SEED ${seed} STEPS 300)
endforeach()
foreach(fault ackwithoutcommit restartatonce rehookwhilerefused startwhilerunning releasenokill)
    app_bus_tlc(app_bus_tlc_hooks_trace_faulty_${fault} BusHooksTrace BusHooksTrace.cfg deadlock
                WALK app_bus_hooks_walk DATA BusHooksTraceData SEED 1 STEPS 300 FAULTY ${fault})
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
