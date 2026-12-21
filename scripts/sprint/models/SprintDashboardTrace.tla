------------------------- MODULE SprintDashboardTrace -------------------------
EXTENDS SprintDashboard, SprintDashboardTraceData, TLC

VARIABLE cursor
allVars == <<cursor, vars>>

Step(r) ==
    CASE r.op = "activate_card"         -> ActivateCard(r.cardArg)
      [] r.op = "finish_card"           -> FinishCard(r.cardArg)
      [] r.op = "requeue_card"          -> RequeueCard(r.cardArg)
      [] r.op = "set_wait"              -> SetWorkerWait("w1", r.waitArg)
      [] r.op = "refuse_post_done_retry" -> RefusePostDoneRetry
      [] r.op = "refuse_stale_action"   -> RefuseStaleAction
      [] r.op = "render_tick"           -> RenderTick
      [] r.op = "fault_grey_wait"       -> FaultGreyWait("w1", r.waitArg)
      [] r.op = "fault_post_done_retry" -> FaultPostDoneRetry
      [] r.op = "fault_stale_action"    -> FaultStaleAction
      [] OTHER                          -> FALSE

TraceInit == Init /\ cursor = 1
TraceNext == IF cursor < Len(Trace)
    THEN /\ cursor' = cursor + 1
         /\ Step(Trace[cursor'])
    ELSE UNCHANGED allVars
TraceSpec == TraceInit /\ [][TraceNext]_allVars

Matches == LET r == Trace[cursor] IN
    /\ cardState = r.cardState
    /\ workerWait = r.workerWait
    /\ coordHeld = r.coordHeld
    /\ coordAssigned = r.coordAssigned
    /\ displayedPip = r.displayedPip
    /\ postDoneRetryAttempted = r.postDoneRetryAttempted
    /\ staleActionAccepted = r.staleActionAccepted
    /\ cardEpoch["c1"] = r.c1Epoch
=============================================================================
