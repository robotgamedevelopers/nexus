if("$ENV{TLA2TOOLS_JAR}" STREQUAL "" OR NOT EXISTS "$ENV{TLA2TOOLS_JAR}")
    message(FATAL_ERROR "APP_DRIVERS_MODELS is ON but TLA2TOOLS_JAR ('$ENV{TLA2TOOLS_JAR}') is not tla2tools.jar")
endif()
find_program(app_drivers_java java)
if(NOT app_drivers_java AND "$ENV{JAVA}" STREQUAL "")
    message(FATAL_ERROR "APP_DRIVERS_MODELS is ON but java is not on PATH")
endif()

function(app_drivers_tlc name module cfg expect)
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
    if(APP_DRIVERS_TLC_UNCAPPED)
        set(timeout 0)
    else()
        set(timeout 120)
    endif()
    set_tests_properties(${name} PROPERTIES LABELS model TIMEOUT ${timeout})
endfunction()

app_drivers_tlc(app_drivers_tlc_model AppDrivers AppDrivers.cfg pass NODEADLOCK)
app_drivers_tlc(app_drivers_tlc_open_failures AppDrivers AppDriversOpenFailures.cfg pass NODEADLOCK)
app_drivers_tlc(app_drivers_tlc_overlapping AppDrivers witnesses/WAppDriversOverlappingTurns.cfg invariant PROPERTY OneTurn)
app_drivers_tlc(app_drivers_tlc_wake_held AppDrivers witnesses/WAppDriversWakeWhileThrottled.cfg invariant PROPERTY NothingSentWhileHeld)
app_drivers_tlc(app_drivers_tlc_peer_steer_held AppDrivers witnesses/WAppDriversPeerSteerWhileHeld.cfg invariant PROPERTY NothingSentWhileHeld)
app_drivers_tlc(app_drivers_tlc_admin_zero AppDrivers witnesses/WAppDriversAdminStartZero.cfg invariant PROPERTY AdminStartRespectsZeroQuota)
app_drivers_tlc(app_drivers_tlc_unverified_cli AppDrivers witnesses/WAppDriversUnverifiedCli.cfg invariant PROPERTY VerifiedCliOnly)
app_drivers_tlc(app_drivers_tlc_concurrent_steer AppDrivers witnesses/WAppDriversConcurrentSteer.cfg invariant PROPERTY SteersSerializedFifo)
app_drivers_tlc(app_drivers_tlc_lose_queued AppDrivers witnesses/WAppDriversLoseQueued.cfg invariant PROPERTY NoQueuedPromptLost)
app_drivers_tlc(app_drivers_tlc_open_wipes_steers AppDrivers witnesses/WAppDriversOpenWipesSteers.cfg invariant PROPERTY SteerRecordsKept)
app_drivers_tlc(app_drivers_tlc_phantom_steer AppDrivers witnesses/WAppDriversPhantomSteer.cfg invariant PROPERTY NoPhantomSteer)
app_drivers_tlc(app_drivers_tlc_no_encoded_check AppDrivers witnesses/WAppDriversNoEncodedCheck.cfg invariant PROPERTY QueuedOnlyIfItFits)
app_drivers_tlc(app_drivers_tlc_retry_too_large AppDrivers witnesses/WAppDriversRetryTooLarge.cfg invariant PROPERTY TooLargeNeverKept)
app_drivers_tlc(app_drivers_tlc_submit_skips AppDrivers witnesses/WAppDriversSubmitSkips.cfg invariant PROPERTY OldestFirst)
# Row 2.7: a driver's wake never queues, never opens a turn of a stopped AI, and nothing opens one signed out.
app_drivers_tlc(app_drivers_tlc_queue_wake AppDrivers witnesses/WAppDriversQueueWake.cfg invariant PROPERTY WakeNeverQueued)
app_drivers_tlc(app_drivers_tlc_wake_on_stopped AppDrivers witnesses/WAppDriversWakeOnStopped.cfg invariant PROPERTY StoppedOpensNothing)
app_drivers_tlc(app_drivers_tlc_wake_signed_out AppDrivers witnesses/WAppDriversWakeSignedOut.cfg invariant PROPERTY SignedOutOpensNothing)

# Row 3.8 (after-commit): commit first, and a failed commit is a fail-stop. Each reversed witness sends, wakes or tells
# after the failure, as the code did before; the walks below end at a failed commit (MemFs fail_next_write).
app_drivers_tlc(app_drivers_tlc_commit_failures AppDrivers AppDriversCommitFailures.cfg pass NODEADLOCK)
app_drivers_tlc(app_drivers_tlc_commit_failures_account AppDrivers AppDriversCommitFailuresAccount.cfg pass NODEADLOCK)
app_drivers_tlc(app_drivers_tlc_send_after_fail AppDrivers witnesses/WAppDriversSendAfterFail.cfg invariant
                PROPERTY NothingSentUnlessStored NODEADLOCK)
app_drivers_tlc(app_drivers_tlc_steer_after_fail AppDrivers witnesses/WAppDriversSteerAfterFail.cfg invariant
                PROPERTY SteerSentAfterCommit NODEADLOCK)
app_drivers_tlc(app_drivers_tlc_wake_after_fail AppDrivers witnesses/WAppDriversWakeAfterFail.cfg invariant
                PROPERTY NothingSentUnlessStored NODEADLOCK)
app_drivers_tlc(app_drivers_tlc_tell_after_fail AppDrivers witnesses/WAppDriversTellAfterFail.cfg invariant
                PROPERTY TurnShownIsStored NODEADLOCK)

# A clean walk takes the engine's credit-reset tick and ends at a failed commit (row 3.8): 1 at a Done, 4 a crash, 8 a
# usage-limit Error, 12 an open, 16 a wake, 21 a steer. Seeds 2 and 3 reach the credits liveness hole (a driver down out
# of credits with no reset time, or on a 0% reading, no wake owed: see drivers_walk.cpp) and end in checked ticks.
# 53: at a credits reset the "go on" goes ahead of the steers a turn gave back, also behind a boot.
foreach(seed 1 2 3 4 8 12 16 21 53)
    app_drivers_tlc(app_drivers_tlc_trace_${seed} AppDriversTrace AppDriversTrace.cfg pass
                    WALK app_drivers_walk DATA AppDriversTraceData SEED ${seed} STEPS 120)
endforeach()

# Faulty C++ walks are rejected by the un-faulted INSTANCE AppDrivers strictly on real production fields.
app_drivers_tlc(app_drivers_tlc_trace_faulty_wake AppDriversTrace AppDriversTrace.cfg deadlock
                WALK app_drivers_walk DATA AppDriversTraceData SEED 1 STEPS 80 FAULTY wakewhilethrottled)
app_drivers_tlc(app_drivers_tlc_trace_faulty_peer_steer AppDriversTrace AppDriversTrace.cfg deadlock
                WALK app_drivers_walk DATA AppDriversTraceData SEED 1 STEPS 80 FAULTY peersteerwhileheld)
app_drivers_tlc(app_drivers_tlc_trace_faulty_admin AppDriversTrace AppDriversTrace.cfg invariant PROPERTY Matches NODEADLOCK
                WALK app_drivers_walk DATA AppDriversTraceData SEED 1 STEPS 80 FAULTY adminstartzero)
app_drivers_tlc(app_drivers_tlc_trace_unverified_cli AppDriversTrace AppDriversTrace.cfg pass
                WALK app_drivers_walk DATA AppDriversTraceData SEED 1 STEPS 80 FAULTY unverifiedcli)
app_drivers_tlc(app_drivers_tlc_trace_faulty_return AppDriversTrace AppDriversTrace.cfg invariant PROPERTY Matches NODEADLOCK
                WALK app_drivers_walk DATA AppDriversTraceData SEED 1 STEPS 80 FAULTY lostturnreturn)
app_drivers_tlc(app_drivers_tlc_trace_faulty_preempt AppDriversTrace AppDriversTrace.cfg invariant PROPERTY Matches NODEADLOCK
                WALK app_drivers_walk DATA AppDriversTraceData SEED 1 STEPS 80 FAULTY cancelonpreempt)
app_drivers_tlc(app_drivers_tlc_trace_faulty_kill_child AppDriversTrace AppDriversTrace.cfg invariant PROPERTY Matches NODEADLOCK
                WALK app_drivers_walk DATA AppDriversTraceData SEED 1 STEPS 80 FAULTY ignorekillsubagent)
app_drivers_tlc(app_drivers_tlc_trace_faulty_steer_fifo AppDriversTrace AppDriversTrace.cfg invariant PROPERTY Matches NODEADLOCK
                WALK app_drivers_walk DATA AppDriversTraceData SEED 1 STEPS 80 FAULTY concurrentsteer)
app_drivers_tlc(app_drivers_tlc_trace_faulty_child_wake AppDriversTrace AppDriversTrace.cfg invariant PROPERTY Matches NODEADLOCK
                WALK app_drivers_walk DATA AppDriversTraceData SEED 1 STEPS 80 FAULTY strandchildwake)

# The Grok child batch (nexus_child_batch, app/drivers/grok_batch.h), ported with v1's model (main 1.0.73, #2054).
app_drivers_tlc(app_drivers_tlc_grok_batch GrokChildBatch GrokChildBatch.cfg pass)
app_drivers_tlc(app_drivers_tlc_grok_batch_restart_wipes GrokChildBatch witnesses/WGrokBatchRestartWipes.cfg invariant PROPERTY NoSilentLoss)
app_drivers_tlc(app_drivers_tlc_grok_batch_malformed_session GrokChildBatch witnesses/WGrokBatchMalformedSession.cfg invariant PROPERTY WorkersCanRun)
app_drivers_tlc(app_drivers_tlc_grok_batch_no_sweep GrokChildBatch witnesses/WGrokBatchNoSweep.cfg invariant PROPERTY NoOrphanChild)
app_drivers_tlc(app_drivers_tlc_grok_batch_cleared_reason GrokChildBatch witnesses/WGrokBatchClearedReason.cfg invariant PROPERTY ReasonIsCause)
foreach(seed 1 2 3)
    app_drivers_tlc(app_drivers_tlc_grok_batch_trace_${seed} GrokChildBatchTrace GrokChildBatchTrace.cfg pass
                    WALK app_drivers_grok_batch_walk DATA GrokChildBatchTraceData SEED ${seed} STEPS 300)
endforeach()
# Faulty C++ walks: the un-faulted model must reject each (TraceMatches, or a step the spec cannot take).
foreach(fault no-persist clear-reason no-sweep malformed cancel-unstarted)
    app_drivers_tlc(app_drivers_tlc_grok_batch_trace_faulty_${fault} GrokChildBatchTrace GrokChildBatchTrace.cfg
                    invariant PROPERTY TraceMatches
                    WALK app_drivers_grok_batch_walk DATA GrokChildBatchTraceData SEED 1 STEPS 300 FAULTY ${fault})
endforeach()

# The goal a session shows is the one its harness holds (app/drivers/session_goal.cpp).
app_drivers_tlc(app_drivers_tlc_session_goal AppSessionGoal AppSessionGoal.cfg pass NODEADLOCK)
app_drivers_tlc(app_drivers_tlc_session_goal_late_answer AppSessionGoal witnesses/WAppSessionGoalLateAnswer.cfg
                invariant PROPERTY ShownIsHeld NODEADLOCK)
app_drivers_tlc(app_drivers_tlc_session_goal_no_ask AppSessionGoal witnesses/WAppSessionGoalNoAsk.cfg
                invariant PROPERTY ShownIsHeld NODEADLOCK)
foreach(seed 1 2 3)
    app_drivers_tlc(app_drivers_tlc_session_goal_trace_${seed} AppSessionGoalTrace AppSessionGoalTrace.cfg pass
                    WALK app_drivers_session_goal_walk DATA AppSessionGoalTraceData SEED ${seed} STEPS 300)
endforeach()
# The walk gives an overtaken answer the current count, so that the code takes it: the model refuses the trace.
app_drivers_tlc(app_drivers_tlc_session_goal_trace_faulty_late AppSessionGoalTrace AppSessionGoalTrace.cfg
                invariant PROPERTY TraceMatches
                WALK app_drivers_session_goal_walk DATA AppSessionGoalTraceData SEED 1 STEPS 300 FAULTY late)
# The admin AI's shell guards' hook calls (app/drivers/hook_calls.h HookCallLedger, HookLaunchNumbers): the model, its
# four reversed witnesses (each one of the ledger's own faults, or the counter's), and the trace walk over the real
# ledger and counter, faulty walks refused.
app_drivers_tlc(app_drivers_tlc_hook_calls HookCalls HookCalls.cfg pass)
app_drivers_tlc(app_drivers_tlc_hook_calls_any_launch HookCalls witnesses/WHookCallsAnyLaunch.cfg invariant PROPERTY OnlyToAsker)
app_drivers_tlc(app_drivers_tlc_hook_calls_keep_old HookCalls witnesses/WHookCallsKeepOld.cfg invariant PROPERTY PendingHasJudgement)
app_drivers_tlc(app_drivers_tlc_hook_calls_twice HookCalls witnesses/WHookCallsTwice.cfg invariant PROPERTY AnsweredLeavesPending)
app_drivers_tlc(app_drivers_tlc_hook_calls_reset_count HookCalls witnesses/WHookCallsResetCount.cfg invariant PROPERTY OnlyToAsker)
foreach(seed 1 2 3)
    app_drivers_tlc(app_drivers_tlc_hook_calls_trace_${seed} HookCallsTrace HookCallsTrace.cfg pass
                    WALK app_drivers_hook_calls_walk DATA HookCallsTraceData SEED ${seed} STEPS 300)
endforeach()
foreach(fault anylaunch keepold twice resetcount)
    app_drivers_tlc(app_drivers_tlc_hook_calls_trace_faulty_${fault} HookCallsTrace HookCallsTrace.cfg
                    invariant PROPERTY TraceMatches
                    WALK app_drivers_hook_calls_walk DATA HookCallsTraceData SEED 1 STEPS 300 FAULTY ${fault})
endforeach()

# Usage per account in the store (app/drivers/usage_book.h; swap row 2.11).
app_drivers_tlc(app_drivers_tlc_usage_book UsageBook UsageBook.cfg pass)
foreach(bug KeepMark:MarkGoesOnRelief NoCap:CapRespected RestartWipe:Durable DoubleCount:NoDoubleCount
            WriteTime:CommitOnlyOnChange ApiWindows:NoApiWindows IgnoreLogin:Durable SummaryAdds:LiveReplaced)
    string(REPLACE ":" ";" parts "${bug}")
    list(GET parts 0 name)
    list(GET parts 1 inv)
    string(TOLOWER "${name}" lower)
    app_drivers_tlc(app_drivers_tlc_usage_book_${lower} UsageBook witnesses/WUsageBook${name}.cfg invariant PROPERTY ${inv})
endforeach()
foreach(seed 1 2 3)
    app_drivers_tlc(app_drivers_tlc_usage_book_trace_${seed} UsageBookTrace UsageBookTrace.cfg pass
                    WALK app_drivers_usage_book_walk DATA UsageBookTraceData SEED ${seed} STEPS 200)
endforeach()
# A book kept in memory only (v1's): the model refuses its trace.
app_drivers_tlc(app_drivers_tlc_usage_book_trace_faulty_restartwipe UsageBookTrace UsageBookTrace.cfg invariant
                PROPERTY TraceMatches WALK app_drivers_usage_book_walk DATA UsageBookTraceData SEED 1 STEPS 200
                FAULTY restartwipe)

# How a session carries on by itself after a failure (recovery.cpp, start_owed_work): the model, its reversed witnesses,
# and the trace walk over the real manager, whose drivers die, fail and hang and whose server is stopped and opened
# again; each faulty walk must be refused.
app_drivers_tlc(app_drivers_tlc_owed_work AppOwedWork AppOwedWork.cfg pass NODEADLOCK)
foreach(w NeverStarts:OwedStarts StartsStopped:StoppedOpensNothing ToldTwice:ToldOnce ForgetsChildren:CutIsTold
          StartsForever:StartsBounded NoRecovery:CutIsTold AtOnce:RetrySpaced RecoversForever:RetriesBounded
          ForgetsGoOn:CutIsTold IdleDown:DownIsOwed HungStop:StopEnds Strands:WaitingIsOwed
          NeverDue:RecoversInTime LosesQueue:NothingLost)
    string(REPLACE ":" ";" parts "${w}")
    list(GET parts 0 witness)
    list(GET parts 1 property)
    app_drivers_tlc(app_drivers_tlc_owed_work_${witness} AppOwedWork witnesses/WOwedWork${witness}.cfg
                    invariant PROPERTY ${property} NODEADLOCK)
endforeach()
# The walk fails, before TLC, on a seed that misses a state it is for, and prints which count was 0: so these are the
# first eight seeds that reach them all. Seeds 1 to 14, the others too, were each accepted by the model (24 December).
foreach(seed 3 6 7 9 13 16 17 20)
    app_drivers_tlc(app_drivers_tlc_owed_work_trace_${seed} AppOwedWorkTrace AppOwedWorkTrace.cfg pass
                    WALK app_drivers_owed_work_walk DATA AppOwedWorkTraceData SEED ${seed} STEPS 1600)
endforeach()
foreach(fault neverstarts toldtwice forgetschildren startsstopped startsforever norecovery atonce recoversforever forgetsgoon
              idledown hungstop strands)
    app_drivers_tlc(app_drivers_tlc_owed_work_trace_faulty_${fault} AppOwedWorkTrace AppOwedWorkTrace.cfg
                    invariant PROPERTY TraceMatches NODEADLOCK
                    WALK app_drivers_owed_work_walk DATA AppOwedWorkTraceData SEED 3 STEPS 1600 FAULTY ${fault})
endforeach()

# Swap row 3.10: an upgrade's drain (app/drivers/upgrade_drain.h). The model, its reversed witnesses, and the trace walk
# over the real DriverSessionManager and UpgradeDrain; each faulty walk must be refused by the un-faulted model.
app_drivers_tlc(app_drivers_tlc_upgrade_drain AppUpgradeDrain AppUpgradeDrain.cfg pass NODEADLOCK)
foreach(w WaitsOnIdle:WaitsOnlyForWork NoDeadline:WithdrawnAtDeadline StopsBusy:NeverCutsWork MarksDown:QuietStop
          KeepsLive:HandoverClean StopsEarly:StopsOnlyAtQuietPoint
          KeepsDeadline:DeadlineClearedOnHandover)
    string(REPLACE ":" ";" parts "${w}")
    list(GET parts 0 witness)
    list(GET parts 1 property)
    app_drivers_tlc(app_drivers_tlc_upgrade_drain_${witness} AppUpgradeDrain witnesses/WUpgradeDrain${witness}.cfg
                    invariant PROPERTY ${property})
endforeach()
foreach(seed 1 2 3 4 5)
    app_drivers_tlc(app_drivers_tlc_upgrade_drain_trace_${seed} AppUpgradeDrainTrace AppUpgradeDrainTrace.cfg pass
                    WALK app_drivers_upgrade_drain_walk DATA AppUpgradeDrainTraceData SEED ${seed} STEPS 60)
endforeach()
foreach(fault waitsonidle nodeadline marksdown stopsearly)
    app_drivers_tlc(app_drivers_tlc_upgrade_drain_trace_faulty_${fault} AppUpgradeDrainTrace AppUpgradeDrainTrace.cfg
                    invariant PROPERTY TraceMatches NODEADLOCK
                    WALK app_drivers_upgrade_drain_walk DATA AppUpgradeDrainTraceData SEED 1 STEPS 60 FAULTY ${fault})
endforeach()
# A drain that stops working drivers hands over at its first ask, so its walk is short.
app_drivers_tlc(app_drivers_tlc_upgrade_drain_trace_faulty_stopsbusy AppUpgradeDrainTrace AppUpgradeDrainTrace.cfg
                invariant PROPERTY TraceMatches NODEADLOCK
                WALK app_drivers_upgrade_drain_walk DATA AppUpgradeDrainTraceData SEED 1 STEPS 3 FAULTY stopsbusy)
