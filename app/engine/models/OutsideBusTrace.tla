-------------------------- MODULE OutsideBusTrace --------------------------
(***************************************************************************)
(* Trace validation: TLC checks that a run of app/engine/outside_bus.h,   *)
(* driven for real by app/tests/outside_bus_walk.cpp, is a behaviour of   *)
(* OutsideBus.tla. The walk runs the real OutsideBus (with the real       *)
(* bridge, hooks and grants in it) over a fake runner and a fake bus that *)
(* may refuse a commit, plays the outside bus and the registry, and after *)
(* each step writes the code's own state: the hook as the runner was told *)
(* of it, the delivery waiting, the roster's counters, the answers given  *)
(* and released(). Each record after the first must be one step of        *)
(* OutsideBus's Next from the one before; a step the spec cannot take is  *)
(* a deadlock.                                                             *)
(***************************************************************************)
EXTENDS Integers, Sequences, TLC, OutsideBusTraceData

VARIABLES hook, refused, wire, head, away, addr, started, done, fl, dId, dReq, applied, kept, last, at, send, release,
          over, l

R == INSTANCE OutsideBus WITH MaxMsg <- TraceMax, MaxQueries <- TraceMax, Mode <- "ok"

traceVars == <<hook, refused, wire, head, away, addr, started, done, fl, dId, dReq, applied, kept, last, at, send,
               release, over, l>>

Is(k) ==
    LET s == Trace[k] IN
    /\ hook = s.hook /\ refused = s.refused /\ wire = s.wire /\ head = s.head /\ away = s.away
    /\ addr = s.addr /\ started = s.started /\ done = s.done /\ fl = s.fl /\ dId = s.dId
    /\ dReq = s.dReq /\ applied = s.applied /\ kept = s.kept /\ last = s.last /\ at = s.at
    /\ send = s.send /\ release = s.release /\ over = s.over

TraceMatches == Is(l)

Becomes(k) ==
    LET s == Trace[k] IN
    /\ hook' = s.hook /\ refused' = s.refused /\ wire' = s.wire /\ head' = s.head /\ away' = s.away
    /\ addr' = s.addr /\ started' = s.started /\ done' = s.done /\ fl' = s.fl /\ dId' = s.dId
    /\ dReq' = s.dReq /\ applied' = s.applied /\ kept' = s.kept /\ last' = s.last /\ at' = s.at
    /\ send' = s.send /\ release' = s.release /\ over' = s.over

TraceInit == l = 1 /\ R!Init /\ Is(1)

TraceNext ==
    /\ l < Len(Trace)
    /\ l' = l + 1
    /\ R!Next
    /\ Becomes(l + 1)

\* The end of the trace: stutter, so that a trace read to its end is no deadlock.
Done == l = Len(Trace) /\ UNCHANGED traceVars

TraceSpec == TraceInit /\ [][TraceNext \/ Done]_traceVars

TypeOK == R!TypeOK
OnlyAIs == R!OnlyAIs
Proper == R!Proper
NothingLost == R!NothingLost
OverMeansEnded == R!OverMeansEnded
=============================================================================
