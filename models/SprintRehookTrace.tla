-------------------------- MODULE SprintRehookTrace --------------------------
(***************************************************************************)
(* Trace validation: TLC checks that a run of the sprint helper's own code *)
(* (tools/sprint/main.go call, its record in tools/sprint/hooks.go), driven *)
(* by tools/sprint/walk_test.go over a fake nova-sprint, is a behaviour of  *)
(* SprintRehook.tla. The walk writes SprintRehookTraceData.tla: TraceSteps  *)
(* and Trace, the state after each event. record is read from the helper's *)
(* file after each call; ran is whether the helper ran a hook.              *)
(*                                                                         *)
(* Each record after the first must be one step of SprintRehook's Next     *)
(* from the one before. Deadlock checking stays on: a step the spec cannot *)
(* take (a hook run for a read, or for an AI with no hook of its own, or a *)
(* record the AI did not make) is a deadlock.                              *)
(***************************************************************************)
EXTENDS Integers, Sequences, TLC, SprintRehookTraceData

VARIABLES sprint, fresh, record, own, last, n, l

R == INSTANCE SprintRehook WITH MaxSteps <- TraceSteps

traceVars == <<sprint, fresh, record, own, last, n, l>>

Is(k) ==
    LET s == Trace[k] IN
    /\ sprint = s.sprint /\ fresh = s.fresh /\ record = s.record /\ own = s.own /\ last = s.last /\ n = s.n

TraceMatches == Is(l)

Becomes(k) ==
    LET s == Trace[k] IN
    /\ sprint' = s.sprint /\ fresh' = s.fresh /\ record' = s.record /\ own' = s.own /\ last' = s.last /\ n' = s.n

TraceInit == l = 1 /\ R!Init /\ Is(1)

TraceNext ==
    /\ l < Len(Trace)
    /\ l' = l + 1
    /\ R!Next
    /\ Becomes(l + 1)

\* the end of the trace: stutter, so that a trace read to its end is no deadlock
Done == l = Len(Trace) /\ UNCHANGED traceVars

TraceSpec == TraceInit /\ [][TraceNext \/ Done]_traceVars

TypeOK == R!TypeOK
RehookOnlyOwn == R!RehookOnlyOwn
ReadNeverHooks == R!ReadNeverHooks
NoWorkerForCoordinatorVerb == R!NoWorkerForCoordinatorVerb
RehooksItsOwn == R!RehooksItsOwn
RecordIsOwn == R!RecordIsOwn
=============================================================================
