----------------------------- MODULE GameFleetTrace -----------------------------
EXTENDS GameFleet, GameFleetTraceData, TLC

VARIABLE cursor
allVars == <<cursor, vars>>

Step(r) ==
    CASE r.op = "write"         -> WriteRecord(r.actor, r.kind, "m1")
      [] r.op = "refuse_write"  -> (~HasWriteGrant(r.actor, r.kind) /\ UNCHANGED vars)
      [] r.op = "approve"       -> ApproveDigest
      [] r.op = "toggle_guard"  -> ToggleGuard(r.guard_flag)
      [] r.op = "apply"         -> ApplyPlay(r.actor, r.run)
      [] r.op = "refuse_apply"  -> ((~HasPlayGrant(r.actor) \/ approvedDigest # invDigest \/ ~guardOk) /\ UNCHANGED vars)
      [] r.op = "retry"         -> (HasPlayGrant(r.actor) /\ approvedDigest = invDigest /\ guardOk /\ RetryPlay(r.run))
      [] r.op = "finish"        -> FinishPlay(r.run)
      [] r.op = "cancel"        -> CancelPlay(r.run)
      [] r.op = "set_overdue"   -> SetRentedOverdue
      [] r.op = "clear_overdue" -> ClearRentedOverdue
      [] r.op = "stutter"       -> Stutter
      [] OTHER                  -> FALSE

TraceInit == Init /\ cursor = 1
TraceNext == IF cursor < Len(Trace)
    THEN /\ cursor' = cursor + 1
         /\ Step(Trace[cursor'])
    ELSE UNCHANGED allVars
TraceSpec == TraceInit /\ [][TraceNext]_allVars

Matches == LET r == Trace[cursor] IN
    r.observed =>
        /\ r.obs_rev = rev
        /\ r.obs_hist = historyCount
        /\ r.obs_mach = records["machine", "m1"]
        /\ r.obs_rent = records["rented", "m1"]
        /\ r.obs_app = (approvedDigest = invDigest)
        /\ r.obs_guard = guardOk
        /\ r.obs_unauth = unauthWrites
        /\ r.obs_exec = runExecCount["r1"]
        /\ r.obs_run = runState["r1"]
        /\ r.obs_unapp = unapprovedApplies
        /\ r.obs_nap = nonAdminPlays
        /\ r.obs_ov = rentedOverdue
        /\ r.obs_ovrep = overdueReported
=============================================================================
