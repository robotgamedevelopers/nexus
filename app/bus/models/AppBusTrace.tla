----------------------------- MODULE AppBusTrace -----------------------------
EXTENDS AppBus, AppBusTraceData, TLC

VARIABLE cursor
allVars == <<cursor, vars>>

DispatchBlockedOff(s, M) ==
    /\ duty[Owner[s]] = "off"
    /\ M # {}
    /\ M \subseteq 1..msgCount
    /\ \A m \in M : msgTo[m] = s /\ msgState[m] = "held"
    /\ UNCHANGED vars

DispatchBlockedAvail(s, M) ==
    /\ duty[Owner[s]] = "available"
    /\ turn[s] = TRUE
    /\ M # {}
    /\ M \subseteq 1..msgCount
    /\ \A m \in M : msgTo[m] = s /\ msgState[m] \in {"queued", "wake_failed"}
    /\ UNCHANGED vars

LeaseExpireSet(M) ==
    /\ M # {}
    /\ M \subseteq 1..msgCount
    /\ \A m \in M : msgState[m] = "pending"
    /\ msgState' = [m \in 1..MaxMsgs |-> IF m \in M THEN "queued" ELSE msgState[m]]
    /\ UNCHANGED tabVars
    /\ UNCHANGED <<duty, turn, crashes, msgCount, msgTo, msgFrom, msgClean, msgTurns, schedCount, boardOpen,
                 boardChecked, boardTakers, midTurnDeliveredAvail, deliveredWhileOff>>

Step(r) ==
    CASE r.op = "send_clean"    -> SendCleanFrom(r.from, r.sess)
      [] r.op = "dispatch"      -> DispatchSet(r.sess, r.msgs)
      [] r.op = "dispatch_off"  -> DispatchBlockedOff(r.sess, r.msgs)
      [] r.op = "dispatch_avail_midturn" -> DispatchBlockedAvail(r.sess, r.msgs)
      [] r.op = "lease_expire"  -> LeaseExpireSet(r.msgs)
      [] r.op = "deliver"       -> DeliverSet(r.msgs)
      [] r.op = "wake_fail"     -> WakeFailSet(r.msgs)
      [] r.op = "reconcile_neg" -> ReconcileNegSet(r.msgs)
      [] r.op = "mark_unknown"  -> MarkUnknownSet(r.msgs)
      [] r.op = "driver_exit_neg" -> DriverExitSet(r.sess, r.msgs, r.queued, "queued")
      [] r.op = "driver_exit_pos" -> DriverExitSet(r.sess, r.msgs, r.queued, "delivered")
      [] r.op = "driver_exit_unknown" -> DriverExitSet(r.sess, r.msgs, r.queued, "unknown")
      [] r.op = "set_duty"      -> SetDuty(r.ai, r.duty)
      [] r.op = "human_prompt"  -> HumanPrompt(r.sess)
      [] r.op = "end_turn"      -> EndTurn(r.sess)
      [] r.op = "schedule"      -> Schedule(r.ai, r.key)
      [] r.op = "cancel_sched"  -> CancelScheduled(r.ai, r.key)
      [] r.op = "board_post"    -> BoardPost(r.note)
      [] r.op = "board_take"    -> BoardTake(r.ai, r.note)
      [] r.op = "close_tab"     -> CloseTab(r.tab)
      [] r.op = "migrate_legacy" -> MigrateLegacy
      [] r.op = "crash"         -> Crash
      [] OTHER                  -> FALSE

TraceInit == Init /\ cursor = 1
TraceNext == IF cursor < Len(Trace)
    THEN /\ cursor' = cursor + 1
         /\ Step(Trace[cursor'])
    ELSE UNCHANGED allVars
TraceSpec == TraceInit /\ [][TraceNext]_allVars

Matches == LET r == Trace[cursor] IN
    r.observed =>
        /\ r.msg_count = msgCount
        /\ \A m \in r.msgs : (m > 0 /\ m <= msgCount) /\ r.msg_stage = msgState[m]
        /\ \A q \in r.queued : (q > 0 /\ q <= msgCount) /\ msgState[q] = "queued"
        /\ (r.op = "send_clean") => \A m \in r.msgs : msgFrom[m] = r.from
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
=============================================================================
