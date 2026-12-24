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
app_drivers_tlc(app_drivers_tlc_admin_zero AppDrivers witnesses/WAppDriversAdminStartZero.cfg invariant PROPERTY AdminStartRespectsZeroQuota)
app_drivers_tlc(app_drivers_tlc_unverified_cli AppDrivers witnesses/WAppDriversUnverifiedCli.cfg invariant PROPERTY VerifiedCliOnly)
app_drivers_tlc(app_drivers_tlc_concurrent_steer AppDrivers witnesses/WAppDriversConcurrentSteer.cfg invariant PROPERTY SteersSerializedFifo)
app_drivers_tlc(app_drivers_tlc_lose_queued AppDrivers witnesses/WAppDriversLoseQueued.cfg invariant PROPERTY NoQueuedPromptLost)
app_drivers_tlc(app_drivers_tlc_open_wipes_steers AppDrivers witnesses/WAppDriversOpenWipesSteers.cfg invariant PROPERTY SteerRecordsKept)
app_drivers_tlc(app_drivers_tlc_phantom_steer AppDrivers witnesses/WAppDriversPhantomSteer.cfg invariant PROPERTY NoPhantomSteer)
app_drivers_tlc(app_drivers_tlc_no_encoded_check AppDrivers witnesses/WAppDriversNoEncodedCheck.cfg invariant PROPERTY QueuedOnlyIfItFits)
app_drivers_tlc(app_drivers_tlc_retry_too_large AppDrivers witnesses/WAppDriversRetryTooLarge.cfg invariant PROPERTY TooLargeNeverKept)
app_drivers_tlc(app_drivers_tlc_submit_skips AppDrivers witnesses/WAppDriversSubmitSkips.cfg invariant PROPERTY OldestFirst)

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
foreach(seed 1 2 3 4 8 12 16 21)
    app_drivers_tlc(app_drivers_tlc_trace_${seed} AppDriversTrace AppDriversTrace.cfg pass
                    WALK app_drivers_walk DATA AppDriversTraceData SEED ${seed} STEPS 120)
endforeach()

# Faulty C++ walks are rejected by the un-faulted INSTANCE AppDrivers strictly on real production fields.
app_drivers_tlc(app_drivers_tlc_trace_faulty_wake AppDriversTrace AppDriversTrace.cfg deadlock
                WALK app_drivers_walk DATA AppDriversTraceData SEED 1 STEPS 80 FAULTY wakewhilethrottled)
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

# The person's empty Enter with prompts queued (app/drivers/take_queue.cpp), ported with v1's models/TakeQueue.tla.
app_drivers_tlc(app_drivers_tlc_take_queue AppTakeQueue AppTakeQueue.cfg pass NODEADLOCK)
app_drivers_tlc(app_drivers_tlc_take_queue_drop AppTakeQueue witnesses/WAppTakeQueueDrop.cfg invariant PROPERTY OnceInOrder)
app_drivers_tlc(app_drivers_tlc_take_queue_single AppTakeQueue witnesses/WAppTakeQueueSingle.cfg invariant PROPERTY JoinTakesAll)
app_drivers_tlc(app_drivers_tlc_take_queue_stop_agents AppTakeQueue witnesses/WAppTakeQueueStopAgents.cfg invariant PROPERTY KeepsAgents)
app_drivers_tlc(app_drivers_tlc_take_queue_lose AppTakeQueue witnesses/WAppTakeQueueLose.cfg invariant PROPERTY OnceInOrder)
app_drivers_tlc(app_drivers_tlc_take_queue_keep_join AppTakeQueue witnesses/WAppTakeQueueKeepJoin.cfg invariant PROPERTY JoinOnlyIfAsked)
foreach(seed 1 2 3 4)
    app_drivers_tlc(app_drivers_tlc_take_queue_trace_${seed} AppTakeQueueTrace AppTakeQueueTrace.cfg pass
                    WALK app_drivers_take_queue_walk DATA AppTakeQueueTraceData SEED ${seed} STEPS 120)
endforeach()
# Faulty walks: the empty Enter as a plain stop (to each kind of driver), and as a stop whatever runs.
foreach(seed 1 2)
    app_drivers_tlc(app_drivers_tlc_take_queue_trace_faulty_stop_${seed} AppTakeQueueTrace AppTakeQueueTrace.cfg deadlock
                    WALK app_drivers_take_queue_walk DATA AppTakeQueueTraceData SEED ${seed} STEPS 120 FAULTY stop)
endforeach()
app_drivers_tlc(app_drivers_tlc_take_queue_trace_faulty_stop_agents AppTakeQueueTrace AppTakeQueueTrace.cfg invariant
                PROPERTY TraceKeepsAgents
                WALK app_drivers_take_queue_walk DATA AppTakeQueueTraceData SEED 1 STEPS 120 FAULTY stop-agents)

# A session put on another account (app/drivers/session_account.cpp).
app_drivers_tlc(app_drivers_tlc_session_account AppSessionAccount AppSessionAccount.cfg pass)
app_drivers_tlc(app_drivers_tlc_session_account_cut AppSessionAccount witnesses/WAppSessionAccountCut.cfg invariant PROPERTY NothingCut)
app_drivers_tlc(app_drivers_tlc_session_account_relabel AppSessionAccount witnesses/WAppSessionAccountRelabel.cfg invariant PROPERTY LimitIsItsAccounts)
app_drivers_tlc(app_drivers_tlc_session_account_forget AppSessionAccount witnesses/WAppSessionAccountForget.cfg invariant PROPERTY ChoiceKept)
app_drivers_tlc(app_drivers_tlc_session_account_stuck AppSessionAccount witnesses/WAppSessionAccountStuck.cfg invariant PROPERTY TakenWhenIdle)
app_drivers_tlc(app_drivers_tlc_session_account_stuck_turn AppSessionAccount witnesses/WAppSessionAccountStuckTurn.cfg invariant PROPERTY NextTurnOnChoice)
foreach(seed 1 2 3 4)
    app_drivers_tlc(app_drivers_tlc_session_account_trace_${seed} AppSessionAccountTrace AppSessionAccountTrace.cfg pass
                    WALK app_drivers_session_account_walk DATA AppSessionAccountTraceData SEED ${seed} STEPS 120)
endforeach()
# A faulty walk: the session's record changes account under its running driver.
app_drivers_tlc(app_drivers_tlc_session_account_trace_faulty_relabel AppSessionAccountTrace AppSessionAccountTrace.cfg deadlock
                WALK app_drivers_session_account_walk DATA AppSessionAccountTraceData SEED 1 STEPS 120 FAULTY relabel)

# The models Codex offers, asked for page by page (app/drivers/model_catalog.cpp): one driver's whole list or none.
app_drivers_tlc(app_drivers_tlc_catalog_ask AppCatalogAsk AppCatalogAsk.cfg pass NODEADLOCK)
app_drivers_tlc(app_drivers_tlc_catalog_ask_any_id AppCatalogAsk witnesses/WAppCatalogAskAnyId.cfg
                invariant PROPERTY Learned NODEADLOCK)
app_drivers_tlc(app_drivers_tlc_catalog_ask_keep AppCatalogAsk witnesses/WAppCatalogAskKeep.cfg
                invariant PROPERTY Learned NODEADLOCK)
app_drivers_tlc(app_drivers_tlc_catalog_ask_round AppCatalogAsk witnesses/WAppCatalogAskRound.cfg
                invariant PROPERTY AsksEnd NODEADLOCK)
foreach(seed 1 2 3)
    app_drivers_tlc(app_drivers_tlc_catalog_ask_trace_${seed} AppCatalogAskTrace AppCatalogAskTrace.cfg pass
                    WALK app_drivers_catalog_ask_walk DATA AppCatalogAskTraceData SEED ${seed} STEPS 400)
endforeach()
# The walk gives an answer said again the open question's id, so that the code takes it: the model refuses the trace.
app_drivers_tlc(app_drivers_tlc_catalog_ask_trace_faulty_late AppCatalogAskTrace AppCatalogAskTrace.cfg
                invariant PROPERTY Matches
                WALK app_drivers_catalog_ask_walk DATA AppCatalogAskTraceData SEED 1 STEPS 400 FAULTY late)

# The person's /goal, and the stop that ends it (app/drivers/goal_command.cpp).
app_drivers_tlc(app_drivers_tlc_goal_command AppGoalCommand AppGoalCommand.cfg pass NODEADLOCK)
app_drivers_tlc(app_drivers_tlc_goal_command_forget AppGoalCommand witnesses/WAppGoalCommandForget.cfg
                invariant PROPERTY StopEndsIt NODEADLOCK)
app_drivers_tlc(app_drivers_tlc_goal_command_behind AppGoalCommand witnesses/WAppGoalCommandBehind.cfg
                invariant PROPERTY StopEndsIt NODEADLOCK)
app_drivers_tlc(app_drivers_tlc_goal_command_given AppGoalCommand witnesses/WAppGoalCommandGiven.cfg
                invariant PROPERTY StopEndsIt NODEADLOCK)
app_drivers_tlc(app_drivers_tlc_goal_command_believe AppGoalCommand witnesses/WAppGoalCommandBelieve.cfg
                invariant PROPERTY StopEndsIt NODEADLOCK)
foreach(seed 1 2 3 4)
    app_drivers_tlc(app_drivers_tlc_goal_command_trace_${seed} AppGoalCommandTrace AppGoalCommandTrace.cfg pass
                    WALK app_drivers_goal_command_walk DATA AppGoalCommandTraceData SEED ${seed} STEPS 150)
endforeach()
# A faulty walk: the person's prompt goes in a way that passes over the clear the stop left owed.
app_drivers_tlc(app_drivers_tlc_goal_command_trace_faulty AppGoalCommandTrace AppGoalCommandTrace.cfg deadlock
                WALK app_drivers_goal_command_walk DATA AppGoalCommandTraceData SEED 1 STEPS 150 FAULTY pass-over)
