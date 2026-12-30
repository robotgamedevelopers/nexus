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
app_bus_tlc(app_bus_tlc_finish AppBus AppBusFinish.cfg pass)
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
# Row 3.8 (after commit): a refused finish forgotten gives a message twice; a note posted before its files are under
# its id is open without them.
app_bus_tlc(app_bus_tlc_finishforget AppBus witnesses/WAppBusFinishForget.cfg invariant PROPERTY OneTurnPerMessage)
app_bus_tlc(app_bus_tlc_postbeforefiles AppBus witnesses/WAppBusPostBeforeFiles.cfg invariant PROPERTY OpenNoteHasFiles)
# Row 3.8 (BUS-9): a send whose commit is uncertain told refused, as before; the resend would duplicate it.
app_bus_tlc(app_bus_tlc_uncertainasrefused AppBus witnesses/WAppBusUncertainAsRefused.cfg invariant PROPERTY RefusedMeansAbsent)
# Row 3.8 (BUS-1 restart half): a restart with a kept answer, decided by the driver's liveness and not by its record
# (EngineBusWakeSink::probe_attempt before), gives the message twice.
app_bus_tlc(app_bus_tlc_probebyliveness AppBus witnesses/WAppBusProbeByLiveness.cfg invariant PROPERTY OneTurnPerMessage)
# The driver's record is stored before the line is written: taken as proof, it tells a message nobody got delivered.
app_bus_tlc(app_bus_tlc_evidenceisproof AppBus witnesses/WAppBusEvidenceIsProof.cfg invariant PROPERTY DeliveredWasGiven)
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
app_bus_tlc(app_bus_tlc_trace_faulty_finishforget AppBusTrace AppBusTrace.cfg invariant PROPERTY Matches
            WALK app_bus_walk DATA AppBusTraceData SEED 1 STEPS 300 FAULTY finishforget)
# Seed 2: its walk restarts with a kept finish of the authoritative tab (seed 1's restart is of tab 2, which is never
# probed); the walk fails by name if the fault is not reached.
app_bus_tlc(app_bus_tlc_trace_faulty_probebyliveness AppBusTrace AppBusTrace.cfg invariant PROPERTY Matches
            WALK app_bus_walk DATA AppBusTraceData SEED 2 STEPS 300 FAULTY probebyliveness)
app_bus_tlc(app_bus_tlc_trace_faulty_evidenceisproof AppBusTrace AppBusTrace.cfg invariant PROPERTY Matches
            WALK app_bus_walk DATA AppBusTraceData SEED 2 STEPS 300 FAULTY evidenceisproof)
# The code taking a session's next batch behind its unconfirmed one: AppBus's DispatchSet has no step for it, and
# the trace must stop at the record before the walk's fault. Seed 1, as seeds 2 to 5 never dispatch while a batch is
# unconfirmed (the walk then fails by name: fault never reached).
app_bus_tlc(app_bus_tlc_trace_faulty_dispatchbehind AppBusTrace AppBusTrace.cfg deadlock
            WALK app_bus_walk DATA AppBusTraceData SEED 1 STEPS 300 FAULTY dispatchbehind)
app_bus_tlc(app_bus_tlc_trace_faulty_skipnotice AppBusTrace AppBusTrace.cfg invariant PROPERTY Matches
            WALK app_bus_walk DATA AppBusTraceData SEED 1 STEPS 300 FAULTY skipnotice)

# Swap row 3.1: what the bus forgets (app/bus/prune.h), its two reversed witnesses, and the walk of the real code.
app_bus_tlc(app_bus_tlc_prune AppBusPrune AppBusPrune.cfg pass)
app_bus_tlc(app_bus_tlc_prune_timers AppBusPrune AppBusPruneTimers.cfg pass)
app_bus_tlc(app_bus_tlc_prune_live AppBusPrune witnesses/WAppBusPruneLive.cfg invariant PROPERTY NeverPruneUndelivered)
app_bus_tlc(app_bus_tlc_prune_current AppBusPrune witnesses/WAppBusPruneCurrent.cfg invariant PROPERTY FiresOnce)
app_bus_tlc(app_bus_tlc_prune_aside AppBusPrune witnesses/WAppBusPruneAside.cfg invariant PROPERTY FiresOnce)
app_bus_tlc(app_bus_tlc_prune_open AppBusPrune witnesses/WAppBusPruneOpen.cfg invariant PROPERTY PrunedOnlyClosed)
app_bus_tlc(app_bus_tlc_strand_unknown AppBusPrune witnesses/WAppBusStrandUnknown.cfg invariant PROPERTY UnknownIsTold)
app_bus_tlc(app_bus_tlc_prune_backward AppBusPrune witnesses/WAppBusPruneBackward.cfg invariant
            PROPERTY OccurrenceGivenOnce)
foreach(seed 1 2 3)
    app_bus_tlc(app_bus_tlc_prune_trace_${seed} AppBusPruneTrace AppBusPruneTrace.cfg pass
                WALK app_bus_prune_walk DATA AppBusPruneTraceData SEED ${seed} STEPS 300)
endforeach()
app_bus_tlc(app_bus_tlc_prune_trace_faulty_live AppBusPruneTrace AppBusPruneTrace.cfg invariant PROPERTY Matches
            WALK app_bus_prune_walk DATA AppBusPruneTraceData SEED 1 STEPS 300 FAULTY prunelive)
app_bus_tlc(app_bus_tlc_prune_trace_faulty_strand AppBusPruneTrace AppBusPruneTrace.cfg invariant PROPERTY Matches
            WALK app_bus_prune_walk DATA AppBusPruneTraceData SEED 1 STEPS 300 FAULTY strandunknown)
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

# The person's /stop and /restart (AppRestart.tla): the owner's rules with no defect (Defects = {}), for a Codex AI
# and for one whose harness does not boot; its liveness; then the reversed cases. Each model fault, and each defect the
# code once had (AppRestart.tla, Defects), must break the invariant named. The traces of the code that bind this model (AppRestartTrace.tla, the walk
# app/tests/restart_walk.cpp) are registered in app/CMakeLists.txt, where the engine the walk drives is built.
# The whole model takes minutes of TLC, so it runs only where the 120 s cap is lifted (the nightly): the rules, their
# liveness, the rules at the bounds the walk keeps to (two queued prompts, two messages). Its state space is finite, and
# every field a tab gains multiplies it by both tabs: states that differ only in the mark of the last step are one there
# (AppRestart.tla View), and a field nothing reads any more is at rest (Rest). A new field that is not at rest when it
# says nothing belongs in Rest, with its argument. Every pull request runs the reversed cases below, in seconds, and the
# trace checks (app/CMakeLists.txt).
if(NEXUS_TLC_UNCAPPED)
    app_bus_tlc(app_bus_tlc_restart AppRestart AppRestart.cfg pass)
    app_bus_tlc(app_bus_tlc_restart_plain AppRestart AppRestartPlain.cfg pass)
    app_bus_tlc(app_bus_tlc_restart_live AppRestart AppRestartLive.cfg pass)
    app_bus_tlc(app_bus_tlc_restart_full AppRestart AppRestartFull.cfg pass)
    app_bus_tlc(app_bus_tlc_restart_plain_full AppRestart AppRestartPlainFull.cfg pass)
    # Where every start waits for what it needs (app/drivers/start_gate.cpp).
    app_bus_tlc(app_bus_tlc_restart_waits AppRestart AppRestartWaits.cfg pass)
    app_bus_tlc(app_bus_tlc_restart_waits_plain AppRestart AppRestartWaitsPlain.cfg pass)
    app_bus_tlc(app_bus_tlc_restart_waits_live AppRestart AppRestartWaitsLive.cfg pass)
endif()
app_bus_tlc(app_bus_tlc_restart_earlymail AppRestart witnesses/WAppRestartEarlyMail.cfg invariant
            PROPERTY HeldMailAfterPerson)
app_bus_tlc(app_bus_tlc_restart_deadready AppRestart witnesses/WAppRestartDeadReady.cfg invariant
            PROPERTY RestartAnswerTrue)
app_bus_tlc(app_bus_tlc_restart_oldlive AppRestart witnesses/WAppRestartOldLive.cfg invariant
            PROPERTY NoOldDriver)
# v2's defects before /restart was the stop path.
app_bus_tlc(app_bus_tlc_restart_noseengate AppRestart witnesses/WAppRestartNoSeenGate.cfg invariant
            PROPERTY RestartAnswerTrue)
app_bus_tlc(app_bus_tlc_restart_waitsforturn AppRestart witnesses/WAppRestartWaitsForTurn.cfg invariant
            PROPERTY NoOldDriver)
app_bus_tlc(app_bus_tlc_restart_waitsforturn_slate AppRestart witnesses/WAppRestartWaitsForTurnSlate.cfg invariant
            PROPERTY BlankSlateHolds)
app_bus_tlc(app_bus_tlc_restart_waitsforturn_stop AppRestart witnesses/WAppRestartWaitsForTurnStop.cfg invariant
            PROPERTY NothingStartsStopped)
app_bus_tlc(app_bus_tlc_restart_queuedisbusy AppRestart witnesses/WAppRestartQueuedIsBusy.cfg invariant
            PROPERTY HeldMailOnce)
app_bus_tlc(app_bus_tlc_restart_siblingkeepshold AppRestart witnesses/WAppRestartSiblingKeepsHold.cfg invariant
            PROPERTY HoldOnlyWhileOwed)
app_bus_tlc(app_bus_tlc_restart_killwithheld_slate AppRestart witnesses/WAppRestartKillWithheldSlate.cfg invariant
            PROPERTY BlankSlateHolds)
# The first #2144's defects.
app_bus_tlc(app_bus_tlc_restart_killwithheld AppRestart witnesses/WAppRestartKillWithheld.cfg invariant
            PROPERTY NoOldDriver)
app_bus_tlc(app_bus_tlc_restart_latch_hold AppRestart witnesses/WAppRestartLatchHold.cfg invariant
            PROPERTY HoldOnlyWhileOwed)
app_bus_tlc(app_bus_tlc_restart_latch_stop AppRestart witnesses/WAppRestartLatchStop.cfg invariant
            PROPERTY StopStays)
app_bus_tlc(app_bus_tlc_restart_latch_pending AppRestart witnesses/WAppRestartLatchPending.cfg invariant
            PROPERTY RestartPendingIsReal)
app_bus_tlc(app_bus_tlc_restart_enterkeepsrestart AppRestart witnesses/WAppRestartEnterKeepsRestart.cfg invariant
            PROPERTY RestartPendingIsReal)
app_bus_tlc(app_bus_tlc_restart_latch_neverends AppRestart witnesses/WAppRestartLatchNeverEnds.cfg temporal
            PROPERTY RestartEnds)
app_bus_tlc(app_bus_tlc_restart_readyatfork AppRestart witnesses/WAppRestartReadyAtFork.cfg invariant
            PROPERTY RestartAnswerTrue)
app_bus_tlc(app_bus_tlc_restart_pendinghidesexit AppRestart witnesses/WAppRestartPendingHidesExit.cfg invariant
            PROPERTY ReadyIsSeenAlive)
# The rules that read the last step's mark, asked of every step under View, as the whole model asks them.
app_bus_tlc(app_bus_tlc_restart_deadready_step AppRestart witnesses/WAppRestartDeadReadyStep.cfg action
            PROPERTY RestartAnswerTrueStep)
app_bus_tlc(app_bus_tlc_restart_killwithheld_slate_step AppRestart witnesses/WAppRestartKillWithheldSlateStep.cfg action
            PROPERTY BlankSlateHoldsStep)
app_bus_tlc(app_bus_tlc_restart_pendinghidesexit_step AppRestart witnesses/WAppRestartPendingHidesExitStep.cfg action
            PROPERTY ReadyIsSeenAliveStep)
app_bus_tlc(app_bus_tlc_restart_queuedisbusy_step AppRestart witnesses/WAppRestartQueuedIsBusyStep.cfg action
            PROPERTY HeldMailOnceStep)
# A start that waits for its definition and login (Needs).
app_bus_tlc(app_bus_tlc_restart_stopkeepswait AppRestart witnesses/WAppRestartStopKeepsWait.cfg invariant
            PROPERTY NothingStartsStopped)
app_bus_tlc(app_bus_tlc_restart_stopkeepsdriver AppRestart witnesses/WAppRestartStopKeepsDriver.cfg invariant
            PROPERTY StopEndsDriver)
app_bus_tlc(app_bus_tlc_restart_siblingwaits AppRestart witnesses/WAppRestartSiblingWaits.cfg invariant
            PROPERTY NothingStartsStopped)
app_bus_tlc(app_bus_tlc_restart_promptdropped AppRestart witnesses/WAppRestartPromptDropped.cfg invariant
            PROPERTY PromptKept)
app_bus_tlc(app_bus_tlc_restart_refusalcounts AppRestart witnesses/WAppRestartRefusalCounts.cfg invariant
            PROPERTY RefusalKeepsWork)
app_bus_tlc(app_bus_tlc_restart_refusalretries AppRestart witnesses/WAppRestartRefusalRetries.cfg invariant
            PROPERTY RefusalKeepsWork)
app_bus_tlc(app_bus_tlc_restart_nologin AppRestart witnesses/WAppRestartNoLogin.cfg invariant
            PROPERTY OnlyThroughGate)

# Mail from a cut turn is recovered once, with a resend notice only where it may have been read.
# The cold-crash walk is app/tests/cut_mail_walk.cpp, registered in app/CMakeLists.txt.
app_bus_tlc(app_bus_tlc_cut_mail AppCutMail AppCutMail.cfg pass NODEADLOCK)
app_bus_tlc(app_bus_tlc_cut_mail_holds AppCutMail AppCutMailHolds.cfg pass NODEADLOCK)
foreach(w Dropped:OncePerCut ForgetsSteers:OncePerCut Unmarked:AgainSaysSo EndedToo:OncePerCut
          WakesStopped:StoppedIsNotWoken TwoPlaces:OneOwner MarksUnwritten:NeverMarksFirst Late:ReplayFirst)
    string(REPLACE ":" ";" parts "${w}")
    list(GET parts 0 witness)
    list(GET parts 1 property)
    app_bus_tlc(app_bus_tlc_cut_mail_${witness} AppCutMail witnesses/WAppCutMail${witness}.cfg invariant
                PROPERTY ${property} NODEADLOCK)
endforeach()

# Another AI's message to an AI whose driver is not running (row 2.6, t-sp-peer-start): the rule, then each reversed
# case, which must break the invariant named. The code is bound to it by the engine walk of the session manager and the
# bus: AppRestart.tla carries the same start and the same count of failed starts (app/tests/restart_walk.cpp).
app_bus_tlc(app_bus_tlc_peer_start AppPeerStart AppPeerStart.cfg pass)
app_bus_tlc(app_bus_tlc_peer_start_stopped AppPeerStart witnesses/WAppPeerStartStartsStopped.cfg invariant
            PROPERTY NoStartWhileHeld)
app_bus_tlc(app_bus_tlc_peer_start_signedout AppPeerStart witnesses/WAppPeerStartStartsSignedOut.cfg invariant
            PROPERTY NoStartWhileHeld)
app_bus_tlc(app_bus_tlc_peer_start_credits AppPeerStart witnesses/WAppPeerStartStartsCredits.cfg invariant
            PROPERTY NoStartWhileHeld)
app_bus_tlc(app_bus_tlc_peer_start_endless AppPeerStart witnesses/WAppPeerStartEndlessStarts.cfg invariant
            PROPERTY StartsBounded)
app_bus_tlc(app_bus_tlc_peer_start_everytick AppPeerStart witnesses/WAppPeerStartRetryEveryTick.cfg invariant
            PROPERTY NoAttemptBeforeRetry)
app_bus_tlc(app_bus_tlc_peer_start_nofeed AppPeerStart witnesses/WAppPeerStartNoFeed.cfg invariant
            PROPERTY NoAttemptWhileHeld)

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
