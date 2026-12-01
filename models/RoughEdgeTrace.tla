--------------------------- MODULE RoughEdgeTrace ---------------------------
(***************************************************************************)
(* Trace validation: TLC checks that a run of server/house.h, driven for   *)
(* real by tests/server/house_walk (House over a disk in memory that       *)
(* outlives a server ending, a server of build b1 or b2 starting over it,  *)
(* and a hub that keeps each message once by its id), is a behaviour of    *)
(* RoughEdge.tla. The walk writes RoughEdgeTraceData.tla: TraceMaxStarts,  *)
(* and Trace, the state after each step that changed it, what is on disk  *)
(* read back from the disk itself.                                         *)
(*                                                                         *)
(* Each record after the first must be one step of RoughEdge's Next from   *)
(* the one before. Deadlock checking stays on: a step the spec cannot take *)
(* (a receipt for a report not on disk, a tell from a build that does not  *)
(* list the edge, a second tell) is a deadlock.                            *)
(***************************************************************************)
EXTENDS Integers, Sequences, TLC, RoughEdgeTraceData

VARIABLES running, starts, disk, pend, receipts, delivered, tells, recorded, l

R == INSTANCE RoughEdge WITH AIs <- {"a1", "a2"}, Edges <- {"e1", "e2"}, Builds <- {"b1", "b2"},
                             FixedB <- "b2", FixedE <- "e1", MaxStarts <- TraceMaxStarts

traceVars == <<running, starts, disk, pend, receipts, delivered, tells, recorded, l>>

Is(k) ==
    LET s == Trace[k] IN
    /\ running = s.running /\ starts = s.starts /\ disk = s.disk /\ pend = s.pend /\ receipts = s.receipts
    /\ delivered = s.delivered /\ tells = s.tells /\ recorded = s.recorded

TraceMatches == Is(l)

Becomes(k) ==
    LET s == Trace[k] IN
    /\ running' = s.running /\ starts' = s.starts /\ disk' = s.disk /\ pend' = s.pend /\ receipts' = s.receipts
    /\ delivered' = s.delivered /\ tells' = s.tells /\ recorded' = s.recorded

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
NeverLost == R!NeverLost
ToldOnlyIfFixed == R!ToldOnlyIfFixed
TellOnce == R!TellOnce
\* The walk ends with a server of b2 passing until nothing is owed: every AI that reported e1 is told.
Ends == l = Len(Trace) => \A a \in {"a1", "a2"} : <<a, "e1">> \in disk => delivered[<<a, "e1">>] = 1
=============================================================================
