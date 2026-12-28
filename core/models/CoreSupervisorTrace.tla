------------------------- MODULE CoreSupervisorTrace -------------------------
(***************************************************************************)
(* Trace validation: TLC checks that one run of the real C++ Supervisor    *)
(* and FileRecordStore (core/supervisor/), run by the real Daemon           *)
(* (core/supervisor/daemon.h), is a valid behaviour of CoreSupervisor.tla   *)
(* (Mode "supervisor"): the daemon's good mark is a step of its own.       *)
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
      [] r.op = "promote_retry"           -> PromoteSaveFails
      [] r.op = "cand_crash_probation"    -> CandCrashProbation
      [] r.op = "cand_hb_stall"           -> CandHbStall
      [] r.op = "probation_hb_timeout"    -> ProbationHbTimeout
      [] r.op = "frame_rollback"          -> IF phase = "restarting" /\ lgCrashes = 0
                                             THEN UNCHANGED vars ELSE FrameRollback
      [] r.op = "lg_idle_crash"           -> LastGoodIdleCrash
      [] r.op = "lg_crash"                -> IF r.app # lastGood
                                             THEN UNCHANGED vars ELSE RunningLgCrash
      [] r.op = "lg_restart_ready"        -> RestartLgReady
      [] r.op = "lg_restart_present"      -> FrameRestartPresent
      [] r.op = "lg_restart_fail"         -> IF r.app # lastGood
                                             THEN UNCHANGED vars ELSE RestartLgFail
      [] r.op = "ring_step_back"          -> IF phase = "rollbackpending"
                                             THEN FrameRollback
                                             ELSE /\ StepBackOrRescue(shun, failed, "none", presentedSurface)
                                                  /\ lgAlive' = FALSE
                                                  /\ UNCHANGED <<placedMem, placedDisk, placedSigned, promoted, probation,
                                                                 cand, candCompat, candHello, candSelfCheck, candReady,
                                                                 candHasSurface, candAlive, liveCands, candHbOk, probReady,
                                                                 swapFromRunning, connUp, heldAlive, diskFull, ballast,
                                                                 enospcBricked, recordUnreadable, clobberedUnreadable, crashes,
                                                                 daemon, marked, shell, markDropped, keyReplaced, staleManifestKept, fromRefused>>
      [] r.op = "cand_refused"            -> CandRefused /\ phase' = r.phase
      [] r.op = "lg_refused"              -> RestartLgRefused
      [] r.op = "lg_retry"                -> RetryRefused
      [] r.op = "power_loss"              -> PowerLoss
      [] r.op = "daemon_mark"             -> DaemonMark
      [] r.op = "daemon_lock_retry"       -> r.flag /\ DaemonLockTransient
      [] r.op = "daemon_mark_retry"       -> DaemonMarkError
      [] r.op = "daemon_devnull_ignored"  -> r.flag /\ DaemonDevNullStdin
      [] r.op = "shell_start"             -> ShellStart
      [] r.op = "shell_end"               -> ShellEnd
      [] OTHER                            -> FALSE

TraceInit == Init /\ cursor = 1
TraceNext == IF cursor < Len(Trace)
    THEN /\ cursor' = cursor + 1
         /\ Step(Trace[cursor'])
         /\ RescueShownNext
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
    /\ marked = r.marked
    /\ shell = r.shell
    /\ daemon = "up"
=============================================================================
