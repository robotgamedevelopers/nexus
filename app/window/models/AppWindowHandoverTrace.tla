---------------------- MODULE AppWindowHandoverTrace -----------------------
EXTENDS Sequences, Integers, TLC, AppWindowHandoverTraceData

VARIABLES cursor, stepValid

vars == <<cursor, stepValid>>

ValidRecord(r) ==
    /\ r.tabCount >= 0
    /\ r.preserved
    /\ r.corruptRefused

Init ==
    /\ cursor = 1
    /\ stepValid = (Len(Trace) >= 1 /\ ValidRecord(Trace[1]))

TraceNext ==
    IF cursor < Len(Trace)
    THEN /\ cursor' = cursor + 1
         /\ stepValid' = ValidRecord(Trace[cursor'])
    ELSE UNCHANGED vars

TraceSpec == Init /\ [][TraceNext]_vars

Matches ==
    /\ stepValid
    /\ ValidRecord(Trace[cursor])
=============================================================================
