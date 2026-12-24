if("$ENV{TLA2TOOLS_JAR}" STREQUAL "" OR NOT EXISTS "$ENV{TLA2TOOLS_JAR}")
    message(FATAL_ERROR "APP_SYNC_MODELS is ON but TLA2TOOLS_JAR ('$ENV{TLA2TOOLS_JAR}') is not tla2tools.jar")
endif()
find_program(app_sync_java java)
if(NOT app_sync_java AND "$ENV{JAVA}" STREQUAL "")
    message(FATAL_ERROR "APP_SYNC_MODELS is ON but java is not on PATH")
endif()

function(app_sync_tlc name module cfg expect)
    cmake_parse_arguments(T "NODEADLOCK" "PROPERTY;WALK;DATA;SEED;STEPS;FAULTY;MODE" "" ${ARGN})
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
        if(T_MODE)
            list(APPEND defs -DMODE=${T_MODE})
        endif()
    endif()
    add_test(NAME ${name} COMMAND ${CMAKE_COMMAND} ${defs} -P ${PROJECT_SOURCE_DIR}/cmake/tlc.cmake)
    if(APP_SYNC_TLC_UNCAPPED)
        set(timeout 0)
    else()
        set(timeout 120)
    endif()
    set_tests_properties(${name} PROPERTIES LABELS model TIMEOUT ${timeout})
endfunction()

# No pull-request job runs these (app-sync.yml builds with APP_SYNC_MODELS=OFF); the nightly's v2-models does,
# uncapped. A run by hand is capped at 120 s each, which two configurations are sized for: AppSync.cfg checks the command half (three
# seqs, two epochs, a failure, a restart, a take, one held command, the queues toward the window
# filling once) with no store transactions, and
# AppSyncStore.cfg the store half at the full store dimensions (two keys, three transactions, a
# compaction, a swap) with no commands. The two halves share only the wires a reconnect clears.
# In the nightly: AppSyncFullStore.cfg, the store half at the old AppSyncFull's store dimensions with
# the wire-1 window (two keys, three transactions, a compaction, a swap, dedup-only transactions), and
# AppSyncLiveCmdFull.cfg (liveness with three seqs, so a command held and one stalled). The old
# AppSyncFull's command half (two seqs, the outbox) is inside AppSync.cfg's (three seqs).
# Both halves at once at those dimensions is their product (5.6 million store-half states times 118,000
# command-half ones). It never finished (61 minutes, 13 GB, the queue growing 12 GB an hour,
# 2026-12-22). Each half checked alone is the same check. The reasons are in AppSync.tla, which composes
# AppSyncStoreHalf.tla and AppSyncCmdHalf.tla:
# - Each half's module declares only its own variables, so SANY refuses a guard or an update there that
#   reaches the other half. AppSyncStoreOnly.cfg (nightly, with the wire-1 window:
#   AppSyncFullStoreOnly.cfg) and AppSyncCmdOnly.cfg check those two modules on their own,
#   so a guard written in the composing module cannot hide a step from them.
# - Separable (every step changes one half, or clears the stream with a command step) is checked by
#   AppSync.cfg, AppSyncStore.cfg, AppSyncFullStore.cfg and AppSyncFull.cfg. StoreAlone and CmdAlone (each
#   half moves as it does alone, the composition's new-link steps included) are checked where their half
#   moves: CmdAlone by AppSync.cfg, StoreAlone by AppSyncFullStore.cfg, both by AppSyncStore.cfg;
#   and all three by AppSyncBoth.cfg with both halves moving, at the size of their witnesses. Each
#   costs a check per step (both on AppSyncFull.cfg: 446 s became 1,190 s at 2 workers), so not there.
# AppSyncFull.cfg checks both halves at once at a size that finishes, with every action on. The reversed
# witnesses are WAppSyncCoupledHalves.cfg (Separable), WAppSyncStoreNotAlone.cfg (StoreAlone) and
# WAppSyncCmdNotAlone.cfg (CmdAlone).
app_sync_tlc(app_sync_tlc_model AppSync AppSync.cfg pass)
app_sync_tlc(app_sync_tlc_model_store AppSync AppSyncStore.cfg pass)
app_sync_tlc(app_sync_tlc_model_both AppSync AppSyncBoth.cfg pass)
app_sync_tlc(app_sync_tlc_store_only AppSyncStoreHalf AppSyncStoreOnly.cfg pass)
app_sync_tlc(app_sync_tlc_cmd_only AppSyncCmdHalf AppSyncCmdOnly.cfg pass)
# Liveness under fairness (FairSpec) at small dimensions, with the invariants: every
# command is answered with the queues toward the window filling up (two seqs), and both windows
# (wire 2, and wire 1 with dedup-only transactions in the store) converge.
app_sync_tlc(app_sync_tlc_live_cmd AppSync AppSyncLiveCmd.cfg pass)
# Liveness with three seqs and no queue filling, so a command crosses the ack bound and its resend
# may overtake the next link's hello: the server's own drops are not assumed finite.
app_sync_tlc(app_sync_tlc_live_cmd3 AppSync AppSyncLiveCmd3.cfg pass)
# A window that resends all at once (not ours) cannot push the server past its ack bound, or run one twice.
app_sync_tlc(app_sync_tlc_resend_all_safe AppSync AppSyncResendAll.cfg pass)
app_sync_tlc(app_sync_tlc_live_store AppSync AppSyncLiveStore.cfg pass)
# The outbox cap alone (bug no-state-gate: sync.state read while its frames wait) keeps it bounded.
app_sync_tlc(app_sync_tlc_cap_only AppSync AppSyncCapOnly.cfg pass)
app_sync_tlc(app_sync_tlc_model_full AppSync AppSyncFull.cfg pass)
app_sync_tlc(app_sync_tlc_model_full_store AppSync AppSyncFullStore.cfg pass)
app_sync_tlc(app_sync_tlc_live_cmd_full AppSync AppSyncLiveCmdFull.cfg pass)
app_sync_tlc(app_sync_tlc_full_store_only AppSyncStoreHalf AppSyncFullStoreOnly.cfg pass)
set(app_sync_nightly app_sync_tlc_model_full app_sync_tlc_model_full_store app_sync_tlc_live_cmd_full
    app_sync_tlc_full_store_only)
set_property(TEST ${app_sync_nightly} APPEND PROPERTY LABELS nightly)
set_tests_properties(${app_sync_nightly} PROPERTIES TIMEOUT 0)
app_sync_tlc(app_sync_tlc_coupled_halves AppSync witnesses/WAppSyncCoupledHalves.cfg action PROPERTY Separable)
app_sync_tlc(app_sync_tlc_store_not_alone AppSync witnesses/WAppSyncStoreNotAlone.cfg action PROPERTY StoreAlone)
app_sync_tlc(app_sync_tlc_cmd_not_alone AppSync witnesses/WAppSyncCmdNotAlone.cfg action PROPERTY CmdAlone)
app_sync_tlc(app_sync_tlc_outoforderseq AppSync witnesses/WAppSyncOutOfOrderSeq.cfg invariant PROPERTY OrderedSeq)
app_sync_tlc(app_sync_tlc_stalecompacted AppSync witnesses/WAppSyncStaleCompacted.cfg invariant PROPERTY NoStaleCompactedResume)
app_sync_tlc(app_sync_tlc_duplicatecmd AppSync witnesses/WAppSyncDuplicateCmd.cfg invariant PROPERTY CmdAtMostOnce)
app_sync_tlc(app_sync_tlc_losthandover AppSync witnesses/WAppSyncLostHandover.cfg invariant PROPERTY HandoverIntegrity)
app_sync_tlc(app_sync_tlc_uncommittedsync AppSync witnesses/WAppSyncUncommittedSync.cfg invariant PROPERTY OnlyCommittedSynced)
app_sync_tlc(app_sync_tlc_versionmismatch AppSync witnesses/WAppSyncVersionMismatch.cfg invariant PROPERTY VersionGate)
app_sync_tlc(app_sync_tlc_restart_adopts_claim AppSync witnesses/WAppSyncRestartAdoptsClaim.cfg invariant PROPERTY CmdAtMostOnce)
app_sync_tlc(app_sync_tlc_accept_foreign_hello AppSync witnesses/WAppSyncAcceptForeignHello.cfg invariant PROPERTY NoForeignHello)
app_sync_tlc(app_sync_tlc_split_commit AppSync witnesses/WAppSyncSplitCommit.cfg invariant PROPERTY CmdAtMostOnce)
app_sync_tlc(app_sync_tlc_hello_claims_pending AppSync witnesses/WAppSyncHelloClaimsPending.cfg invariant PROPERTY AckHasOutcome)
app_sync_tlc(app_sync_tlc_failed_keeps_seq AppSync witnesses/WAppSyncFailedKeepsSeq.cfg invariant PROPERTY NoCmdWedge)
app_sync_tlc(app_sync_tlc_cmd_before_hello AppSync witnesses/WAppSyncCmdBeforeHello.cfg invariant PROPERTY AckHasOutcome)
app_sync_tlc(app_sync_tlc_erase_undrained AppSync witnesses/WAppSyncEraseUndrained.cfg invariant PROPERTY CmdAtMostOnce)
app_sync_tlc(app_sync_tlc_drop_when_full AppSync witnesses/WAppSyncDropWhenFull.cfg invariant PROPERTY NoCmdLost)
app_sync_tlc(app_sync_tlc_hello_seen_before_reply AppSync witnesses/WAppSyncHelloSeenBeforeReply.cfg invariant PROPERTY AckHasOutcome)
app_sync_tlc(app_sync_tlc_tick_skips_read AppSync witnesses/WAppSyncTickSkipsRead.cfg liveness PROPERTY CmdsAnswered)
app_sync_tlc(app_sync_tlc_gapped_dedup AppSync witnesses/WAppSyncGappedDedup.cfg liveness PROPERTY WindowsConverge)
app_sync_tlc(app_sync_tlc_unbounded_outbox AppSync witnesses/WAppSyncUnboundedOutbox.cfg invariant PROPERTY OutboxBounded)
app_sync_tlc(app_sync_tlc_unbounded_acks AppSync witnesses/WAppSyncUnboundedAcks.cfg invariant PROPERTY AcksBounded)
app_sync_tlc(app_sync_tlc_run_when_over AppSync witnesses/WAppSyncRunWhenOver.cfg invariant PROPERTY AcksBounded)
app_sync_tlc(app_sync_tlc_drop_before_hello AppSync witnesses/WAppSyncDropBeforeHello.cfg liveness PROPERTY CmdsAnswered)
app_sync_tlc(app_sync_tlc_resend_all AppSync witnesses/WAppSyncResendAll.cfg liveness PROPERTY CmdsAnswered)

app_sync_tlc(app_sync_cursor_tlc_model AppSyncCursor AppSyncCursor.cfg pass)
app_sync_tlc(app_sync_cursor_tlc_lazynotes AppSyncCursor witnesses/WAppSyncCursorLazyNotes.cfg invariant PROPERTY WaitingNeverGrey)
app_sync_tlc(app_sync_cursor_tlc_wakegrey AppSyncCursor witnesses/WAppSyncCursorWakeGrey.cfg invariant PROPERTY WaitingNeverGrey)
app_sync_tlc(app_sync_cursor_tlc_retrygrey AppSyncCursor witnesses/WAppSyncCursorRetryGrey.cfg invariant PROPERTY WaitingNeverGrey)
app_sync_tlc(app_sync_cursor_tlc_owngrey AppSyncCursor witnesses/WAppSyncCursorOwnGrey.cfg invariant PROPERTY WaitingNeverGrey)
app_sync_tlc(app_sync_cursor_tlc_sshgrey AppSyncCursor witnesses/WAppSyncCursorSshGrey.cfg invariant PROPERTY WaitingNeverGrey)
app_sync_tlc(app_sync_cursor_tlc_goalgrey AppSyncCursor witnesses/WAppSyncCursorGoalGrey.cfg invariant PROPERTY WaitingNeverGrey)
app_sync_tlc(app_sync_cursor_tlc_passiveout AppSyncCursor witnesses/WAppSyncCursorPassiveOutStaysBlue.cfg invariant PROPERTY PassiveWaitYieldsToOutOfCredits)
app_sync_tlc(app_sync_cursor_tlc_latereopen AppSyncCursor witnesses/WAppSyncCursorLateReopen.cfg invariant PROPERTY ClosedStaysClosed)
app_sync_tlc(app_sync_cursor_tlc_staleprimary AppSyncCursor witnesses/WAppSyncCursorStalePrimary.cfg invariant PROPERTY PrimaryIsOpen)
app_sync_tlc(app_sync_cursor_tlc_splitclose AppSyncCursor witnesses/WAppSyncCursorSplitClose.cfg invariant PROPERTY MemoryMatchesDisk)

foreach(seed 1 2 3)
    app_sync_tlc(app_sync_tlc_trace_${seed} AppSyncTrace AppSyncTrace.cfg pass
                 WALK app_sync_walk DATA AppSyncTraceData SEED ${seed} STEPS 120)
    app_sync_tlc(app_sync_cursor_trace_${seed} AppSyncCursorTrace AppSyncCursorTrace.cfg pass
                 WALK app_sync_walk DATA AppSyncCursorTraceData SEED ${seed} STEPS 100 MODE --cursor)
endforeach()

app_sync_tlc(app_sync_tlc_trace_faulty AppSyncTrace AppSyncTrace.cfg invariant PROPERTY Matches NODEADLOCK
             WALK app_sync_walk DATA AppSyncTraceData SEED 1 STEPS 1 FAULTY dupcmd)
app_sync_tlc(app_sync_tlc_trace_faulty_wedge AppSyncTrace AppSyncTrace.cfg invariant PROPERTY Matches NODEADLOCK
             WALK app_sync_walk DATA AppSyncTraceData SEED 1 STEPS 1 FAULTY wedge)
app_sync_tlc(app_sync_cursor_trace_faulty AppSyncCursorTrace AppSyncCursorTrace.cfg invariant PROPERTY Matches NODEADLOCK
             WALK app_sync_walk DATA AppSyncCursorTraceData SEED 1 STEPS 1 FAULTY pendinggrey MODE --cursor)

# Row 3.7, the transcript's append-only layout and its record-by-record sync (AppTranscript.tla):
# capacity 3, two transactions, both views; each reversed witness refused by its invariant; the
# trace walk over the real TranscriptLog, Store, ServerSync and WindowSync at capacity 4. These run
# wherever APP_SYNC_MODELS is ON (the nightly); app-sync.yml's pull-request legs pass it OFF, so a
# pull request that changes them names its own run in its body.
app_sync_tlc(app_transcript_tlc_model AppTranscript AppTranscript.cfg pass)
app_sync_tlc(app_transcript_tlc_noerase AppTranscript witnesses/WAppTranscriptNoErase.cfg invariant
             PROPERTY StoreHoldsPublished)
app_sync_tlc(app_transcript_tlc_skiphidden AppTranscript witnesses/WAppTranscriptSkipHidden.cfg invariant
             PROPERTY Converged)
app_sync_tlc(app_transcript_tlc_stalecache AppTranscript witnesses/WAppTranscriptStaleCache.cfg invariant
             PROPERTY CacheTruth)
app_sync_tlc(app_transcript_tlc_rewriteall AppTranscript witnesses/WAppTranscriptRewriteAll.cfg invariant
             PROPERTY MinimalWrites)
foreach(seed 1 2 3)
    app_sync_tlc(app_transcript_trace_${seed} AppTranscriptTrace AppTranscriptTrace.cfg pass
                 WALK app_transcript_walk DATA AppTranscriptTraceData SEED ${seed} STEPS 120)
endforeach()
app_sync_tlc(app_transcript_trace_faulty AppTranscriptTrace AppTranscriptTrace.cfg invariant PROPERTY Matches
             NODEADLOCK WALK app_transcript_walk DATA AppTranscriptTraceData SEED 1 STEPS 1 FAULTY stale)

# A blob the server does not hold, answered by the engine's resolver now or later (reply images): the model at two
# ids and two asks each, with a file written again between them, its reversed witnesses, and the trace walk over the real ServerSync and WindowSync.
app_sync_tlc(app_sync_blob_tlc_model AppBlobResolve AppBlobResolve.cfg pass NODEADLOCK)
app_sync_tlc(app_sync_blob_tlc_rewrite AppBlobResolve AppBlobRewrite.cfg pass NODEADLOCK)
app_sync_tlc(app_sync_blob_tlc_kept AppBlobResolve witnesses/WAppBlobKept.cfg invariant PROPERTY NothingKept NODEADLOCK)
app_sync_tlc(app_sync_blob_tlc_kept_stale AppBlobResolve witnesses/WAppBlobKeptStale.cfg invariant PROPERTY Fresh NODEADLOCK)
app_sync_tlc(app_sync_blob_tlc_resolve_twice AppBlobResolve witnesses/WAppBlobResolveTwice.cfg invariant PROPERTY OneJob NODEADLOCK)
app_sync_tlc(app_sync_blob_tlc_silent_refusal AppBlobResolve witnesses/WAppBlobSilentRefusal.cfg invariant PROPERTY AnswerOwed NODEADLOCK)
foreach(seed 1 2 3)
    app_sync_tlc(app_sync_blob_trace_${seed} AppBlobResolveTrace AppBlobResolveTrace.cfg pass
                 WALK app_sync_blob_walk DATA AppBlobResolveTraceData SEED ${seed} STEPS 200)
endforeach()
app_sync_tlc(app_sync_blob_trace_faulty AppBlobResolveTrace AppBlobResolveTrace.cfg invariant PROPERTY Matches NODEADLOCK
             WALK app_sync_blob_walk DATA AppBlobResolveTraceData SEED 1 STEPS 1 FAULTY resolvetwice)
app_sync_tlc(app_sync_blob_trace_faulty_keep AppBlobResolveTrace AppBlobResolveTrace.cfg invariant PROPERTY Matches NODEADLOCK
             WALK app_sync_blob_walk DATA AppBlobResolveTraceData SEED 1 STEPS 1 FAULTY keep)

# The window's file of its commands, and a window that cannot write it: four commands, four lineages, two times the file
# cannot be written; its six reversed witnesses; and the walk over the real WindowSync, ServerSync and Store.
app_sync_tlc(app_sync_unsent_tlc_model AppUnsentFile AppUnsentFile.cfg pass NODEADLOCK)
app_sync_tlc(app_sync_unsent_tlc_wait AppUnsentFile witnesses/WAppUnsentFileWait.cfg invariant PROPERTY NotStuck NODEADLOCK)
app_sync_tlc(app_sync_unsent_tlc_sameline AppUnsentFile witnesses/WAppUnsentFileSameLine.cfg invariant PROPERTY Own NODEADLOCK)
app_sync_tlc(app_sync_unsent_tlc_unheard AppUnsentFile witnesses/WAppUnsentFileUnheard.cfg invariant PROPERTY Once NODEADLOCK)
app_sync_tlc(app_sync_unsent_tlc_infile AppUnsentFile witnesses/WAppUnsentFileInFile.cfg invariant PROPERTY Once NODEADLOCK)
app_sync_tlc(app_sync_unsent_tlc_handsold AppUnsentFile witnesses/WAppUnsentFileHandsOld.cfg invariant PROPERTY Once NODEADLOCK)
app_sync_tlc(app_sync_unsent_tlc_tellfile AppUnsentFile witnesses/WAppUnsentFileTellFile.cfg invariant PROPERTY Own NODEADLOCK)
foreach(seed 1 2 3)
    app_sync_tlc(app_sync_unsent_trace_${seed} AppUnsentFileTrace AppUnsentFileTrace.cfg pass
                 WALK app_sync_unsent_file_walk DATA AppUnsentFileTraceData SEED ${seed} STEPS 300)
endforeach()
app_sync_tlc(app_sync_unsent_trace_faulty AppUnsentFileTrace AppUnsentFileTrace.cfg invariant PROPERTY Matches NODEADLOCK
             WALK app_sync_unsent_file_walk DATA AppUnsentFileTraceData SEED 1 STEPS 1 FAULTY sameline)

# A file the window sends the server (attachments), in chunks one at a time, answered now or later by the engine's
# receiver: the model at two uploads of two chunks and one dropped link or new window, its three reversed witnesses, and the trace
# walk over the real ServerSync and WindowSync.
app_sync_tlc(app_sync_upload_tlc_model AppUpload AppUpload.cfg pass NODEADLOCK)
app_sync_tlc(app_sync_upload_tlc_no_wait AppUpload witnesses/WAppUploadNoWait.cfg invariant PROPERTY StopAndWait NODEADLOCK)
app_sync_tlc(app_sync_upload_tlc_silent_refusal AppUpload witnesses/WAppUploadSilentRefusal.cfg invariant PROPERTY AnswerOwed NODEADLOCK)
app_sync_tlc(app_sync_upload_tlc_by_id AppUpload witnesses/WAppUploadById.cfg invariant PROPERTY OwnAnswer NODEADLOCK)
foreach(seed 1 2 3)
    app_sync_tlc(app_sync_upload_trace_${seed} AppUploadTrace AppUploadTrace.cfg pass
                 WALK app_sync_upload_walk DATA AppUploadTraceData SEED ${seed} STEPS 200)
endforeach()
app_sync_tlc(app_sync_upload_trace_faulty AppUploadTrace AppUploadTrace.cfg invariant PROPERTY Matches NODEADLOCK
             WALK app_sync_upload_walk DATA AppUploadTraceData SEED 1 STEPS 1 FAULTY twice)
app_sync_tlc(app_sync_upload_trace_faulty_by_id AppUploadTrace AppUploadTrace.cfg invariant PROPERTY Matches NODEADLOCK
             WALK app_sync_upload_walk DATA AppUploadTraceData SEED 1 STEPS 1 FAULTY byid)

# Whether each AI can run (app/sync/ai_readiness.h), carried from v1.0.80's AIReadiness: the book's rules at one AI with
# every problem, at two AIs, and at one whose check can reach its provider; its five reversed witnesses; and the trace
# walk over the real book, with the two broken books TLC must refuse.
app_sync_tlc(app_sync_ai_readiness_tlc_model MCAppAiReadiness MCAppAiReadiness.cfg pass NODEADLOCK)
app_sync_tlc(app_sync_ai_readiness_tlc_two MCAppAiReadiness MCAppAiReadinessTwo.cfg pass NODEADLOCK)
app_sync_tlc(app_sync_ai_readiness_tlc_provider MCAppAiReadiness MCAppAiReadinessProvider.cfg pass NODEADLOCK)
app_sync_tlc(app_sync_ai_readiness_tlc_broken_default MCAppAiReadiness witnesses/WAppAiReadyBrokenDefault.cfg invariant PROPERTY DefaultsWork NODEADLOCK)
app_sync_tlc(app_sync_ai_readiness_tlc_silent MCAppAiReadiness witnesses/WAppAiReadySilent.cfg invariant PROPERTY ReadyTruthful NODEADLOCK)
app_sync_tlc(app_sync_ai_readiness_tlc_stale MCAppAiReadiness witnesses/WAppAiReadyStale.cfg invariant PROPERTY ReadyTruthful NODEADLOCK)
app_sync_tlc(app_sync_ai_readiness_tlc_timed_session MCAppAiReadiness witnesses/WAppAiReadyTimedSession.cfg invariant PROPERTY ContactsOnEvents NODEADLOCK)
app_sync_tlc(app_sync_ai_readiness_tlc_no_recheck MCAppAiReadiness witnesses/WAppAiReadyNoRecheck.cfg liveness PROPERTY DriftCaught NODEADLOCK)
foreach(seed 1 2 3)
    app_sync_tlc(app_sync_ai_readiness_trace_${seed} AppAiReadinessTrace AppAiReadinessTrace.cfg pass NODEADLOCK
                 WALK app_sync_ai_readiness_walk DATA AppAiReadinessTraceData SEED ${seed} STEPS 200)
endforeach()
app_sync_tlc(app_sync_ai_readiness_trace_stale AppAiReadinessTrace AppAiReadinessTrace.cfg invariant PROPERTY Matches NODEADLOCK
             WALK app_sync_ai_readiness_walk DATA AppAiReadinessTraceData SEED 1 STEPS 200 FAULTY stale)
app_sync_tlc(app_sync_ai_readiness_trace_timed AppAiReadinessTrace AppAiReadinessTrace.cfg invariant PROPERTY Matches NODEADLOCK
             WALK app_sync_ai_readiness_walk DATA AppAiReadinessTraceData SEED 1 STEPS 200 FAULTY timed)

# Which sessions want the person (app/sync/attention.h), carried from v1.0.80's Attention: two windows and two
# sessions with every invariant and ReadClears, the same with the notifiers stepping across a server restart, its four
# reversed witnesses, and the trace walk over the real desk, reporters and notifiers with its four faults.
app_sync_tlc(app_sync_attention_tlc_model AppAttention AppAttention.cfg pass NODEADLOCK)
app_sync_tlc(app_sync_attention_tlc_notify AppAttention AppAttentionNotify.cfg pass NODEADLOCK)
# As in v1, these two are too large for a pull request's leg.
set_property(TEST app_sync_attention_tlc_model app_sync_attention_tlc_notify APPEND PROPERTY LABELS nightly)
set_tests_properties(app_sync_attention_tlc_model app_sync_attention_tlc_notify PROPERTIES TIMEOUT 0)
app_sync_tlc(app_sync_attention_tlc_local AppAttention witnesses/WAppAttentionLocal.cfg liveness PROPERTY ReadClears NODEADLOCK)
app_sync_tlc(app_sync_attention_tlc_post_viewed AppAttention witnesses/WAppAttentionPostViewed.cfg invariant PROPERTY ViewedNeverMarked NODEADLOCK)
app_sync_tlc(app_sync_attention_tlc_no_mend AppAttention witnesses/WAppAttentionNoMend.cfg invariant PROPERTY Agreed NODEADLOCK)
app_sync_tlc(app_sync_attention_tlc_keep_seen AppAttention witnesses/WAppAttentionKeepSeen.cfg invariant PROPERTY OwedIsNew NODEADLOCK)
foreach(seed 1 2 3)
    app_sync_tlc(app_sync_attention_trace_${seed} AppAttentionTrace AppAttentionTrace.cfg pass NODEADLOCK
                 WALK app_sync_attention_walk DATA AppAttentionTraceData SEED ${seed} STEPS 300)
endforeach()
foreach(fault local nomend postviewed keepseen)
    app_sync_tlc(app_sync_attention_trace_${fault} AppAttentionTrace AppAttentionTrace.cfg invariant PROPERTY Matches NODEADLOCK
                 WALK app_sync_attention_walk DATA AppAttentionTraceData SEED 1 STEPS 600 FAULTY ${fault})
endforeach()

# Port piece D1, the growing reply in pieces (AppTranscriptGrowth.tla), both views: capacity 3 over two transactions,
# and capacity 2 over three (a piece left by one reply, hidden growth over it, then another reply). Both at 3 pass the
# two minutes of a check. Each reversed witness is refused by its invariant; the trace walk over the real objects runs
# at capacity 4.
app_sync_tlc(app_transcript_growth_tlc_model AppTranscriptGrowth AppTranscriptGrowth.cfg pass)
app_sync_tlc(app_transcript_growth_tlc_long AppTranscriptGrowth AppTranscriptGrowthLong.cfg pass)
app_sync_tlc(app_transcript_growth_tlc_noprefix AppTranscriptGrowth witnesses/WAppTranscriptGrowthNoPrefix.cfg invariant
             PROPERTY StoreReads)
app_sync_tlc(app_transcript_growth_tlc_noerase AppTranscriptGrowth witnesses/WAppTranscriptGrowthNoErase.cfg invariant
             PROPERTY NoStray)
app_sync_tlc(app_transcript_growth_tlc_stalecache AppTranscriptGrowth witnesses/WAppTranscriptGrowthStaleCache.cfg invariant
             PROPERTY CacheTruth)
app_sync_tlc(app_transcript_growth_tlc_whole AppTranscriptGrowth witnesses/WAppTranscriptGrowthWhole.cfg invariant
             PROPERTY OnlyNew)
app_sync_tlc(app_transcript_growth_tlc_readall AppTranscriptGrowth witnesses/WAppTranscriptGrowthReadAll.cfg invariant
             PROPERTY WindowReads)
foreach(seed 1 2 3)
    app_sync_tlc(app_transcript_growth_trace_${seed} AppTranscriptGrowthTrace AppTranscriptGrowthTrace.cfg pass
                 WALK app_transcript_growth_walk DATA AppTranscriptGrowthTraceData SEED ${seed} STEPS 200)
endforeach()
app_sync_tlc(app_transcript_growth_trace_faulty AppTranscriptGrowthTrace AppTranscriptGrowthTrace.cfg invariant
             PROPERTY Matches NODEADLOCK WALK app_transcript_growth_walk DATA AppTranscriptGrowthTraceData SEED 1
             STEPS 1 FAULTY extra)

# Port piece D1, older entries on request (AppTranscriptHistory.tla): capacity 3, a tail and a page of one entry;
# the liveness of the asks on its own at one transaction less; each reversed witness refused by its property; the
# trace walk over the real ServerSync and WindowSync at the code's own tail.
app_sync_tlc(app_transcript_history_tlc_model AppTranscriptHistory AppTranscriptHistory.cfg pass)
app_sync_tlc(app_transcript_history_tlc_live AppTranscriptHistory AppTranscriptHistoryLive.cfg pass)
app_sync_tlc(app_transcript_history_tlc_pageahead AppTranscriptHistory witnesses/WAppTranscriptHistoryPageAhead.cfg invariant
             PROPERTY Held)
app_sync_tlc(app_transcript_history_tlc_keepbelow AppTranscriptHistory witnesses/WAppTranscriptHistoryKeepBelow.cfg invariant
             PROPERTY Held)
app_sync_tlc(app_transcript_history_tlc_shrinkstays AppTranscriptHistory witnesses/WAppTranscriptHistoryShrinkStays.cfg invariant
             PROPERTY Bounds)
app_sync_tlc(app_transcript_history_tlc_stalepage AppTranscriptHistory witnesses/WAppTranscriptHistoryStalePage.cfg invariant
             PROPERTY Held)
app_sync_tlc(app_transcript_history_tlc_lostask AppTranscriptHistory witnesses/WAppTranscriptHistoryLostAsk.cfg liveness
             PROPERTY Whole)
foreach(seed 1 2 3)
    app_sync_tlc(app_transcript_history_trace_${seed} AppTranscriptHistoryTrace AppTranscriptHistoryTrace.cfg pass
                 WALK app_transcript_history_walk DATA AppTranscriptHistoryTraceData SEED ${seed} STEPS 200)
endforeach()
app_sync_tlc(app_transcript_history_trace_faulty AppTranscriptHistoryTrace AppTranscriptHistoryTrace.cfg invariant
             PROPERTY Matches NODEADLOCK WALK app_transcript_history_walk DATA AppTranscriptHistoryTraceData SEED 1
             STEPS 3 FAULTY below)

# When the window's link asks its server for a session again (redial.h), carried from v1.0.80: three servers in turn,
# its four reversed witnesses, and the trace walk over the real decision.
app_sync_tlc(app_sync_reconnect_tlc_model Reconnect Reconnect.cfg pass)
app_sync_tlc(app_sync_reconnect_tlc_once WReconnectOnce witnesses/WReconnectOnce.cfg liveness PROPERTY Reconnects)
app_sync_tlc(app_sync_reconnect_tlc_only_ended WReconnectOnlyEnded witnesses/WReconnectOnlyEnded.cfg liveness PROPERTY Reconnects)
app_sync_tlc(app_sync_reconnect_tlc_gives_up WReconnectGivesUp witnesses/WReconnectGivesUp.cfg liveness PROPERTY Reconnects)
app_sync_tlc(app_sync_reconnect_tlc_hot_loop WReconnectHotLoop witnesses/WReconnectHotLoop.cfg action PROPERTY FirstHearingWaits)
app_sync_tlc(app_sync_reconnect_tlc_cached WReconnectCached witnesses/WReconnectCached.cfg action PROPERTY DialsLive)
foreach(seed 1 2 3)
    app_sync_tlc(app_sync_reconnect_trace_${seed} ReconnectTrace ReconnectTrace.cfg pass
                 WALK app_sync_reconnect_walk DATA ReconnectTraceData SEED ${seed} STEPS 400)
endforeach()
foreach(fault cached no-reset)
    app_sync_tlc(app_sync_reconnect_trace_faulty_${fault} ReconnectTrace ReconnectTrace.cfg deadlock
                 WALK app_sync_reconnect_walk DATA ReconnectTraceData SEED 1 STEPS 400 FAULTY ${fault})
endforeach()

# One window's id on several links, each with a ServerSync of its own (window_claims.h): its commands run once.
app_sync_tlc(app_sync_window_claim_tlc_model WindowClaim WindowClaim.cfg pass)
app_sync_tlc(app_sync_window_claim_tlc_no_reload WindowClaim witnesses/WWindowClaimNoReload.cfg invariant PROPERTY AtMostOnce)
app_sync_tlc(app_sync_window_claim_tlc_no_end WindowClaim witnesses/WWindowClaimNoEnd.cfg invariant PROPERTY AtMostOnce)
foreach(seed 1 2 3)
    app_sync_tlc(app_sync_window_claim_trace_${seed} WindowClaimTrace WindowClaimTrace.cfg pass
                 WALK app_sync_window_claim_walk DATA WindowClaimTraceData SEED ${seed} STEPS 200)
endforeach()
app_sync_tlc(app_sync_window_claim_trace_faulty WindowClaimTrace WindowClaimTrace.cfg deadlock
             WALK app_sync_window_claim_walk DATA WindowClaimTraceData SEED 1 STEPS 200 FAULTY both)

# When the window counts its server as lost by silence (app/sync/link_heard.h): a server that runs never is, a pause of
# the window's own included, and one that stopped is found; three reversed witnesses, and the trace walk over a real
# window and server sync, refused when the question is never sent.
app_sync_tlc(app_sync_link_heard_tlc_model AppLinkHeard AppLinkHeard.cfg pass NODEADLOCK)
app_sync_tlc(app_sync_link_heard_tlc_no_ask AppLinkHeard witnesses/WAppLinkHeardNoAsk.cfg invariant PROPERTY NeverFalse NODEADLOCK)
app_sync_tlc(app_sync_link_heard_tlc_whole_gap AppLinkHeard witnesses/WAppLinkHeardWholeGap.cfg invariant PROPERTY NeverFalse NODEADLOCK)
app_sync_tlc(app_sync_link_heard_tlc_patient AppLinkHeard witnesses/WAppLinkHeardPatient.cfg invariant PROPERTY Found NODEADLOCK)
foreach(seed 1 2 3)
    app_sync_tlc(app_sync_link_heard_trace_${seed} AppLinkHeardTrace AppLinkHeardTrace.cfg pass
                 WALK app_sync_link_heard_walk DATA AppLinkHeardTraceData SEED ${seed} STEPS 600)
endforeach()
app_sync_tlc(app_sync_link_heard_trace_unasked AppLinkHeardTrace AppLinkHeardTrace.cfg invariant PROPERTY Matches NODEADLOCK
             WALK app_sync_link_heard_walk DATA AppLinkHeardTraceData SEED 1 STEPS 600 FAULTY unasked)
