---------------------------- MODULE LiveSwapTrace ----------------------------
(***************************************************************************)
(* Trace validation: TLC checks that one randomized run of the real C++    *)
(* LiveSwap + Supervisor (core/tests/live_swap_walk.cpp) is a valid        *)
(* behaviour of LiveSwap.tla in "caller" mode. Every state field in        *)
(* Matches is read directly from Supervisor::snapshot(), record().shun,    *)
(* and LiveSwap getters.                                                   *)
(***************************************************************************)
EXTENDS LiveSwap, LiveSwapTraceData, TLC

VARIABLE cursor
allVars == <<cursor, vars>>

Step(r) ==
    CASE r.op = "begin_ok"               -> BeginOk(r.arg)
      [] r.op = "begin_refused"          -> BeginRefused(r.arg)
      [] r.op = "begin_busy"             -> BeginBusy(r.arg)
      [] r.op = "check_pass"             -> CheckPass
      [] r.op = "frame_switch"           -> FrameSwitch
      [] r.op = "probation_hold"         -> ProbationHold
      [] r.op = "promote"                -> Promote
      [] r.op = "sup_promote_unobserved" -> SupPromoteUnobserved
      [] r.op = "abort_stale"            -> AbortStale
      [] r.op = "cand_crash_check"       -> CandCrashCheck
      [] r.op = "cand_crash_probation"   -> CandCrashProbation
      [] r.op = "lg_idle_crash"          -> LgIdleCrash
      [] r.op = "abort"                  -> Abort
      [] r.op = "frame_rollback"         -> FrameRollback
      [] r.op = "frame_rollback_restart" -> FrameRollbackRestart
      [] r.op = "frame_rollback_rescue"  -> FrameRollbackRescue
      [] r.op = "restart_lg_succeed"     -> RestartLgSucceed
      [] r.op = "restart_lg_fail"        -> RestartLgFail
      [] r.op = "restart_mid_swap"       -> RestartMidSwap
      [] OTHER                           -> FALSE

TraceInit == Init /\ cursor = 1
TraceNext == IF cursor < Len(Trace)
    THEN /\ cursor' = cursor + 1
         /\ Step(Trace[cursor'])
    ELSE UNCHANGED allVars
TraceSpec == TraceInit /\ [][TraceNext]_allVars

Matches == LET r == Trace[cursor] IN
    /\ phase = r.phase
    /\ lastGood = r.lastGood
    /\ supCand = r.supCand
    /\ shun = r.shun
    /\ lgAlive = r.lgAlive
    /\ open = r.open
    /\ outcome = r.outcome
    /\ lkg = r.lkg
    /\ candidate = r.candidate

=============================================================================
