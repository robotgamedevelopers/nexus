----------------------------- MODULE CoreHeldTrace -----------------------------
(***************************************************************************)
(* Trace validation: TLC checks that one run of core/held (Manager and     *)
(* install origin guard) is a behaviour of CoreHeld.tla (Mode "held").     *)
(* core/tests/held_walk.cpp drives real processes, local_pair channels,    *)
(* send_handle/recv_handle descriptor lending, app swaps/disconnects,      *)
(* simulated core restarts over a persisted HeldTable, stop/reap, retire,  *)
(* and core install origin checks across slots {1, 2, 3}.                  *)
(***************************************************************************)
EXTENDS CoreHeld, CoreHeldTraceData, TLC

VARIABLE cursor
allVars == <<cursor, vars>>

Step(r) ==
    CASE r.op = "app_begin"      -> AppBegin
      [] r.op = "app_disconnect" -> AppDisconnect
      [] r.op = "spawn"          -> Spawn(r.c)
      [] r.op = "child_exit"     -> ChildExit(r.c)
      [] r.op = "poll_alive"     -> PollAlive(r.c)
      [] r.op = "poll_exited"    -> PollExited(r.c)
      [] r.op = "lend"           -> Lend(r.c)
      [] r.op = "lend_refused"   -> LendRefused(r.c)
      [] r.op = "reclaim"        -> Reclaim(r.c)
      [] r.op = "stop"           -> Stop(r.c)
      [] r.op = "stop_refused"   -> StopRefused(r.c)
      [] r.op = "retire"         -> Retire(r.c)
      [] r.op = "restart"        -> CoreRestart
      [] r.op = "reconcile"      -> Reconcile(r.c)
      [] r.op = "install_out"    -> CoreInstallOutside
      [] r.op = "install_held"   -> CoreInstallFromHeld(r.c)
      [] r.op = "pid_reused"     -> PidReused(r.c)
      [] r.op = "kill_reaped"    -> KillReaped(r.c)
      [] OTHER                   -> FALSE

TraceInit == Init /\ cursor = 1
TraceNext == IF cursor < Len(Trace)
    THEN /\ cursor' = cursor + 1
         /\ Step(Trace[cursor'])
    ELSE UNCHANGED allVars
TraceSpec == TraceInit /\ [][TraceNext]_allVars

Matches == LET r == Trace[cursor] IN
    /\ coreEpoch = r.coreEpoch
    /\ appEpoch = r.appEpoch
    /\ appConnected = r.appConnected
    /\ procState = r.procState
    /\ exitStatus = r.exitStatus
    /\ exitDelivered = r.exitDelivered
    /\ coreHandles = r.coreHandles
    /\ lentEpoch = r.lentEpoch
=============================================================================
