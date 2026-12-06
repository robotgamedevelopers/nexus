------------------------- MODULE CoreSupervisorTrace -------------------------
(***************************************************************************)
(* Trace validation: TLC checks that one run of the real C++ Supervisor    *)
(* and FileRecordStore (core/supervisor/) is a valid behaviour of          *)
(* CoreSupervisor.tla (Mode "supervisor").                                 *)
(***************************************************************************)
EXTENDS CoreSupervisor, CoreSupervisorTraceData, TLC

VARIABLE cursor
allVars == <<cursor, vars>>

Step(r) ==
    CASE r.op = "place"                   -> Place(r.app)
      [] r.op = "start_swap"              -> StartSwap(r.app)
      [] r.op = "cand_hello"              -> IF r.flag THEN CandHelloPass ELSE CandHelloReject
      [] r.op = "cand_self_check"         -> IF r.flag THEN CandSelfCheckPass ELSE CandSelfCheckFail
      [] r.op = "cand_ready"              -> CandBecomeReady
      [] r.op = "cand_surface"            -> CandRenderSurface
      [] r.op = "cand_crash_check"        -> CandCrashAtCheck
      [] r.op = "check_timeout"           -> TimeoutAtCheck
      [] r.op = "finish_check"            -> FinishCheck
      [] r.op = "cand_crash_before_switch"-> CandCrashBeforeSwitch
      [] r.op = "frame_switch"            -> FrameSwitch
      [] r.op = "probation_advance"       -> ProbationAdvance
      [] r.op = "promote"                 -> Promote
      [] r.op = "cand_crash_probation"    -> CandCrashProbation
      [] r.op = "cand_hb_stall"           -> CandHbStall
      [] r.op = "probation_hb_timeout"    -> ProbationHbTimeout
      [] r.op = "frame_rollback"          -> FrameRollback
      [] r.op = "lg_idle_crash"           -> LastGoodIdleCrash
      [] r.op = "lg_crash"                -> RunningLgCrash
      [] r.op = "lg_restart_ready"        -> RestartLgReady
      [] r.op = "lg_restart_present"      -> FrameRestartPresent
      [] r.op = "lg_restart_fail"         -> RestartLgFail
      [] r.op = "power_loss"              -> PowerLoss
      [] OTHER                            -> FALSE

TraceInit == Init /\ cursor = 1
TraceNext == IF cursor < Len(Trace)
    THEN /\ cursor' = cursor + 1
         /\ Step(Trace[cursor'])
    ELSE UNCHANGED allVars
TraceSpec == TraceInit /\ [][TraceNext]_allVars

Matches == LET r == Trace[cursor] IN
    /\ placedDisk = r.placed
    /\ lastGood = r.lastGood
    /\ probation = r.probation
    /\ shun = r.shun
    /\ phase = r.phase
    /\ active = r.active
    /\ presentedSurface = r.presented
    /\ cand = r.cand
    /\ lgCrashes = r.lgCrashes
    /\ connUp = r.connUp
    /\ heldAlive = r.heldAlive
=============================================================================
