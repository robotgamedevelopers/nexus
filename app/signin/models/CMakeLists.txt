if("$ENV{TLA2TOOLS_JAR}" STREQUAL "" OR NOT EXISTS "$ENV{TLA2TOOLS_JAR}")
    message(FATAL_ERROR "APP_SIGNIN_MODELS is ON but TLA2TOOLS_JAR ('$ENV{TLA2TOOLS_JAR}') is not tla2tools.jar")
endif()

function(app_signin_tlc name module cfg expect)
    cmake_parse_arguments(T "" "PROPERTY;WALK;DATA;SEED;STEPS;FAULTY;MODE" "" ${ARGN})
    set(defs -DWORK=${CMAKE_CURRENT_BINARY_DIR}/work/${name} -DMODELS=${CMAKE_CURRENT_SOURCE_DIR}
             -DMODULE=${module} -DCFG=${cfg} -DEXPECT=${expect})
    foreach(one PROPERTY DATA SEED STEPS FAULTY MODE)
        if(DEFINED T_${one})     # a fault is named "off", which is false to if()
            list(APPEND defs -D${one}=${T_${one}})
        endif()
    endforeach()
    if(T_WALK)
        list(APPEND defs -DWALK=$<TARGET_FILE:${T_WALK}>)
    endif()
    add_test(NAME ${name} COMMAND ${CMAKE_COMMAND} ${defs} -P ${PROJECT_SOURCE_DIR}/cmake/tlc.cmake)
    set(timeout 600)
    if(NEXUS_TLC_UNCAPPED)
        set(timeout 0)
    endif()
    set_tests_properties(${name} PROPERTIES LABELS model TIMEOUT ${timeout})
endfunction()

# v1.0.80's checks of these models (tests/model/CMakeLists.txt :1196-1402, tests/sync/CMakeLists.txt :254-495), each
# as v1 had it, with the walks over v2's code. Two of the secret walk's faults changed with what they break: v1's
# "driver" is "unanswered" and its "driver-echo" is "reply-echo" (an AI is answered through SignInHub::Env, not a line
# on its driver's input).
app_signin_tlc(app_signin_tlc_secrets_spec MCSecrets MCSecrets.cfg pass)
app_signin_tlc(app_signin_tlc_secrets_spec_one MCSecrets MCSecretsOne.cfg pass)
app_signin_tlc(app_signin_tlc_secrets_spec_two MCSecrets MCSecretsTwo.cfg pass)
app_signin_tlc(app_signin_tlc_secrets_spec_wide MCSecrets MCSecretsWide.cfg pass)
app_signin_tlc(app_signin_tlc_secrets_spec_mixed MCSecrets MCSecretsMixed.cfg pass)
app_signin_tlc(app_signin_tlc_secrets_witness_reply_carries_value WSecReplyCarriesValue witnesses/WSecReplyCarriesValue.cfg invariant PROPERTY NoSecretToAsker)
app_signin_tlc(app_signin_tlc_secrets_witness_transcript_value WSecTranscriptValue witnesses/WSecTranscriptValue.cfg invariant PROPERTY NoSecretInTranscript)
app_signin_tlc(app_signin_tlc_secrets_witness_log_value WSecLogValue witnesses/WSecLogValue.cfg invariant PROPERTY NoSecretInLog)
app_signin_tlc(app_signin_tlc_secrets_witness_relay_to_windows WSecRelayToWindows witnesses/WSecRelayToWindows.cfg invariant PROPERTY NoSecretToWindows)
app_signin_tlc(app_signin_tlc_secrets_witness_store_twice WSecStoreTwice witnesses/WSecStoreTwice.cfg invariant PROPERTY AtMostOneStored)
app_signin_tlc(app_signin_tlc_secrets_witness_late_stored WSecLateStored witnesses/WSecLateStored.cfg action PROPERTY ClosedStaysClosed)
app_signin_tlc(app_signin_tlc_secrets_witness_ids_reused WSecIdsReused witnesses/WSecIdsReused.cfg action PROPERTY ClosedStaysClosed)
app_signin_tlc(app_signin_tlc_secrets_witness_two_open WSecTwoOpen witnesses/WSecTwoOpen.cfg invariant PROPERTY OneOpenPerAccount)
app_signin_tlc(app_signin_tlc_secrets_witness_busy_ignores_held WSecBusyIgnoresHeld witnesses/WSecBusyIgnoresHeld.cfg invariant PROPERTY OneOpenPerAccount)
app_signin_tlc(app_signin_tlc_secrets_witness_reply_twice WSecReplyTwice witnesses/WSecReplyTwice.cfg invariant PROPERTY AnsweredOnce)
app_signin_tlc(app_signin_tlc_secrets_witness_no_client_opens WSecNoClientOpens witnesses/WSecNoClientOpens.cfg action PROPERTY AskNeedsTaker)
app_signin_tlc(app_signin_tlc_secrets_witness_no_timeout WSecNoTimeout witnesses/WSecNoTimeout.cfg liveness)
app_signin_tlc(app_signin_tlc_secrets_witness_dialog_stays WSecDialogStays witnesses/WSecDialogStays.cfg liveness)
app_signin_tlc(app_signin_tlc_secrets_spec_bad MCSecrets MCSecretsBad.cfg pass)
app_signin_tlc(app_signin_tlc_secrets_spec_bad_two MCSecrets MCSecretsBadTwo.cfg pass)
app_signin_tlc(app_signin_tlc_secrets_witness_drop_on_failure WSecDropOnFailure witnesses/WSecDropOnFailure.cfg invariant PROPERTY ReceivedNeverDropped)
app_signin_tlc(app_signin_tlc_secrets_witness_late_after_deadline WSecLateAfterDeadline witnesses/WSecLateAfterDeadline.cfg invariant PROPERTY ReceivedNeverDropped)
app_signin_tlc(app_signin_tlc_secrets_witness_stored_before_durable WSecStoredBeforeDurable witnesses/WSecStoredBeforeDurable.cfg invariant PROPERTY StoredOnlyDurable)
app_signin_tlc(app_signin_tlc_secrets_witness_malformed_stored WSecMalformedStored witnesses/WSecMalformedStored.cfg invariant PROPERTY NoMalformedStored)
app_signin_tlc(app_signin_tlc_secrets_witness_held_never_retried WSecHeldNeverRetried witnesses/WSecHeldNeverRetried.cfg liveness)
app_signin_tlc(app_signin_tlc_secrets_witness_retire_silent WSecRetireSilent witnesses/WSecRetireSilent.cfg action PROPERTY RetiredIsSaid)
app_signin_tlc(app_signin_tlc_signin_spec_one MCSignIn MCSignInOne.cfg pass)
app_signin_tlc(app_signin_tlc_signin_spec_two MCSignIn MCSignInTwo.cfg pass)
app_signin_tlc(app_signin_tlc_signin_spec_two_live MCSignIn MCSignInTwoLive.cfg pass)
app_signin_tlc(app_signin_tlc_signin_spec_restart_loss MCSignIn MCSignInRestartLoss.cfg pass)
app_signin_tlc(app_signin_tlc_signin_spec_restart_loss_live MCSignIn MCSignInRestartLossLive.cfg pass)
app_signin_tlc(app_signin_tlc_signin_spec_gate MCSignIn MCSignInGate.cfg pass)
app_signin_tlc(app_signin_tlc_signin_witness_gate_taken WSignInGateTaken witnesses/WSignInGateTaken.cfg invariant PROPERTY GateForEveryPage)
app_signin_tlc(app_signin_tlc_signin_witness_late_dropped WSignInLateDropped witnesses/WSignInLateDropped.cfg invariant PROPERTY EveryPrintTaken)
app_signin_tlc(app_signin_tlc_signin_witness_claim_starts WSignInClaimStarts witnesses/WSignInClaimStarts.cfg invariant PROPERTY OneProcessPerAccount)
app_signin_tlc(app_signin_tlc_signin_witness_stray_forwards WSignInStrayForwards witnesses/WSignInStrayForwards.cfg invariant PROPERTY GateForwardsOnlyMatching)
app_signin_tlc(app_signin_tlc_signin_witness_stray_hostile WSignInStrayForwards witnesses/WSignInStrayHostile.cfg pass)
app_signin_tlc(app_signin_tlc_signin_witness_replay_any WSignInStrayForwards witnesses/WSignInReplayAny.cfg invariant PROPERTY CallbackOnlyMatching)
app_signin_tlc(app_signin_tlc_signin_witness_no_match_check WSignInStrayForwards witnesses/WSignInNoMatchCheck.cfg invariant PROPERTY CallbackOnlyMatching)
app_signin_tlc(app_signin_tlc_signin_witness_drop_token WSignInDropToken witnesses/WSignInDropToken.cfg invariant PROPERTY TokenNeverDropped)
app_signin_tlc(app_signin_tlc_signin_witness_ask_kept WSignInAskKept witnesses/WSignInAskKept.cfg invariant PROPERTY NoAskWhenSignedIn)
app_signin_tlc(app_signin_tlc_signin_witness_token_in_log WSignInTokenInLog witnesses/WSignInTokenInLog.cfg invariant PROPERTY NoTokenInLog)
app_signin_tlc(app_signin_tlc_signin_witness_no_timeout WSignInNoTimeout witnesses/WSignInNoTimeout.cfg liveness)
app_signin_tlc(app_signin_tlc_signin_witness_need_twice WSignInNeedTwice witnesses/WSignInNeedTwice.cfg invariant PROPERTY OneFlowPerAccount)
app_signin_tlc(app_signin_tlc_signin_witness_need_unrefused WSignInNeedUnrefused witnesses/WSignInNeedUnrefused.cfg action PROPERTY NeedOnlyAfterRefusal)
app_signin_tlc(app_signin_tlc_signin_witness_expired_keeps WSignInExpiredKeeps witnesses/WSignInExpiredKeeps.cfg invariant PROPERTY ProcessHasItsFlow)
app_signin_tlc(app_signin_tlc_signin_paste_spec SignInPaste MCSignInPaste.cfg pass)
app_signin_tlc(app_signin_tlc_signin_paste_spec_restart SignInPaste MCSignInPasteRestart.cfg pass)
app_signin_tlc(app_signin_tlc_signin_paste_remote_signs_in SignInPaste MCSignInPasteRemote.cfg invariant PROPERTY NeverSignedIn)
app_signin_tlc(app_signin_tlc_signin_paste_witness_local_only WSignInPasteLocalOnly witnesses/WSignInPasteLocalOnly.cfg pass)
app_signin_tlc(app_signin_tlc_signin_paste_claude_spec SignInPaste MCSignInPasteClaude.cfg pass)
app_signin_tlc(app_signin_tlc_signin_paste_claude_remote_signs_in SignInPaste MCSignInPasteClaudeRemote.cfg invariant PROPERTY NeverSignedIn)
app_signin_tlc(app_signin_tlc_signin_paste_claude_witness_gate_only WSignInPasteClaudeGateOnly witnesses/WSignInPasteClaudeGateOnly.cfg pass)
app_signin_tlc(app_signin_tlc_signin_paste_claude_witness_both WSignInPasteClaudeBoth witnesses/WSignInPasteClaudeBoth.cfg invariant PROPERTY OneAnswerPerFlow)
app_signin_tlc(app_signin_tlc_signin_paste_device_spec SignInPaste MCSignInPasteDevice.cfg pass)
app_signin_tlc(app_signin_tlc_signin_paste_device_remote_signs_in SignInPaste MCSignInPasteDeviceRemote.cfg invariant PROPERTY NeverSignedIn)
app_signin_tlc(app_signin_tlc_signin_paste_device_witness_local_only WSignInPasteLocalOnly witnesses/WSignInPasteDeviceLocalOnly.cfg pass)
app_signin_tlc(app_signin_tlc_signin_paste_codex_spec SignInPaste MCSignInPasteCodex.cfg pass)
app_signin_tlc(app_signin_tlc_signin_paste_codex_remote_signs_in SignInPaste MCSignInPasteCodexRemote.cfg invariant PROPERTY NeverSignedIn)
app_signin_tlc(app_signin_tlc_signin_paste_codex_witness_no_flag WSignInPasteCodexNoFlag witnesses/WSignInPasteCodexNoFlag.cfg pass)
app_signin_tlc(app_signin_tlc_signin_paste_codex_witness_always_off WSignInPasteCodexAlwaysOff witnesses/WSignInPasteCodexAlwaysOff.cfg invariant PROPERTY DeviceOnlyOffMachine)
app_signin_tlc(app_signin_tlc_signin_paste_witness_any_window WSignInPasteAnyWindow witnesses/WSignInPasteAnyWindow.cfg invariant PROPERTY CodeOnlyFromHolder)
app_signin_tlc(app_signin_tlc_signin_paste_witness_twice WSignInPasteTwice witnesses/WSignInPasteTwice.cfg invariant PROPERTY OneCodePerFlow)
app_signin_tlc(app_signin_tlc_signin_paste_witness_unasked WSignInPasteUnasked witnesses/WSignInPasteUnasked.cfg invariant PROPERTY CodeOnlyWhenAsked)
app_signin_tlc(app_signin_tlc_sign_in_notice_spec SignInNotice MCSignInNotice.cfg pass)
app_signin_tlc(app_signin_tlc_sign_in_notice_witness_stuck WSignInNoticeStuck witnesses/WSignInNoticeStuck.cfg invariant PROPERTY EndsOnAct)
app_signin_tlc(app_signin_tlc_sign_in_notice_witness_orphan WSignInNoticeStuck witnesses/WSignInNoticeOrphan.cfg invariant PROPERTY ProgressWhileRunning)
foreach(seed 1 2 3 4)
    app_signin_tlc(app_signin_tlc_sign_in_notice_trace_seed_${seed} SignInNoticeTrace SignInNoticeTrace.cfg pass
               WALK app_signin_sign_in_notice_walk DATA SignInNoticeTraceData SEED ${seed} STEPS 1000)
endforeach()
app_signin_tlc(app_signin_tlc_sign_in_notice_trace_faulty_stuck_rejected SignInNoticeTrace SignInNoticeTrace.cfg deadlock
               WALK app_signin_sign_in_notice_walk DATA SignInNoticeTraceData SEED 1 STEPS 1000 FAULTY stuck)
foreach(seed 1 2 3 4)
    app_signin_tlc(app_signin_tlc_secrets_trace_seed_${seed} SecretsTrace SecretsTrace.cfg pass
               WALK app_signin_secrets_walk DATA SecretsTraceData SEED ${seed} STEPS 2000)
endforeach()
app_signin_tlc(app_signin_tlc_secrets_trace_faulty_store-late_rejected SecretsTrace SecretsTrace.cfg invariant PROPERTY TraceMatches
               WALK app_signin_secrets_walk DATA SecretsTraceData SEED 7 STEPS 2000 FAULTY store-late)
app_signin_tlc(app_signin_tlc_secrets_trace_faulty_echo_rejected SecretsTrace SecretsTrace.cfg invariant PROPERTY CodeNoSecretInLog
               WALK app_signin_secrets_walk DATA SecretsTraceData SEED 1 STEPS 2000 FAULTY echo)
app_signin_tlc(app_signin_tlc_secrets_trace_faulty_unanswered_rejected SecretsTrace SecretsTrace.cfg invariant PROPERTY TraceMatches
               WALK app_signin_secrets_walk DATA SecretsTraceData SEED 1 STEPS 2000 FAULTY unanswered)
app_signin_tlc(app_signin_tlc_secrets_trace_faulty_reply-echo_rejected SecretsTrace SecretsTrace.cfg invariant PROPERTY CodeNoSecretToAsker
               WALK app_signin_secrets_walk DATA SecretsTraceData SEED 1 STEPS 2000 FAULTY reply-echo)
app_signin_tlc(app_signin_tlc_secrets_trace_faulty_retire-silent_rejected SecretsTrace SecretsTrace.cfg invariant PROPERTY TraceMatches
               WALK app_signin_secrets_walk DATA SecretsTraceData SEED 1 STEPS 2000 FAULTY retire-silent)
app_signin_tlc(app_signin_tlc_secrets_ended_spec SecretsEnded SecretsEnded.cfg pass)
app_signin_tlc(app_signin_tlc_secrets_ended_witness_oldest WSecEndedOldest witnesses/WSecEndedOldest.cfg invariant PROPERTY KeptAgrees)
app_signin_tlc(app_signin_tlc_secrets_ended_witness_keep_expired WSecEndedKeepExpired witnesses/WSecEndedKeepExpired.cfg invariant PROPERTY KeptAgrees)
foreach(seed 1 2 3 4)
    app_signin_tlc(app_signin_tlc_secrets_ended_trace_seed_${seed} SecretsEndedTrace SecretsEndedTrace.cfg pass
               WALK app_signin_secrets_ended_walk DATA SecretsEndedTraceData SEED ${seed} STEPS 400)
endforeach()
app_signin_tlc(app_signin_tlc_secrets_ended_trace_faulty_oldest_rejected SecretsEndedTrace SecretsEndedTrace.cfg deadlock
               WALK app_signin_secrets_ended_walk DATA SecretsEndedTraceData SEED 1 STEPS 400 FAULTY oldest)
foreach(seed 1 2 3 4 22)
    app_signin_tlc(app_signin_tlc_signin_trace_seed_${seed} SignInTrace SignInTrace.cfg pass
               WALK app_signin_signin_walk DATA SignInTraceData SEED ${seed} STEPS 6000)
endforeach()
app_signin_tlc(app_signin_tlc_signin_trace_faulty_claim_rejected SignInTrace SignInTrace.cfg invariant PROPERTY CodeOneProcessPerAccount
               WALK app_signin_signin_walk DATA SignInTraceData SEED 2 STEPS 6000 FAULTY claim)
app_signin_tlc(app_signin_tlc_signin_trace_faulty_callback_rejected SignInTrace SignInTrace.cfg invariant PROPERTY CodeOneCallbackPerFlow
               WALK app_signin_signin_walk DATA SignInTraceData SEED 1 STEPS 6000 FAULTY callback)
app_signin_tlc(app_signin_tlc_signin_trace_faulty_stray_rejected SignInTrace SignInTrace.cfg invariant PROPERTY CodeGateForwardsOnlyMatching
               WALK app_signin_signin_walk DATA SignInTraceData SEED 1 STEPS 6000 FAULTY stray)
app_signin_tlc(app_signin_tlc_signin_trace_faulty_select_rejected SignInTrace SignInTrace.cfg deadlock
               WALK app_signin_signin_walk DATA SignInTraceData SEED 1 STEPS 6000 FAULTY select)
app_signin_tlc(app_signin_tlc_signin_trace_hostile_seed_1 SignInTrace SignInTraceHostile.cfg pass
               WALK app_signin_signin_walk DATA SignInTraceData SEED 1 STEPS 6000 FAULTY stray)
app_signin_tlc(app_signin_tlc_signin_trace_faulty_stray_replay_rejected SignInTrace SignInTraceHostile.cfg invariant PROPERTY CodeCallbackOnlyMatching
               WALK app_signin_signin_walk DATA SignInTraceData SEED 1 STEPS 6000 FAULTY stray-replay)
foreach(seed 1 2 4)
    app_signin_tlc(app_signin_tlc_signin_paste_trace_seed_${seed} SignInPasteTrace SignInPasteTrace.cfg pass
               WALK app_signin_signin_paste_walk DATA SignInPasteTraceData SEED ${seed} STEPS 600)
endforeach()
app_signin_tlc(app_signin_tlc_signin_paste_trace_faulty_code_rejected SignInPasteTrace SignInPasteTrace.cfg invariant PROPERTY CodeCodeOnlyFromHolder
               WALK app_signin_signin_paste_walk DATA SignInPasteTraceData SEED 1 STEPS 600 FAULTY code)
foreach(seed 1 2)
    app_signin_tlc(app_signin_tlc_signin_paste_trace_claude_seed_${seed} SignInPasteTrace SignInPasteTrace.cfg pass
               WALK app_signin_signin_paste_walk DATA SignInPasteTraceData SEED ${seed} STEPS 600 MODE --claude)
endforeach()
app_signin_tlc(app_signin_tlc_signin_paste_trace_claude_faulty_answer_rejected SignInPasteTrace SignInPasteTrace.cfg invariant PROPERTY CodeOneAnswerPerFlow
               WALK app_signin_signin_paste_walk DATA SignInPasteTraceData SEED 1 STEPS 600 MODE --claude FAULTY answer)
foreach(seed 1 2)
    app_signin_tlc(app_signin_tlc_signin_paste_trace_device_seed_${seed} SignInPasteTrace SignInPasteTrace.cfg pass
               WALK app_signin_signin_paste_walk DATA SignInPasteTraceData SEED ${seed} STEPS 600 MODE --device)
endforeach()
app_signin_tlc(app_signin_tlc_signin_paste_trace_device_faulty_rejected SignInPasteTrace SignInPasteTrace.cfg invariant PROPERTY CodeNoCodeToDevice
               WALK app_signin_signin_paste_walk DATA SignInPasteTraceData SEED 1 STEPS 600 MODE --device FAULTY device)
foreach(seed 1 2)
    app_signin_tlc(app_signin_tlc_signin_paste_trace_codex_seed_${seed} SignInPasteTrace SignInPasteTrace.cfg pass
               WALK app_signin_signin_paste_walk DATA SignInPasteTraceData SEED ${seed} STEPS 600 MODE --codex)
endforeach()
app_signin_tlc(app_signin_tlc_signin_paste_trace_codex_faulty_rejected SignInPasteTrace SignInPasteTrace.cfg invariant PROPERTY CodeDeviceOnlyOffMachine
               WALK app_signin_signin_paste_walk DATA SignInPasteTraceData SEED 1 STEPS 600 MODE --codex FAULTY off)

# The channel they ride on (PrivateLink.tla): safety at two actions and two cuts, liveness at one cut, its three reversed
# witnesses, and the walk over the real two ends, with the fault that sends a sign-in's action twice.
app_signin_tlc(app_signin_tlc_private_link PrivateLink PrivateLink.cfg pass)
app_signin_tlc(app_signin_tlc_private_link_live PrivateLink PrivateLinkLive.cfg pass)
app_signin_tlc(app_signin_tlc_private_link_resend_flow PrivateLink witnesses/WPrivateLinkResendFlow.cfg invariant PROPERTY FlowInItsOwn)
app_signin_tlc(app_signin_tlc_private_link_silent_start PrivateLink witnesses/WPrivateLinkSilentStart.cfg invariant PROPERTY QuietIsAgreed)
app_signin_tlc(app_signin_tlc_private_link_silent_refusal PrivateLink witnesses/WPrivateLinkSilentRefusal.cfg invariant PROPERTY QuietIsAgreed)
foreach(seed 1 2 3 4)
    app_signin_tlc(app_signin_private_link_trace_${seed} PrivateLinkTrace PrivateLinkTrace.cfg pass
                   WALK app_signin_private_link_walk DATA PrivateLinkTraceData SEED ${seed} STEPS 300)
endforeach()
app_signin_tlc(app_signin_private_link_trace_faulty PrivateLinkTrace PrivateLinkTrace.cfg invariant PROPERTY Matches
               WALK app_signin_private_link_walk DATA PrivateLinkTraceData SEED 1 STEPS 300 FAULTY resend)

# An account's home while its vendor signs it in (login_home.h): the spec with a vendor that confirms a login and one
# that does not, a reversed witness for each of its rules, and seeded walks over the real thing on a real directory.
app_signin_tlc(app_signin_tlc_login_journal_spec LoginJournal LoginJournal.cfg pass)
app_signin_tlc(app_signin_tlc_login_journal_spec_plain LoginJournal LoginJournalPlain.cfg pass)
app_signin_tlc(app_signin_tlc_login_journal_witness_no_sweep LoginJournal witnesses/WLoginJournalNoSweep.cfg invariant PROPERTY NoStageLeft)
app_signin_tlc(app_signin_tlc_login_journal_witness_keep_record LoginJournal witnesses/WLoginJournalKeepRecord.cfg invariant PROPERTY NoRecordLeft)
app_signin_tlc(app_signin_tlc_login_journal_witness_unchecked LoginJournal witnesses/WLoginJournalUnchecked.cfg action PROPERTY NeverOverNewer)
app_signin_tlc(app_signin_tlc_login_journal_witness_unconfirmed LoginJournal witnesses/WLoginJournalUnconfirmed.cfg action PROPERTY NeverUnapproved)
if(NOT WIN32)
    foreach(seed 1 2 3)
        app_signin_tlc(app_signin_tlc_login_journal_trace_${seed} LoginJournalTrace LoginJournalTrace.cfg pass
                       WALK app_signin_login_journal_walk DATA LoginJournalTraceData SEED ${seed} STEPS 600 MODE confirms)
        app_signin_tlc(app_signin_tlc_login_journal_trace_plain_${seed} LoginJournalTrace LoginJournalTrace.cfg pass
                       WALK app_signin_login_journal_walk DATA LoginJournalTraceData SEED ${seed} STEPS 300)
    endforeach()
    app_signin_tlc(app_signin_tlc_login_journal_trace_faulty_silent LoginJournalTrace LoginJournalTrace.cfg deadlock
                   WALK app_signin_login_journal_walk DATA LoginJournalTraceData SEED 1 STEPS 300 FAULTY silent)
endif()
