----------------------------- MODULE AppJobsTrace -----------------------------
EXTENDS AppJobs, AppJobsTraceData, TLC

VARIABLE cursor, lastAudit
allVars == <<cursor, lastAudit, vars>>

Step(r) ==
    CASE r.op = "spawn"        -> SpawnJob(TRUE)
      [] r.op = "spawn_unwall" -> SpawnJob(FALSE)
      [] r.op = "job_exit"     -> JobExit
      [] r.op = "job_retire"   -> RetireJob
      [] r.op = "notice_write" -> NoticeWrite
      [] r.op = "notice_pipe"  -> NoticePipe
      [] r.op = "notice_conf"  -> NoticeConfirm
      [] r.op = "notice_rel"   -> NoticeRelease
      [] r.op = "stop_crash"   -> EngineStopCrash
      [] r.op = "start"        -> EngineStart
      [] r.op = "post_timer"   -> PostTimer(r.t, r.k)
      [] r.op = "deliver_timer"-> DeliverTimer(r.t)
      [] r.op = "cancel_timer" -> CancelTimer(r.t)
      [] r.op = "res_acq"      -> ReserveAcquire(r.o, r.n)
      [] r.op = "res_excl"     -> ReserveAcquireExcl(r.o)
      [] r.op = "res_rel"      -> ReserveRelease(r.o)
      [] r.op = "own_decl"     -> OwnDeclare
      [] r.op = "own_rel"      -> OwnRelease
      [] r.op = "tick"         -> Tick
      [] r.op = "hk_symlink"   -> HousekeepStep(TRUE)
      [] OTHER                 -> FALSE

TraceInit == Init /\ cursor = 1 /\ lastAudit = 0
TraceNext == IF cursor < Len(Trace)
    THEN /\ cursor' = cursor + 1
         /\ lastAudit' = Trace[cursor].auditLen
         /\ Step(Trace[cursor'])
    ELSE UNCHANGED allVars
TraceSpec == TraceInit /\ [][TraceNext]_allVars

Matches == LET r == Trace[cursor] IN
    /\ up = r.up
    /\ jobState = r.jobState
    /\ endedOwed = r.endedOwed
    /\ timerDue = r.timerDue
    /\ resHeld = r.resHeld
    /\ resExcl = r.resExcl
    /\ resSaid = r.resSaid
    /\ ownActive = r.ownActive
    /\ r.auditLen >= lastAudit
=============================================================================
