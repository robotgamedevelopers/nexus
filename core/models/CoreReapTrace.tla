---------------------------- MODULE CoreReapTrace ----------------------------
(***************************************************************************)
(* Trace validation: TLC checks that one run of the real Process is a      *)
(* behaviour of CoreReap.tla (Mode "core"). core/tests/reap_walk.cpp       *)
(* spawns copies of itself into three slots in a seeded walk (each reads   *)
(* its input until closed, then exits with a code of its own), closes      *)
(* their input, polls, waits, kills their groups, asks for a kill after    *)
(* the reap (refused) and drops them, and writes CoreReapTraceData.tla:    *)
(* Trace[1] the start, then one record per action with what the code saw  *)
(* (a reap's status: "exit" for the child's own code, "killed" for the     *)
(* group's kill) and every slot's state after it.                          *)
(* What the trace does not reach: no walk child leaves its group, so      *)
(* NoHang holds here trivially; core_process_test (left_group) runs that   *)
(* case on the code. The faulty walk writes a kill after the reap as done  *)
(* without sending one (the id may be a stranger's by then): it shows the  *)
(* check rejects such a trace, not that the code refuses (the walk checks  *)
(* that the code's refusal is closed on every such step).                  *)
(***************************************************************************)
EXTENDS CoreReap, CoreReapTraceData, TLC

VARIABLES cursor, traceOk
allVars == <<cursor, traceOk, vars>>

Step(r) ==
    CASE r.op = "spawn"   -> Spawn(r.c)
      [] r.op = "end"     -> End(r.c)
      [] r.op = "kill"    -> KillGroup(r.c)
      [] r.op = "refused" -> Refused(r.c)
      [] r.op = "running" -> PollRunning(r.c)
      [] r.op = "reap"    -> Reap(r.c, r.status)
      [] r.op = "drop"    -> Drop(r.c)
      [] OTHER            -> FALSE

TraceInit == Init /\ cursor = 1 /\ traceOk = TRUE
TraceNext == IF cursor < Len(Trace)
    THEN LET r == Trace[cursor + 1] IN
         /\ cursor' = cursor + 1
         /\ IF ENABLED Step(r)
            THEN /\ Step(r)
                 /\ traceOk' = traceOk
            ELSE /\ UNCHANGED vars
                 /\ traceOk' = FALSE
    ELSE UNCHANGED allVars
TraceSpec == TraceInit /\ [][TraceNext]_allVars

Matches == traceOk /\ state = Trace[cursor].state
=============================================================================
