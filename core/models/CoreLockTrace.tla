---------------------------- MODULE CoreLockTrace ----------------------------
(***************************************************************************)
(* Trace validation: TLC checks that one run of the real Lock is a          *)
(* behaviour of CoreLock.tla (Mode "flock"). core/tests/lock_walk.cpp       *)
(* drives three Locks on one path in a seeded walk (try_acquire, release,   *)
(* and a death as abandon_for_test then a fresh Lock) and writes            *)
(* CoreLockTraceData.tla: Trace[1] the start, then one record per action,   *)
(* a try_acquire as two (open, then flock with its outcome), each with      *)
(* what every Lock said after it (held()). Each record takes the action it  *)
(* names; Matches requires the spec's belief to be the code's.              *)
(* What the trace does not reach: the walk spawns no child, so a lock     *)
(* never inherited is checked by the model and by core_process_test        *)
(* (lock_across_processes), not by this trace.                             *)
(***************************************************************************)
EXTENDS CoreLock, CoreLockTraceData, TLC

VARIABLE cursor
allVars == <<cursor, vars>>

Step(r) ==
    CASE r.op = "open"    -> Open(r.p)
      [] r.op = "flock"   -> Flock(r.p)
      [] r.op = "release" -> Release(r.p)
      [] r.op = "crash"   -> Crash(r.p)
      [] r.op = "restart" -> Restart(r.p)
      [] OTHER            -> FALSE

TraceInit == Init /\ cursor = 1
TraceNext == IF cursor < Len(Trace)
    THEN /\ cursor' = cursor + 1
         /\ Step(Trace[cursor'])
    ELSE UNCHANGED allVars
TraceSpec == TraceInit /\ [][TraceNext]_allVars

Matches == believes = Trace[cursor].held
=============================================================================
