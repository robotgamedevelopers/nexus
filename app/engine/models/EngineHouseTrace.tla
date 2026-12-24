-------------------------- MODULE EngineHouseTrace --------------------------
(***************************************************************************)
(* Trace validation: a run of the real House, the engine's own pass        *)
(* (house_pass.h) and a real BusEngine, driven by                          *)
(* app/tests/engine_house_walk.cpp, is a behaviour of EngineHouse.tla. A   *)
(* record is the state after a step that changed it, read back from the    *)
(* disk and from the bus's own store. A step the spec cannot take is a     *)
(* deadlock.                                                               *)
(***************************************************************************)
EXTENDS Integers, Sequences, TLC, EngineHouseTraceData

VARIABLES running, starts, disk, pend, receipts, delivered, tells, recorded, l

H == INSTANCE EngineHouse WITH AIs <- {"a1", "a2", "a3"}, Edges <- {"e1", "e2", "e3"},
                               MaxStarts <- TraceMaxStarts, Broken <- "none"

traceVars == <<running, starts, disk, pend, receipts, delivered, tells, recorded, l>>

TraceMatches ==
    LET s == Trace[l] IN
    /\ running = s.running /\ starts = s.starts /\ disk = s.disk /\ pend = {} /\ receipts = s.receipts
    /\ delivered = s.delivered /\ tells = s.tells /\ recorded = s.recorded

Becomes(k) ==
    LET s == Trace[k] IN
    /\ running' = s.running /\ starts' = s.starts /\ disk' = s.disk /\ pend' = {} /\ receipts' = s.receipts
    /\ delivered' = s.delivered /\ tells' = s.tells /\ recorded' = s.recorded

TraceInit == l = 1 /\ H!Init /\ TraceMatches

TraceNext == l < Len(Trace) /\ l' = l + 1 /\ Becomes(l + 1) /\ H!Next

Done == l = Len(Trace) /\ UNCHANGED traceVars

TraceSpec == TraceInit /\ [][TraceNext \/ Done]_traceVars

TypeOK == H!TypeOK
NeverLost == H!NeverLost
ToldOnlyIfFixed == H!ToldOnlyIfFixed
TellOnce == H!TellOnce
\* The walk ends with a server of b3 passing with nothing failing: whoever reported e1 or e2 has been told.
Ends == l = Len(Trace) => \A p \in disk : p[2] \in {"e1", "e2"} => delivered[p] = 1
=============================================================================
