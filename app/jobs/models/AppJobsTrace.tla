----------------------------- MODULE AppJobsTrace -----------------------------
EXTENDS AppJobs, AppJobsTraceData, TLC

VARIABLE cursor, lastAudit
allVars == <<cursor, lastAudit, vars, commitVars>>

Step(r) ==
    CASE r.op = "spawn"        -> SpawnJob(TRUE)
      [] r.op = "spawn_unwall" -> SpawnJob(FALSE)
      [] r.op = "job_exit"     -> JobExit
      [] r.op = "job_retire"   -> RetireJob
      [] r.op = "notice_write" -> NoticeWrite
      [] r.op = "notice_pipe"  -> NoticePipe
      [] r.op = "notice_conf"  -> NoticeConfirm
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

\* The walk's refused commits (row 3.8): the job row's terminal write, or the ended-work line's after it.
FailOps == {"fail_stop_row", "fail_stop_line"}
\* At "line" the model lets the held exit be kept or retired (with or without an ended-work tracker on the manager); the
\* walk's record says which the code did.
FailStep(r) == FailStop(IF r.op = "fail_stop_row" THEN "row" ELSE "line") /\ exitRetired' = r.exitRetired

TraceInit == Init /\ cursor = 1 /\ lastAudit = 0
TraceNext == IF cursor < Len(Trace)
    THEN /\ cursor' = cursor + 1
         /\ lastAudit' = Trace[cursor].auditLen
         /\ IF Trace[cursor'].op \in FailOps
            THEN FailStep(Trace[cursor'])
            ELSE storeOk /\ Step(Trace[cursor']) /\ Track
    ELSE UNCHANGED allVars
TraceSpec == TraceInit /\ [][TraceNext]_allVars

Matches == LET r == Trace[cursor] IN
    /\ up = r.up
    /\ jobState = r.jobState
    /\ endedOwed = r.endedOwed
    /\ endedMem = r.endedMem
    /\ storeOk = r.storeOk
    \* The job, read from the code: its row in memory, its row in the store, its held exit.
    /\ jobState \in {"running", "ended"} =>
          /\ r.memEnded = (jobState = "ended")
          /\ r.durEnded = durEnded
          /\ r.exitRetired = exitRetired
    /\ timerDue = r.timerDue
    /\ resHeld = r.resHeld
    /\ resExcl = r.resExcl
    /\ resSaid = r.resSaid
    /\ ownActive = r.ownActive
    /\ r.auditLen >= lastAudit
=============================================================================
