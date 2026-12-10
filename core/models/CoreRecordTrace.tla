---------------------------- MODULE CoreRecordTrace ----------------------------
(***************************************************************************)
(* Trace validation: TLC checks that one run of the real core::record      *)
(* implementation, on its two slots, is a behaviour of CoreRecord.tla      *)
(* (Mode "record"): each record carries both slots as they lie on disk     *)
(* (kind and generation) and the ballast, as inspect_storage reads them.   *)
(***************************************************************************)
EXTENDS CoreRecord, CoreRecordTraceData, TLC

VARIABLE cursor
allVars == <<cursor, vars>>

Step(r) ==
    CASE r.op = "setlastgood"  -> AcquireSetLastGood(1, r.arg)
      [] r.op = "beginprob"    -> AcquireBeginProb(1, r.arg)
      [] r.op = "commitprob"   -> AcquireCommitProb(1)
      [] r.op = "rollbackprob" -> AcquireRollbackProb(1)
      [] r.op = "stepbackring" -> AcquireStepBackRing(1)
      [] r.op = "shun"         -> AcquireShun(1, r.arg)
      [] r.op = "unshun"       -> AcquireUnshun(1, r.arg)
      [] r.op = "upsertheld"   -> AcquireUpsertHeld(1, r.arg)
      [] r.op = "removeheld"   -> AcquireRemoveHeld(1, r.arg)
      [] r.op = "sethandover"  -> AcquireSetHandover(1, r.arg)
      [] r.op = "takehandover" -> AcquireTakeHandover(1)
      [] r.op = "commit"       -> WriteCommit(1)
      [] r.op = "crash"        -> WriteCrash(1)
      [] r.op = "upgrade"      -> ExternalUpgradeMinor
      [] r.op = "corrupt"      -> ExternalCorrupt
      [] r.op = "reset"        -> ResetRecord
      [] r.op = "release"      -> ReleaseBallast
      [] r.op = "start"        -> Start
      [] OTHER                 -> FALSE

TraceInit == Init /\ cursor = 1
TraceNext == IF cursor < Len(Trace)
    THEN /\ cursor' = cursor + 1
         /\ Step(Trace[cursor'])
    ELSE UNCHANGED allVars
TraceSpec == TraceInit /\ [][TraceNext]_allVars

\* H1: strictly on "corrupt" and "reset", an oversized (max_record_bytes + 1) slot reports
\* "unreadable" (io_err) before reset and is removed ("missing") by reset_storage instead of
\* zeroed in place. All other steps require exact slot-kind equality (zero widening).
SlotKindMatches(op, mk, tk) ==
    \/ mk = tk
    \/ (op = "corrupt" /\ mk = "corrupt" /\ tk = "unreadable")
    \/ (op = "reset"   /\ mk = "empty"   /\ tk = "missing")

Matches == LET r == Trace[cursor] IN
    /\ SlotKindMatches(r.op, slotA.kind, r.akind) /\ slotA.gen = r.agen
    /\ SlotKindMatches(r.op, slotB.kind, r.bkind) /\ slotB.gen = r.bgen
    /\ ballast = r.ballast
    /\ disk.state = r.state
    /\ (r.state \in {"missing", "ok"} =>
        /\ disk.minor = r.minor
        /\ disk.lastGood = r.lastGood
        /\ disk.goodRing = r.goodRing
        /\ disk.shun = r.shun
        /\ disk.probActive = r.probActive
        /\ disk.probCand = r.probCand
        /\ disk.probPrev = r.probPrev
        /\ disk.held = r.held
        /\ disk.handover = r.handover)
=============================================================================
