---------------------------- MODULE MergeTrace -----------------------------
(***************************************************************************)
(* Trace validation: TLC checks that a trace of the real merge state      *)
(* machine (src/sync/merge.h Run) is a behaviour of Merge.tla. The trace  *)
(* is written by tests/sync/merge_walk.cpp (a seeded random walk: the     *)
(* person types /merge or /close all; sessions' turns end and begin again; the hub      *)
(* ticks; the summary pass answers or fails; the merge fails; the server  *)
(* restarts) as MergeTraceData.tla beside this module. Each record names  *)
(* the step and the machine after it: its phase, the sessions busy (the   *)
(* walk's, which Run is asked about) and archived (Run's), the passes     *)
(* started, and whether the merged session was opened. TraceMatches holds *)
(* on every state, and the model's invariants are checked on the trace.   *)
(***************************************************************************)
EXTENDS Naturals, Sequences, TLC, MergeTraceData

VARIABLES fresh, phase, busy, archived, passes, opened, begins, restarts, i

Q == INSTANCE Merge WITH N <- TraceN, MaxBegins <- TraceBegins, MaxRestarts <- TraceRestarts, Fault <- "none"

ASSUME Len(Trace) >= 1

Step(r) ==
    CASE r.op = "start"    -> Q!Start
      [] r.op = "end"      -> Q!End(r.s)
      [] r.op = "begin"    -> Q!Begin(r.s)
      [] r.op = "tick"     -> Q!Tick
      [] r.op = "opened"   -> Q!Opened
      [] r.op = "fail"     -> Q!Fail
      [] r.op = "restart"  -> Q!Restart
      [] OTHER             -> FALSE

\* The model's merge is the code's in record r.
Is(r) == /\ phase = r.phase /\ busy = r.busy /\ archived = r.archived /\ passes = r.passes /\ opened = r.opened

TraceMatches == i > 1 => Is(Trace[i - 1])

traceVars == <<fresh, phase, busy, archived, passes, opened, begins, restarts, i>>

TraceInit == Q!Init /\ fresh = TraceFresh /\ busy = TraceBusy /\ i = 1

Becomes(r) == /\ phase' = r.phase /\ busy' = r.busy /\ archived' = r.archived /\ passes' = r.passes
              /\ opened' = r.opened

TraceNext == i <= Len(Trace) /\ Step(Trace[i]) /\ Becomes(Trace[i]) /\ i' = i + 1

\* the end of the trace: stutter, so that a trace read to its end is no deadlock
Done == i = Len(Trace) + 1 /\ UNCHANGED traceVars

TraceSpec == TraceInit /\ [][TraceNext \/ Done]_traceVars

TypeOK == Q!TypeOK
NothingKilled == Q!NothingKilled
CompactAfterAll == Q!CompactAfterAll
OnePass == Q!OnePass
NoPassForCloseAll == Q!NoPassForCloseAll
OpenedOnlyDone == Q!OpenedOnlyDone
FailedRestored == Q!FailedRestored
=============================================================================
