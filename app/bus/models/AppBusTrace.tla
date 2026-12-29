----------------------------- MODULE AppBusTrace -----------------------------
EXTENDS AppBus, AppBusTraceData, TLC

VARIABLE cursor
allVars == <<cursor, vars>>

Step(r) ==
    CASE r.op = "send_clean"    -> SendClean(r.sess)
      \* Row 3.8 (BUS-9): the walk's uncertain commit, and what the receipt told the sender.
      [] r.op = "send_uncertain" -> SendUncertain(r.sess) /\ sendLog'[Len(sendLog')].told = "uncertain"
      [] r.op = "send_uncertain_refused" -> SendUncertain(r.sess) /\ sendLog'[Len(sendLog')].told = "refused"
      [] r.op = "dispatch"      -> DispatchSet(r.sess, r.msgs)
      [] r.op = "deliver"       -> DeliverSet(r.msgs)
      [] r.op = "finish_fails"  -> FinishFailsSet(r.msgs)
      [] r.op = "give_cut"      -> GiveCutSet(r.msgs)
      [] r.op = "record_finish" -> RecordFinishSet(r.msgs)
      [] r.op = "wake_fail"     -> WakeFailSet(r.msgs)
      [] r.op = "reconcile_neg" -> ReconcileNegSet(r.msgs)
      [] r.op = "reconcile_pos" -> ReconcilePosSet(r.msgs)
      [] r.op = "mark_unknown"  -> MarkUnknownSet(r.msgs)
      [] r.op = "set_duty"      -> SetDuty(r.ai, r.duty)
      [] r.op = "human_prompt"  -> HumanPrompt(r.sess)
      [] r.op = "end_turn"      -> EndTurn(r.sess)
      [] r.op = "schedule"      -> Schedule(r.ai, r.key)
      [] r.op = "cancel_sched"  -> CancelScheduled(r.ai, r.key)
      [] r.op = "board_post"    -> BoardPost(r.note)
      [] r.op = "board_take"    -> BoardTake(r.ai, r.note)
      [] r.op = "close_tab"     -> CloseTab(r.tab)
      [] r.op = "restore_tab"   -> Restore(r.tab)
      [] r.op = "migrate_legacy" -> MigrateLegacy
      [] r.op = "crash"         -> Crash
      [] r.op = "set_aside"     -> \E m \in r.msgs : SetAside(m)
      [] r.op = "notice_aside"  -> NoticeAside
      [] r.op = "revive"        -> \E m \in r.msgs : Revive(m)
      [] OTHER                  -> FALSE

TraceInit == Init /\ cursor = 1
\* Fail stop (row 3.8): after a failed send the walk restarts the engine at once; any other step while stopped is
\* refused.
StopStep(op) ==
    CASE op \in {"send_uncertain", "send_uncertain_refused", "give_cut"} -> ~stopped /\ stopped' = TRUE
      [] op = "crash"                                     -> stopped' = FALSE
      [] OTHER                                            -> ~stopped /\ UNCHANGED stopped

TraceNext == IF cursor < Len(Trace)
    THEN /\ cursor' = cursor + 1
         /\ Step(Trace[cursor'])
         /\ StopStep(Trace[cursor'].op)
         /\ BatchStep
    ELSE UNCHANGED allVars
TraceSpec == TraceInit /\ [][TraceNext]_allVars

Matches == LET r == Trace[cursor] IN
    r.observed =>
        /\ r.msg_count = msgCount
        /\ \A m \in r.msgs : (m > 0 /\ m <= msgCount) /\ r.msg_stage = msgState[m]
        /\ r.duty_a = duty["a"]
        /\ r.duty_b = duty["b"]
        /\ r.turn_1 = turn[1]
        /\ r.turn_2 = turn[2]
        /\ r.sched_a = schedCount["a", "k1"]
        /\ r.sched_b = schedCount["b", "k1"]
        /\ (r.note # "none") => r.takers = Cardinality(boardTakers[r.note])
        /\ r.arch_3 = archived[3]
        /\ r.arch_4 = archived[4]
        /\ r.legacy_blob = legacyBlob
        /\ r.aside = Cardinality({m \in 1..MaxMsgs : msgState[m] = "set_aside"})
        /\ r.told = Cardinality(asideNotice)
=============================================================================
