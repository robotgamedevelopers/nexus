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
app_drivers_tlc(app_drivers_tlc_stop_keeps_driver AppDrivers witnesses/WAppDriversStopKeepsDriver.cfg invariant PROPERTY StopEndsDriver)
app_drivers_tlc(app_drivers_tlc_wake_signed_out AppDrivers witnesses/WAppDriversWakeSignedOut.cfg invariant PROPERTY SignedOutOpensNothing)

# Which conversation of its harness a session goes on in, and when a prompt carries a summary (v1's rules).
app_drivers_tlc(app_drivers_tlc_conversation VendorConversation VendorConversation.cfg pass NODEADLOCK)
app_drivers_tlc(app_drivers_tlc_conversation_silent VendorConversation witnesses/WVendorConversationSilent.cfg
                invariant PROPERTY NothingLost NODEADLOCK)
app_drivers_tlc(app_drivers_tlc_conversation_drops VendorConversation witnesses/WVendorConversationDrops.cfg
                invariant PROPERTY Answered NODEADLOCK)
app_drivers_tlc(app_drivers_tlc_conversation_keep VendorConversation witnesses/WVendorConversationKeep.cfg
                invariant PROPERTY NoDeadEnd NODEADLOCK)
foreach(defect Resume Unrecorded)
    string(TOLOWER ${defect} defect_name)
    app_drivers_tlc(app_drivers_tlc_conversation_${defect_name} VendorConversation
                    witnesses/WVendorConversation${defect}.cfg invariant PROPERTY NeverRefused NODEADLOCK)
endforeach()
foreach(seed 1 2 3 4 5 6 7 8)
    app_drivers_tlc(app_drivers_tlc_conversation_trace_${seed} VendorConversationTrace VendorConversationTrace.cfg pass
                    WALK app_drivers_conversation_walk DATA VendorConversationTraceData SEED ${seed} STEPS 60)
endforeach()
app_drivers_tlc(app_drivers_tlc_conversation_trace_bad VendorConversationTrace VendorConversationTrace.cfg
                invariant PROPERTY Matches
                WALK app_drivers_conversation_walk DATA VendorConversationTraceData SEED 4 STEPS 60 FAULTY forgotten)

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

# A refused login (row 2.5, app/drivers/sign_in.cpp): the model at two sessions on one account, a reversed witness
# per invariant, and the seeded walk over the real manager (three sessions, two accounts) checked against it.
app_drivers_tlc(app_drivers_tlc_sign_in MCAppDriversSignIn MCAppDriversSignIn.cfg pass NODEADLOCK)
foreach(w PersonPastHold:HeldOpensNothing OutputLifts:HeldMeansSignedOut MailWhileOut:NoAutoOpenWhileSignedOut
          GoOnWithWaiting:GoOnOnlyWhenNothingWaits GoOnEarly:GoOnAfterBackoff SignInDrops:NoQueuedPromptLost
          TwoAtSignIn:NoQueuedPromptLost ProofLeavesHeld:HeldMeansSignedOut)
    string(REPLACE ":" ";" parts "${w}")
    list(GET parts 0 witness)
    list(GET parts 1 invariant)
    string(TOLOWER "${witness}" lower)
    app_drivers_tlc(app_drivers_tlc_sign_in_${lower} MCAppDriversSignIn witnesses/WAppDriversSignIn${witness}.cfg
                    invariant PROPERTY ${invariant} NODEADLOCK)
endforeach()
foreach(seed 1 2 3)
    app_drivers_tlc(app_drivers_tlc_sign_in_trace_${seed} AppDriversSignInTrace AppDriversSignInTrace.cfg pass
                    WALK app_drivers_sign_in_walk DATA AppDriversSignInTraceData SEED ${seed} STEPS 200)
endforeach()
# A walk whose Done also signs the account in (output lifting the hold) must be refused by the un-faulted model.
app_drivers_tlc(app_drivers_tlc_sign_in_trace_faulty_output AppDriversSignInTrace AppDriversSignInTrace.cfg invariant
                PROPERTY Matches NODEADLOCK
                WALK app_drivers_sign_in_walk DATA AppDriversSignInTraceData SEED 1 STEPS 200 FAULTY outputlifts)

# A login refused in words that may be the network's (sign_in.cpp ask_login_reach), and its trace walk.
app_drivers_tlc(app_drivers_tlc_login_reach AppDriversLoginReach AppDriversLoginReach.cfg pass NODEADLOCK)
app_drivers_tlc(app_drivers_tlc_login_reach_believe AppDriversLoginReach witnesses/WAppDriversLoginReachBelieve.cfg
                invariant PROPERTY BelievedOnlyWhenReached NODEADLOCK)
app_drivers_tlc(app_drivers_tlc_login_reach_mail AppDriversLoginReach witnesses/WAppDriversLoginReachMailWhileCut.cfg
                invariant PROPERTY NothingOpensWhileCut NODEADLOCK)
app_drivers_tlc(app_drivers_tlc_login_reach_no_retry AppDriversLoginReach witnesses/WAppDriversLoginReachNoRetry.cfg
                temporal NODEADLOCK)
foreach(seed 1 2 3)
    app_drivers_tlc(app_drivers_tlc_login_reach_trace_${seed} AppDriversLoginReachTrace AppDriversLoginReachTrace.cfg pass
                    WALK app_drivers_login_reach_walk DATA AppDriversLoginReachTraceData SEED ${seed} STEPS 300)
endforeach()
app_drivers_tlc(app_drivers_tlc_login_reach_trace_faulty AppDriversLoginReachTrace AppDriversLoginReachTrace.cfg invariant
                PROPERTY Matches
                WALK app_drivers_login_reach_walk DATA AppDriversLoginReachTraceData SEED 1 STEPS 300 FAULTY believe)

# A Codex session's start (row 2.5 part 3; sessions.cpp advance_codex_boot, sign_in.cpp codex_account_answered): the
# model at four prompts, a reversed witness per invariant, and the seeded walk over the real manager checked against
# it, with a faulty walk (the hold lifted by something other than the login) the model must refuse.
app_drivers_tlc(app_drivers_tlc_codex_boot CodexBoot CodexBoot.cfg pass NODEADLOCK)
foreach(w SkipAccount:ThreadOnlyAfterAccount OpenWhileBooting:PromptOnlyWhenReady KeepBooting:HeldHasNoDriver
          DropQueue:NoPromptLost RequeueBack:OldestFirst)
    string(REPLACE ":" ";" parts "${w}")
    list(GET parts 0 witness)
    list(GET parts 1 invariant)
    string(TOLOWER "${witness}" lower)
    app_drivers_tlc(app_drivers_tlc_codex_boot_${lower} CodexBoot witnesses/WCodexBoot${witness}.cfg
                    invariant PROPERTY ${invariant} NODEADLOCK)
endforeach()
foreach(seed 1 2 3)
    app_drivers_tlc(app_drivers_tlc_codex_boot_trace_${seed} CodexBootTrace CodexBootTrace.cfg pass
                    WALK app_drivers_codex_boot_walk DATA CodexBootTraceData SEED ${seed} STEPS 400)
endforeach()
app_drivers_tlc(app_drivers_tlc_codex_boot_trace_faulty_signin CodexBootTrace CodexBootTrace.cfg invariant
                PROPERTY Matches NODEADLOCK
                WALK app_drivers_codex_boot_walk DATA CodexBootTraceData SEED 1 STEPS 200 FAULTY signinlifts)
app_drivers_tlc(app_drivers_tlc_codex_boot_trace_recovery CodexBootTrace CodexBootTrace.cfg pass
                WALK app_drivers_codex_boot_walk DATA CodexBootTraceData SEED 0 STEPS 1)
app_drivers_tlc(app_drivers_tlc_codex_boot_trace_faulty_recoveryorder CodexBootTrace CodexBootTrace.cfg invariant
                PROPERTY Matches NODEADLOCK
                WALK app_drivers_codex_boot_walk DATA CodexBootTraceData SEED 0 STEPS 1 FAULTY recoveryorder)
app_drivers_tlc(app_drivers_tlc_codex_boot_trace_faulty_forgetcut CodexBootTrace CodexBootTrace.cfg invariant
                PROPERTY Matches NODEADLOCK
                WALK app_drivers_codex_boot_walk DATA CodexBootTraceData SEED 0 STEPS 1 FAULTY forgetcut)

# The Grok child batch (nexus_child_batch, app/drivers/grok_batch.h), ported with v1's model (v1.0.80).
app_drivers_tlc(app_drivers_tlc_grok_batch GrokChildBatch GrokChildBatch.cfg pass)
app_drivers_tlc(app_drivers_tlc_grok_batch_restart_wipes GrokChildBatch witnesses/WGrokBatchRestartWipes.cfg invariant PROPERTY NoSilentLoss)
app_drivers_tlc(app_drivers_tlc_grok_batch_malformed_session GrokChildBatch witnesses/WGrokBatchMalformedSession.cfg invariant PROPERTY WorkersCanRun)
app_drivers_tlc(app_drivers_tlc_grok_batch_no_sweep GrokChildBatch witnesses/WGrokBatchNoSweep.cfg invariant PROPERTY NoOrphanChild)
app_drivers_tlc(app_drivers_tlc_grok_batch_cleared_reason GrokChildBatch witnesses/WGrokBatchClearedReason.cfg invariant PROPERTY ReasonIsCause)
app_drivers_tlc(app_drivers_tlc_grok_batch_finish_any_stop GrokChildBatch witnesses/WGrokBatchFinishAnyStop.cfg invariant PROPERTY FinishedOnlyOnEndTurn)
foreach(seed 1 2 3)
    app_drivers_tlc(app_drivers_tlc_grok_batch_trace_${seed} GrokChildBatchTrace GrokChildBatchTrace.cfg pass
                    WALK app_drivers_grok_batch_walk DATA GrokChildBatchTraceData SEED ${seed} STEPS 300)
endforeach()
# Faulty C++ walks: the un-faulted model must reject each (TraceMatches, or a step the spec cannot take).
foreach(fault no-persist clear-reason no-sweep malformed cancel-unstarted finish-any-stop)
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

# Muse approvals left unasked (app/drivers/agent_requests.h MuseApprovals; v1.0.80 #2092; swap row 2.4 part 2).
app_drivers_tlc(app_drivers_tlc_muse_approvals MuseApprovals MuseApprovals.cfg pass)
app_drivers_tlc(app_drivers_tlc_muse_approvals_cap MuseApprovals MuseApprovalsCap.cfg pass)
app_drivers_tlc(app_drivers_tlc_muse_approvals_no_sweep MuseApprovals witnesses/WMuseApprovalsNoSweep.cfg invariant PROPERTY BoundedWait)
app_drivers_tlc(app_drivers_tlc_muse_approvals_no_forget MuseApprovals witnesses/WMuseApprovalsNoForget.cfg invariant PROPERTY BoundedWait)
app_drivers_tlc(app_drivers_tlc_muse_approvals_no_dedupe MuseApprovals witnesses/WMuseApprovalsNoDedupe.cfg invariant PROPERTY NoRepeat)
app_drivers_tlc(app_drivers_tlc_muse_approvals_evict_late MuseApprovals witnesses/WMuseApprovalsEvictLate.cfg invariant PROPERTY CapRespected)
foreach(seed 1 2 3)
    app_drivers_tlc(app_drivers_tlc_muse_approvals_trace_${seed} MuseApprovalsTrace MuseApprovalsTrace.cfg pass
                    WALK app_drivers_muse_approvals_walk DATA MuseApprovalsTraceData SEED ${seed} STEPS 300)
endforeach()
# Faulty C++ walks: the model as shipped must reject each.
foreach(fault no-dedupe no-forget evict-late no-sweep)
    app_drivers_tlc(app_drivers_tlc_muse_approvals_trace_faulty_${fault} MuseApprovalsTrace MuseApprovalsTrace.cfg
                    invariant PROPERTY TraceMatches
                    WALK app_drivers_muse_approvals_walk DATA MuseApprovalsTraceData SEED 1 STEPS 300 FAULTY ${fault})
endforeach()

# Muse's spawn calls (app/drivers/muse_spawns.h), ported with v1's models (main e83970d9a, #2149): a failed spawn's
# child is no running child, a failed call stalls only its own, and the stuck line is said once a host on a failure seen.
app_drivers_tlc(app_drivers_tlc_muse_spawns MuseSpawns MuseSpawns.cfg pass)
app_drivers_tlc(app_drivers_tlc_muse_spawns_pair MuseSpawns MuseSpawnsPair.cfg pass)
# 29,674,680 states, 8 min 36 s on eight workers (hulk, 2026-12-22): the nightly's.
set_property(TEST app_drivers_tlc_muse_spawns_pair APPEND PROPERTY LABELS nightly)
app_drivers_tlc(app_drivers_tlc_muse_spawns_untied MuseSpawns witnesses/WMuseSpawnsUntied.cfg invariant PROPERTY OwnChildOnly)
app_drivers_tlc(app_drivers_tlc_muse_spawns_forgot MuseSpawns witnesses/WMuseSpawnsForgot.cfg invariant PROPERTY OwnChildOnly)
app_drivers_tlc(app_drivers_tlc_muse_spawns_noopen MuseSpawns witnesses/WMuseSpawnsNoOpen.cfg invariant PROPERTY OwnChildOnly)
app_drivers_tlc(app_drivers_tlc_muse_spawns_crossed MuseSpawns witnesses/WMuseSpawnsCrossed.cfg invariant PROPERTY OwnChildOnly)
app_drivers_tlc(app_drivers_tlc_muse_spawns_twice MuseSpawns witnesses/WMuseSpawnsTwice.cfg invariant PROPERTY SaidOnce)
app_drivers_tlc(app_drivers_tlc_muse_spawns_unseen MuseSpawns witnesses/WMuseSpawnsUnseen.cfg invariant PROPERTY SaidOnSight)
app_drivers_tlc(app_drivers_tlc_muse_spawns_untaken MuseSpawns witnesses/WMuseSpawnsUntaken.cfg invariant PROPERTY StuckKnown)
foreach(seed 1 2 3)
    app_drivers_tlc(app_drivers_tlc_muse_spawns_trace_${seed} MuseSpawnsTrace MuseSpawnsTrace.cfg pass
                    WALK app_drivers_muse_spawns_walk DATA MuseSpawnsTraceData SEED ${seed} STEPS 600)
endforeach()
# Faulty C++ walks: the un-faulted model must reject each (TraceMatches).
foreach(fault untied forgot crossed twice unseen untaken)
    app_drivers_tlc(app_drivers_tlc_muse_spawns_trace_faulty_${fault} MuseSpawnsTrace MuseSpawnsTrace.cfg
                    invariant PROPERTY TraceMatches
                    WALK app_drivers_muse_spawns_walk DATA MuseSpawnsTraceData SEED 1 STEPS 600 FAULTY ${fault})
endforeach()

# Keeping each vendor CLI up to date (app/drivers/vendor_update.h), v1.0.80's HarnessUpdate.tla extended with the first
# look, an install that leaves no version, and a stop in the middle of a step.
foreach(cfg VendorUpdate VendorUpdateCeiling VendorUpdateLatest VendorUpdatePinned VendorUpdateInPlace)
    string(TOLOWER ${cfg} lower)
    app_drivers_tlc(app_drivers_tlc_${lower} VendorUpdate ${cfg}.cfg pass)
endforeach()
# Reversed witnesses: each planted fault must be refused by the invariant it breaks.
foreach(pair Busy:NeverCut Keep:NoBreakerKept NoBack:AlwaysAVersion Retry:BrokenOnce RetryLatest:BrokenOnce
             Rate:NotEarly NoPin:TurnsOnGood CrashPin:TurnsOnGood Ceiling:UnderCeiling
             InPlaceBusy:TurnsKeepTheirFile NoRestore:TurnsKeepTheirFile)
    string(REPLACE ":" ";" parts ${pair})
    list(GET parts 0 fault)
    list(GET parts 1 invariant)
    string(TOLOWER ${fault} lower)
    app_drivers_tlc(app_drivers_tlc_vendor_update_witness_${lower} VendorUpdate witnesses/WVendorUpdate${fault}.cfg
                    invariant PROPERTY ${invariant})
endforeach()
# Seeds 37 and 52: Claude's two links on macOS (seed 1 mod 3, the walk's bundle shape) with a stop mid-step (2 mod 5).
# Seeds 2 and 26: an updater that installs beside on a program outside its own directory (2 mod 3, 2 or 3 mod 4): its
# own file (2), behind another installer's link (26).
foreach(seed 1 2 3 4 5 6 7 8 26 37 52)
    app_drivers_tlc(app_drivers_tlc_vendor_update_trace_${seed} VendorUpdateTrace VendorUpdateTrace.cfg pass
                    WALK app_drivers_vendor_update_walk DATA VendorUpdateTraceData SEED ${seed} STEPS 200)
endforeach()
# Faulty C++ walks: the un-faulted model must reject each (a step it cannot take to the code's state).
foreach(fault busy keep nopin rate crashpin anylink)
    app_drivers_tlc(app_drivers_tlc_vendor_update_trace_faulty_${fault} VendorUpdateTrace VendorUpdateTrace.cfg deadlock
                    WALK app_drivers_vendor_update_walk DATA VendorUpdateTraceData SEED 1 STEPS 200 FAULTY ${fault})
endforeach()
# noback leaves the program answering nothing, after which few steps can happen: a shorter walk.
app_drivers_tlc(app_drivers_tlc_vendor_update_trace_faulty_noback VendorUpdateTrace VendorUpdateTrace.cfg deadlock
                WALK app_drivers_vendor_update_walk DATA VendorUpdateTraceData SEED 1 STEPS 40 FAULTY noback)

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
          NeverDue:RecoversInTime LosesQueue:NothingLost ResumesCancelled:CancelledStaysCancelled
          KeepsDriver:StopEndsDriver
          RefusalCounts:RefusedCountsNothing FailureWaits:FailedIsTried)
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

# The turns Grok begins itself (app/drivers/grok_own_turn.cpp): adopted as the wake's, none of their words lost.
app_drivers_tlc(app_drivers_tlc_grok_own_turn GrokOwnTurn GrokOwnTurn.cfg pass NODEADLOCK)
foreach(w Unread:NothingLost Folds:PromptNotFolded NeverEnds:WakeCloses StoppedResult:StoppedResult
          KeepsDriver:StopEndsDriver)
    string(REPLACE ":" ";" parts "${w}")
    list(GET parts 0 witness)
    list(GET parts 1 property)
    string(TOLOWER ${witness} lower)
    app_drivers_tlc(app_drivers_tlc_grok_own_turn_${lower} GrokOwnTurn witnesses/WGrokOwnTurn${witness}.cfg invariant
                    PROPERTY ${property} NODEADLOCK)
endforeach()
foreach(seed 1 2 3 4 5 6)
    app_drivers_tlc(app_drivers_tlc_grok_own_turn_trace_${seed} GrokOwnTurnTrace GrokOwnTurnTrace.cfg pass
                    WALK app_drivers_grok_own_turn_walk DATA GrokOwnTurnTraceData SEED ${seed} STEPS 160)
endforeach()
# Remove one observed cancellation, leaving the harness inputs and all other observations intact.
app_drivers_tlc(app_drivers_tlc_grok_own_turn_trace_faulty_lostcancel GrokOwnTurnTrace GrokOwnTurnTrace.cfg invariant
                PROPERTY TraceMatches WALK app_drivers_grok_own_turn_walk DATA GrokOwnTurnTraceData
                SEED 1 STEPS 160 FAULTY lostcancel)
app_drivers_tlc(app_drivers_tlc_harness_own_turn_trace_faulty_lostcancel HarnessOwnTurnTrace HarnessOwnTurnTrace.cfg
                invariant PROPERTY TraceMatches WALK app_drivers_harness_own_turn_walk DATA HarnessOwnTurnTraceData
                SEED 1 STEPS 200 FAULTY lostcancel)
# Faulty walks: the code does not get the line it must read, and the model refuses what it then does.
foreach(fault unread neverends)
    app_drivers_tlc(app_drivers_tlc_grok_own_turn_trace_faulty_${fault} GrokOwnTurnTrace GrokOwnTurnTrace.cfg invariant
                    PROPERTY TraceMatches
                    WALK app_drivers_grok_own_turn_walk DATA GrokOwnTurnTraceData SEED 1 STEPS 160 FAULTY ${fault})
endforeach()

# Muse's connection to its nexus tools (app/drivers/tool_link.h): forfeited, asked back, or a new host.
app_drivers_tlc(app_drivers_tlc_muse_tool_link MuseToolLink MuseToolLink.cfg pass NODEADLOCK)
app_drivers_tlc(app_drivers_tlc_muse_tool_link_deaf MuseToolLink witnesses/WMuseToolLinkDeaf.cfg invariant
                PROPERTY Known NODEADLOCK)
app_drivers_tlc(app_drivers_tlc_muse_tool_link_untold MuseToolLink witnesses/WMuseToolLinkUntold.cfg invariant
                PROPERTY Told NODEADLOCK)
foreach(seed 1 2 3 4)
    app_drivers_tlc(app_drivers_tlc_muse_tool_link_trace_${seed} MuseToolLinkTrace MuseToolLinkTrace.cfg pass
                    WALK app_drivers_tool_link_walk DATA MuseToolLinkTraceData SEED ${seed} STEPS 300)
endforeach()
app_drivers_tlc(app_drivers_tlc_muse_tool_link_trace_faulty_deaf MuseToolLinkTrace MuseToolLinkTrace.cfg invariant
                PROPERTY TraceMatches
                WALK app_drivers_tool_link_walk DATA MuseToolLinkTraceData SEED 1 STEPS 300 FAULTY deaf)

# A Muse host's start and the model a prompt runs on (app/drivers/muse_host.cpp): one request after another, the prompt last.
app_drivers_tlc(app_drivers_tlc_muse_host MuseHost MuseHost.cfg pass NODEADLOCK)
app_drivers_tlc(app_drivers_tlc_muse_host_dedup MuseHost MuseHostDedup.cfg pass NODEADLOCK)
app_drivers_tlc(app_drivers_tlc_muse_host_duplicatewake MuseHost witnesses/WMuseHostDuplicateWake.cfg invariant
                PROPERTY DedupQueueKept NODEADLOCK)
app_drivers_tlc(app_drivers_tlc_muse_host_stuck_close MuseHost witnesses/WMuseHostStuckClose.cfg temporal
                PROPERTY ClosingProgress NODEADLOCK)
foreach(w Early:PromptInPlace NoModel:PromptInPlace Stray:WaitingTurnKept DropDeferred:WaitingTurnKept
          KeepsHost:StopEndsHost)
    string(REPLACE ":" ";" parts "${w}")
    list(GET parts 0 witness)
    list(GET parts 1 property)
    string(TOLOWER ${witness} lower)
    app_drivers_tlc(app_drivers_tlc_muse_host_${lower} MuseHost witnesses/WMuseHost${witness}.cfg invariant
                    PROPERTY ${property} NODEADLOCK)
endforeach()
foreach(seed 1 2 3 4 5 6)
    app_drivers_tlc(app_drivers_tlc_muse_host_trace_${seed} MuseHostTrace MuseHostTrace.cfg pass
                    WALK app_drivers_muse_host_walk DATA MuseHostTraceData SEED ${seed} STEPS 200)
endforeach()
# The live silent host holds its pending recovery until the exact quiet-close deadline.
app_drivers_tlc(app_drivers_tlc_muse_host_trace_close_deadline MuseHostTrace MuseHostTrace.cfg pass
                WALK app_drivers_muse_host_walk DATA MuseHostTraceData SEED 0 STEPS 1)
app_drivers_tlc(app_drivers_tlc_muse_host_trace_faulty_earlyclose MuseHostTrace MuseHostTrace.cfg invariant
                PROPERTY TraceMatches
                WALK app_drivers_muse_host_walk DATA MuseHostTraceData SEED 0 STEPS 1 FAULTY earlyclose)
# Seed 1 crosses an exit during model selection with prompts queued. The old trace model missed the host that starts.
app_drivers_tlc(app_drivers_tlc_muse_host_trace_no_exit_polls MuseHostTrace
                witnesses/WMuseHostNoExitPolls.cfg invariant PROPERTY TraceMatches
                WALK app_drivers_muse_host_walk DATA MuseHostTraceData SEED 1 STEPS 200)
app_drivers_tlc(app_drivers_tlc_muse_host_trace_no_exit_go_on MuseHostTrace
                witnesses/WMuseHostNoExitGoOn.cfg invariant PROPERTY TraceMatches
                WALK app_drivers_muse_host_walk DATA MuseHostTraceData SEED 2 STEPS 200)
app_drivers_tlc(app_drivers_tlc_muse_host_trace_forget_cut MuseHostTrace
                witnesses/WMuseHostForgetCut.cfg invariant PROPERTY TraceMatches
                WALK app_drivers_muse_host_walk DATA MuseHostTraceData SEED 1 STEPS 200)
# Faulty walks: the notice initialized never reaches the stand-in; session/setModel names the other model.
foreach(fault unasked oldmodel)
    app_drivers_tlc(app_drivers_tlc_muse_host_trace_faulty_${fault} MuseHostTrace MuseHostTrace.cfg invariant
                    PROPERTY TraceMatches
                    WALK app_drivers_muse_host_walk DATA MuseHostTraceData SEED 1 STEPS 200 FAULTY ${fault})
endforeach()

# Another AI's messages steered into a turn of Codex, Grok or Muse that may be over (app/drivers/harness_own_turn.cpp):
# the turn's end waits for their answers, and none is lost, given twice, or ends another turn. Seeds: 0 mod 3 Grok, 1 Codex,
# 2 Muse.
app_drivers_tlc(app_drivers_tlc_harness_steers HarnessSteers HarnessSteers.cfg pass NODEADLOCK)
app_drivers_tlc(app_drivers_tlc_harness_steers_endsatonce HarnessSteers witnesses/WHarnessSteersEndsAtOnce.cfg invariant
                PROPERTY NothingLost NODEADLOCK)
app_drivers_tlc(app_drivers_tlc_harness_steers_refusalfails HarnessSteers witnesses/WHarnessSteersRefusalFails.cfg invariant
                PROPERTY NoTurnHurt NODEADLOCK)
foreach(seed 1 2 3 4 5 6)
    app_drivers_tlc(app_drivers_tlc_harness_steers_trace_${seed} HarnessSteersTrace HarnessSteersTrace.cfg pass
                    WALK app_drivers_harness_steers_walk DATA HarnessSteersTraceData SEED ${seed} STEPS 200)
endforeach()
# A refusal never reaches the code: the turn stays open where the model's has closed.
app_drivers_tlc(app_drivers_tlc_harness_steers_trace_faulty_lost HarnessSteersTrace HarnessSteersTrace.cfg invariant
                PROPERTY TraceMatches
                WALK app_drivers_harness_steers_walk DATA HarnessSteersTraceData SEED 1 STEPS 200 FAULTY lost)
# A dispatched RPC steer is counted delivered before the harness acks it: held misses what is in flight.
app_drivers_tlc(app_drivers_tlc_harness_steers_trace_faulty_earlyack HarnessSteersTrace HarnessSteersTrace.cfg invariant
                PROPERTY TraceMatches
                WALK app_drivers_harness_steers_walk DATA HarnessSteersTraceData SEED 1 STEPS 200 FAULTY earlyack)

# The turns Codex and Muse begin themselves, and the results of Codex's agents (app/drivers/harness_own_turn.cpp). Seeds: odd
# Codex, even Muse.
foreach(harness Codex Muse)
    string(TOLOWER ${harness} lower)
    app_drivers_tlc(app_drivers_tlc_harness_own_turn_${lower} HarnessOwnTurn HarnessOwnTurn${harness}.cfg pass NODEADLOCK)
endforeach()
foreach(w Unread:NothingLost NoWake:ResultsWake Twice:ResultsKept FirstEnd:PromptHasItsTurn StoppedResult:StoppedResult
          KeepsDriver:StopEndsDriver)
    string(REPLACE ":" ";" parts "${w}")
    list(GET parts 0 witness)
    list(GET parts 1 property)
    string(TOLOWER ${witness} lower)
    app_drivers_tlc(app_drivers_tlc_harness_own_turn_${lower} HarnessOwnTurn witnesses/WHarnessOwnTurn${witness}.cfg
                    invariant PROPERTY ${property} NODEADLOCK)
endforeach()
foreach(seed 1 2 3 4 5 6 7 8)
    app_drivers_tlc(app_drivers_tlc_harness_own_turn_trace_${seed} HarnessOwnTurnTrace HarnessOwnTurnTrace.cfg pass
                    WALK app_drivers_harness_own_turn_walk DATA HarnessOwnTurnTraceData SEED ${seed} STEPS 200)
endforeach()
foreach(fault unread noend)
    app_drivers_tlc(app_drivers_tlc_harness_own_turn_trace_faulty_${fault} HarnessOwnTurnTrace HarnessOwnTurnTrace.cfg
                    invariant PROPERTY TraceMatches
                    WALK app_drivers_harness_own_turn_walk DATA HarnessOwnTurnTraceData SEED 1 STEPS 200 FAULTY ${fault})
endforeach()

# Both sides of parent completion and stop, then mixed stopped/live batches.
foreach(seed RANGE 1 5)
    app_drivers_tlc(app_drivers_tlc_harness_own_turn_muse_result_${seed} MuseResultTrace MuseResultTrace.cfg pass
                    WALK app_drivers_muse_result_walk DATA MuseResultTraceData SEED ${seed} STEPS 1)
endforeach()
foreach(pair lostready:1 wrongfirst:3)
    string(REPLACE ":" ";" parts "${pair}")
    list(GET parts 0 fault)
    list(GET parts 1 seed)
    app_drivers_tlc(app_drivers_tlc_harness_own_turn_muse_result_faulty_${fault} MuseResultTrace MuseResultTrace.cfg
                    invariant PROPERTY TraceMatches WALK app_drivers_muse_result_walk DATA MuseResultTraceData
                    SEED ${seed} STEPS 1 FAULTY ${fault})
endforeach()

# The person's empty Enter with prompts queued (app/drivers/take_queue.cpp), ported with v1's models/TakeQueue.tla.
app_drivers_tlc(app_drivers_tlc_take_queue AppTakeQueue AppTakeQueue.cfg pass NODEADLOCK)
# How a driver is ended, by a server that stops too (app/drivers/driver_ending.h).
app_drivers_tlc(app_drivers_tlc_driver_ending AppDriverEnding AppDriverEnding.cfg pass NODEADLOCK)
app_drivers_tlc(app_drivers_tlc_driver_ending_no_time AppDriverEnding witnesses/WAppDriverEndingNoTime.cfg invariant
                PROPERTY HasItsTime NODEADLOCK)
app_drivers_tlc(app_drivers_tlc_driver_ending_forgets AppDriverEnding witnesses/WAppDriverEndingForgets.cfg invariant
                PROPERTY NeverLeftBehind NODEADLOCK)
foreach(seed 1 2 3)
    app_drivers_tlc(app_drivers_tlc_driver_ending_trace_${seed} AppDriverEndingTrace AppDriverEndingTrace.cfg pass
                    WALK app_drivers_driver_ending_walk DATA AppDriverEndingTraceData SEED ${seed} STEPS 300)
endforeach()
app_drivers_tlc(app_drivers_tlc_driver_ending_trace_hasty AppDriverEndingTrace AppDriverEndingTrace.cfg deadlock
                WALK app_drivers_driver_ending_walk DATA AppDriverEndingTraceData SEED 1 STEPS 300 FAULTY hasty)
app_drivers_tlc(app_drivers_tlc_take_queue_drop AppTakeQueue witnesses/WAppTakeQueueDrop.cfg invariant PROPERTY OnceInOrder)
app_drivers_tlc(app_drivers_tlc_take_queue_single AppTakeQueue witnesses/WAppTakeQueueSingle.cfg invariant PROPERTY JoinTakesAll)
app_drivers_tlc(app_drivers_tlc_take_queue_stop_agents AppTakeQueue witnesses/WAppTakeQueueStopAgents.cfg invariant PROPERTY KeepsAgents)
app_drivers_tlc(app_drivers_tlc_take_queue_lose AppTakeQueue witnesses/WAppTakeQueueLose.cfg invariant PROPERTY OnceInOrder)
app_drivers_tlc(app_drivers_tlc_take_queue_lose_opener AppTakeQueue witnesses/WAppTakeQueueLoseOpener.cfg
                invariant PROPERTY OnceInOrder)
app_drivers_tlc(app_drivers_tlc_take_queue_unsent AppTakeQueue witnesses/WAppTakeQueueUnsent.cfg invariant PROPERTY OnceInOrder)
app_drivers_tlc(app_drivers_tlc_take_queue_keeps_driver AppTakeQueue witnesses/WAppTakeQueueKeepsDriver.cfg invariant PROPERTY StopEndsDriver)
app_drivers_tlc(app_drivers_tlc_take_queue_leave_call AppTakeQueue witnesses/WAppTakeQueueLeaveCall.cfg invariant PROPERTY EndsCall)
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
# And one that leaves the AI in its tool call.
app_drivers_tlc(app_drivers_tlc_take_queue_trace_faulty_leave_call AppTakeQueueTrace AppTakeQueueTrace.cfg deadlock
                WALK app_drivers_take_queue_walk DATA AppTakeQueueTraceData SEED 1 STEPS 120 FAULTY leave-call)

# A session put on another account (app/drivers/session_account.cpp).
app_drivers_tlc(app_drivers_tlc_session_account AppSessionAccount AppSessionAccount.cfg pass)
app_drivers_tlc(app_drivers_tlc_session_account_cut AppSessionAccount witnesses/WAppSessionAccountCut.cfg invariant PROPERTY NothingCut)
app_drivers_tlc(app_drivers_tlc_session_account_compact AppSessionAccount witnesses/WAppSessionAccountCompact.cfg invariant PROPERTY NothingCut)
app_drivers_tlc(app_drivers_tlc_session_account_relabel AppSessionAccount witnesses/WAppSessionAccountRelabel.cfg invariant PROPERTY LimitIsItsAccounts)
app_drivers_tlc(app_drivers_tlc_session_account_forget AppSessionAccount witnesses/WAppSessionAccountForget.cfg invariant PROPERTY ChoiceKept)
app_drivers_tlc(app_drivers_tlc_session_account_stuck AppSessionAccount witnesses/WAppSessionAccountStuck.cfg invariant PROPERTY TakenWhenIdle)
app_drivers_tlc(app_drivers_tlc_session_account_stuck_turn AppSessionAccount witnesses/WAppSessionAccountStuckTurn.cfg invariant PROPERTY NextTurnOnChoice)
app_drivers_tlc(app_drivers_tlc_session_account_kids AppSessionAccount witnesses/WAppSessionAccountKids.cfg invariant PROPERTY NextTurnOnChoice)
# What waits for the driver that left the account: never two on one login, and never for ever.
app_drivers_tlc(app_drivers_tlc_session_account_live AppSessionAccount AppSessionAccountLive.cfg pass)
app_drivers_tlc(app_drivers_tlc_session_account_together AppSessionAccount witnesses/WAppSessionAccountTogether.cfg invariant PROPERTY NeverTwoOnOneLogin)
app_drivers_tlc(app_drivers_tlc_session_account_asleep AppSessionAccount witnesses/WAppSessionAccountAsleep.cfg temporal PROPERTY NeverWaitsForEver)
foreach(seed 1 2 3 4)
    app_drivers_tlc(app_drivers_tlc_session_account_trace_${seed} AppSessionAccountTrace AppSessionAccountTrace.cfg pass
                    WALK app_drivers_session_account_walk DATA AppSessionAccountTraceData SEED ${seed} STEPS 120)
endforeach()
# A faulty walk: the session's record changes account under its running driver.
app_drivers_tlc(app_drivers_tlc_session_account_trace_faulty_relabel AppSessionAccountTrace AppSessionAccountTrace.cfg deadlock
                WALK app_drivers_session_account_walk DATA AppSessionAccountTraceData SEED 1 STEPS 120 FAULTY relabel)

# A request that a usage limit refuses (app/drivers/limit_moves.cpp).
app_drivers_tlc(app_drivers_tlc_limit_moves AppLimitMoves AppLimitMoves.cfg pass)
app_drivers_tlc(app_drivers_tlc_limit_moves_split AppLimitMoves witnesses/WAppLimitMovesSplit.cfg invariant PROPERTY NotLost)
app_drivers_tlc(app_drivers_tlc_limit_moves_keep AppLimitMoves witnesses/WAppLimitMovesKeep.cfg invariant PROPERTY NotDoubled)
app_drivers_tlc(app_drivers_tlc_limit_moves_early AppLimitMoves witnesses/WAppLimitMovesEarly.cfg invariant PROPERTY WaitsIdle)
app_drivers_tlc(app_drivers_tlc_limit_moves_forget AppLimitMoves witnesses/WAppLimitMovesForget.cfg invariant PROPERTY NoEndlessLoop)
app_drivers_tlc(app_drivers_tlc_limit_moves_again AppLimitMoves witnesses/WAppLimitMovesAgain.cfg invariant PROPERTY OncePerChange)
app_drivers_tlc(app_drivers_tlc_limit_moves_repin AppLimitMoves witnesses/WAppLimitMovesRepin.cfg invariant PROPERTY PinnedStays)
app_drivers_tlc(app_drivers_tlc_limit_moves_stop_keeps AppLimitMoves witnesses/WAppLimitMovesStopKeeps.cfg invariant PROPERTY StopEndsIt)
foreach(seed 1 2 5 6 7 9)   # these meet every step
    app_drivers_tlc(app_drivers_tlc_limit_moves_trace_${seed} AppLimitMovesTrace AppLimitMovesTrace.cfg pass
                    WALK app_drivers_limit_moves_walk DATA AppLimitMovesTraceData SEED ${seed} STEPS 400)
endforeach()
# A faulty walk: a restart that forgets which accounts refused.
app_drivers_tlc(app_drivers_tlc_limit_moves_trace_faulty_forget AppLimitMovesTrace AppLimitMovesTrace.cfg deadlock
                WALK app_drivers_limit_moves_walk DATA AppLimitMovesTraceData SEED 1 STEPS 400 FAULTY forget)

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
app_drivers_tlc(app_drivers_tlc_goal_command_unasked AppGoalCommand witnesses/WAppGoalCommandUnasked.cfg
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
# How a session's transcript is kept (app/drivers/session_record.h): a server cut between any two writes finds the last
# transcript committed. Five reversed witnesses; the walk over the real records and store, cut at every write; and a walk
# whose list forgot a change.
app_drivers_tlc(app_drivers_tlc_session_record AppSessionRecord AppSessionRecord.cfg pass NODEADLOCK)
app_drivers_tlc(app_drivers_tlc_session_record_in_place AppSessionRecord witnesses/WAppSessionRecordInPlace.cfg invariant PROPERTY Whole NODEADLOCK)
app_drivers_tlc(app_drivers_tlc_session_record_early AppSessionRecord witnesses/WAppSessionRecordEarly.cfg invariant PROPERTY Whole NODEADLOCK)
app_drivers_tlc(app_drivers_tlc_session_record_tidy_first AppSessionRecord witnesses/WAppSessionRecordTidyFirst.cfg invariant PROPERTY Whole NODEADLOCK)
app_drivers_tlc(app_drivers_tlc_session_record_reuse AppSessionRecord witnesses/WAppSessionRecordReuse.cfg invariant PROPERTY AsideKept NODEADLOCK)
app_drivers_tlc(app_drivers_tlc_session_record_mark AppSessionRecord witnesses/WAppSessionRecordMark.cfg invariant PROPERTY SameIsStored NODEADLOCK)
foreach(seed 1 2 3)
    app_drivers_tlc(app_drivers_tlc_session_record_trace_${seed} AppSessionRecordTrace AppSessionRecordTrace.cfg pass
                    WALK app_drivers_session_record_walk DATA AppSessionRecordTraceData SEED ${seed} STEPS 400)
endforeach()
app_drivers_tlc(app_drivers_tlc_session_record_trace_forgot AppSessionRecordTrace AppSessionRecordTrace.cfg invariant
                PROPERTY Matches NODEADLOCK
                WALK app_drivers_session_record_walk DATA AppSessionRecordTraceData SEED 1 STEPS 400 FAULTY forgot)

# What a driver started, ended with it and told to the AI (ended_work.h, driver_jobs.cpp): the model, a reversed witness
# for each wrong code it must refuse, and the trace walk over the real manager, two faulty walks refused.
app_drivers_tlc(app_drivers_tlc_ended_work AppEndedWork AppEndedWork.cfg pass NODEADLOCK)
app_drivers_tlc(app_drivers_tlc_ended_work_group_only AppEndedWork witnesses/WAppEndedWorkGroupOnly.cfg invariant PROPERTY NoGhost)
app_drivers_tlc(app_drivers_tlc_ended_work_whole_tree AppEndedWork witnesses/WAppEndedWorkWholeTree.cfg invariant PROPERTY Spared)
app_drivers_tlc(app_drivers_tlc_ended_work_unstored_stop AppEndedWork witnesses/WAppEndedWorkUnstoredStop.cfg invariant
                PROPERTY UnknownOnce)
app_drivers_tlc(app_drivers_tlc_ended_work_one_step AppEndedWork witnesses/WAppEndedWorkOneStep.cfg invariant PROPERTY Told)
app_drivers_tlc(app_drivers_tlc_ended_work_keeps_finished AppEndedWork witnesses/WAppEndedWorkKeepsFinished.cfg invariant
                PROPERTY NoOldNews)
app_drivers_tlc(app_drivers_tlc_ended_work_evidence_in_memory AppEndedWork witnesses/WAppEndedWorkEvidenceInMemory.cfg
                invariant PROPERTY Told)
foreach(seed 1 2 3 4)
    app_drivers_tlc(app_drivers_tlc_ended_work_trace_${seed} AppEndedWorkTrace AppEndedWorkTrace.cfg pass
                    WALK app_drivers_ended_work_walk DATA AppEndedWorkTraceData SEED ${seed} STEPS 300)
endforeach()
foreach(fault guessed unstored)
    app_drivers_tlc(app_drivers_tlc_ended_work_trace_faulty_${fault} AppEndedWorkTrace AppEndedWorkTrace.cfg
                    invariant PROPERTY Matches
                    WALK app_drivers_ended_work_walk DATA AppEndedWorkTraceData SEED 1 STEPS 300 FAULTY ${fault})
endforeach()

# A person's deferred opener across driver handover and server restart.
app_drivers_tlc(app_drivers_tlc_deferred_person AppDeferredPerson AppDeferredPerson.cfg pass NODEADLOCK)
app_drivers_tlc(app_drivers_tlc_deferred_person_forget AppDeferredPerson witnesses/WDeferredPersonForget.cfg
                invariant PROPERTY OnceAtFront NODEADLOCK)
app_drivers_tlc(app_drivers_tlc_deferred_person_speculate AppDeferredPerson witnesses/WDeferredPersonSpeculate.cfg
                invariant PROPERTY NoSpeculativeReplay NODEADLOCK)
foreach(seed RANGE 1 3)
    app_drivers_tlc(app_drivers_tlc_deferred_person_trace_${seed} AppDeferredPersonTrace AppDeferredPersonTrace.cfg pass
                    WALK app_drivers_deferred_person_walk DATA AppDeferredPersonTraceData SEED ${seed} STEPS 1)
endforeach()
# Scenario 4 is the ACP wait's hold/cold/cold, driven by its own walk: the prompt a
# session/set_config_option answer holds across two cold opens.
app_drivers_tlc(app_drivers_tlc_deferred_person_trace_4 AppDeferredPersonTrace AppDeferredPersonTrace.cfg pass
                WALK app_drivers_deferred_person_acp_walk DATA AppDeferredPersonTraceData SEED 4 STEPS 1)
foreach(pair missingintent:1 lostprompt:2 nowarning:3)
    string(REPLACE ":" ";" parts "${pair}")
    list(GET parts 0 fault)
    list(GET parts 1 seed)
    app_drivers_tlc(app_drivers_tlc_deferred_person_trace_faulty_${fault} AppDeferredPersonTrace AppDeferredPersonTrace.cfg
                    invariant PROPERTY DeferredMatches
                    WALK app_drivers_deferred_person_walk DATA AppDeferredPersonTraceData SEED ${seed} STEPS 1 FAULTY ${fault})
endforeach()

# Prompts and steers that wait for their pictures (app/drivers/prompt_images.cpp).
app_drivers_tlc(app_drivers_tlc_prompt_images PromptImages PromptImages.cfg pass NODEADLOCK)
foreach(w Unread:NeverUnread Overtakes:NoneOvertakes AnyAnswer:NeverUnread Forgets:NothingLost)
    string(REPLACE ":" ";" parts "${w}")
    list(GET parts 0 witness)
    list(GET parts 1 property)
    string(TOLOWER ${witness} lower)
    app_drivers_tlc(app_drivers_tlc_prompt_images_${lower} PromptImages witnesses/WPromptImages${witness}.cfg invariant
                    PROPERTY ${property} NODEADLOCK)
endforeach()
foreach(seed 1 2 3)
    app_drivers_tlc(app_drivers_tlc_prompt_images_trace_${seed} PromptImagesTrace PromptImagesTrace.cfg pass
                    WALK app_drivers_prompt_images_walk DATA PromptImagesTraceData SEED ${seed} STEPS 150)
endforeach()
# Faulty walk: the pictures are never waited for (no fitter is set), so a prompt goes at once.
app_drivers_tlc(app_drivers_tlc_prompt_images_trace_faulty_unread PromptImagesTrace PromptImagesTrace.cfg invariant
                PROPERTY TraceMatches
                WALK app_drivers_prompt_images_walk DATA PromptImagesTraceData SEED 1 STEPS 150 FAULTY unread)
