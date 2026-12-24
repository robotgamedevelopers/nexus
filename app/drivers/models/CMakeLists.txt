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

foreach(seed 1 2 3)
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
