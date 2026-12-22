------------------------- MODULE AppUpgradeDrainTrace -------------------------
(***************************************************************************)
(* Trace validation: TLC checks that a trace of the C++ upgrade drain      *)
(* (app/drivers/upgrade_drain.h: UpgradeDrain::ask over the real           *)
(* DriverSessionManager, upgrade_work and stop_idle_for_upgrade) is a      *)
(* behaviour of AppUpgradeDrain.tla. The trace is written by               *)
(* app/drivers/tests/upgrade_drain_walk.cpp as AppUpgradeDrainTraceData.   *)
(* Each record names the step and the code's state after it; TraceMatches *)
(* requires the spec's to equal the code's, and a step the spec cannot     *)
(* take is a deadlock. The model's invariants are checked on the trace.    *)
(*                                                                         *)
(* The seam: the fake process host (which driver a line goes to; a stop's  *)
(* exit) and the clock, which is the walk's, in ticks of a second.         *)
(***************************************************************************)
EXTENDS Naturals, Sequences, TLC, AppUpgradeDrainTraceData

VARIABLES clock, alive, work, live, down, owed, deadline, verdict, cut, idleWait, lateWait, earlyStop, i

M == INSTANCE AppUpgradeDrain WITH Sessions <- TraceSessions, MaxTime <- TraceMaxTime, Limit <- TraceLimit,
                                   Fault <- "none"

ASSUME Len(Trace) >= 1

Step(r) ==
    CASE r.op = "prompt"   -> M!Prompt(r.s)
      [] r.op = "end"      -> M!EndTurn(r.s, FALSE)
      [] r.op = "endagent" -> M!EndTurn(r.s, TRUE)
      [] r.op = "agentend" -> M!AgentEnds(r.s)
      [] r.op = "tick"     -> M!Tick
      [] r.op = "ask"      -> M!Ask
      [] OTHER             -> FALSE

\* The code's state after record i - 1 (none before the first).
TraceMatches ==
    i > 1 => LET r == Trace[i - 1] IN
             /\ alive = r.alive /\ work = r.work /\ live = r.live /\ down = r.down /\ owed = r.owed
             /\ deadline = r.deadline /\ verdict = r.verdict

traceVars == <<clock, alive, work, live, down, owed, deadline, verdict, cut, idleWait, lateWait, earlyStop, i>>

TraceInit == M!Init /\ i = 1

TraceNext == i <= Len(Trace) /\ Step(Trace[i]) /\ i' = i + 1

\* the end of the trace: stutter, so that a trace read to its end is no deadlock
Done == i = Len(Trace) + 1 /\ UNCHANGED traceVars

TraceSpec == TraceInit /\ [][TraceNext \/ Done]_traceVars

TypeOK == M!TypeOK
NeverCutsWork == M!NeverCutsWork
WaitsOnlyForWork == M!WaitsOnlyForWork
WithdrawnAtDeadline == M!WithdrawnAtDeadline
StopsOnlyAtQuietPoint == M!StopsOnlyAtQuietPoint
QuietStop == M!QuietStop
HandoverClean == M!HandoverClean
WorkHasDriver == M!WorkHasDriver
=============================================================================
