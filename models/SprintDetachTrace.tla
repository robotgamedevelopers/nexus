-------------------------- MODULE SprintDetachTrace --------------------------
(***************************************************************************)
(* Trace validation: TLC checks that a run of the sprint helper's own code *)
(* for up (tools/sprint/detach.go runDetached and report, through call),   *)
(* driven by tools/sprint/walk_detach_test.go with runs that end or whose  *)
(* runners are ended when the walk says, is a behaviour of                 *)
(* SprintDetach.tla. run is read off the run's files after each step; the  *)
(* rest off the calls' answers. A step the spec cannot take is a deadlock. *)
(***************************************************************************)
EXTENDS Integers, Sequences, TLC, SprintDetachTraceData

VARIABLES run, open, ends, told, last, n, l

R == INSTANCE SprintDetach WITH MaxSteps <- TraceSteps

traceVars == <<run, open, ends, told, last, n, l>>

Is(k) ==
    LET s == Trace[k] IN
    /\ run = s.run /\ open = s.open /\ ends = s.ends /\ told = s.told /\ last = s.last /\ n = s.n

TraceMatches == Is(l)

Becomes(k) ==
    LET s == Trace[k] IN
    /\ run' = s.run /\ open' = s.open /\ ends' = s.ends /\ told' = s.told /\ last' = s.last /\ n' = s.n

TraceInit == l = 1 /\ R!Init /\ Is(1)

TraceNext == l < Len(Trace) /\ l' = l + 1 /\ R!Next /\ Becomes(l + 1)

Done == l = Len(Trace) /\ UNCHANGED traceVars

TraceSpec == TraceInit /\ [][TraceNext \/ Done]_traceVars

TypeOK == R!TypeOK
OneRunAtATime == R!OneRunAtATime
EachEndToldOnce == R!EachEndToldOnce
ToldWhenItEnds == R!ToldWhenItEnds
=============================================================================
