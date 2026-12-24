-------------------------- MODULE AppBusKeptTrace --------------------------
(* The real BusEngine step by step (app/bus/tests/kept_walk.cpp). Each record, read after its step: what the store holds
   (store) and what the bus says it holds (kept), each a set of <<record, version of its bytes>>; and a snapshot taken
   some steps before, as it read then (saw) and as it reads now (reads). AppBusKept's invariants on the real state:
     KeptIsStore, ReadersKeep; and a refused operation changes nothing in the store. *)
EXTENDS Naturals, Sequences, TLC, AppBusKeptTraceData
VARIABLES cursor, stepValid

Valid(c) ==
    LET r == Trace[c] IN
    /\ r.kept = r.store
    /\ r.reads = r.saw
    /\ (c > 1 /\ r.op = "refused") => r.store = Trace[c - 1].store

Init == cursor = 1 /\ stepValid = Valid(1)
TraceNext ==
    IF cursor < Len(Trace)
    THEN cursor' = cursor + 1 /\ stepValid' = (stepValid /\ Valid(cursor'))
    ELSE UNCHANGED <<cursor, stepValid>>
TraceSpec == Init /\ [][TraceNext]_<<cursor, stepValid>>
Matches == stepValid
=============================================================================
