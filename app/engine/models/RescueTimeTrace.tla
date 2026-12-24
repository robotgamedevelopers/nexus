----------------------- MODULE RescueTimeTrace -----------------------
EXTENDS RescueTime, RescueTimeTraceData, Sequences
VARIABLE cursor
allVars == <<cursor, vars>>
TraceInit == Init /\ cursor = 1
TraceNext == IF cursor < Len(Trace)
             THEN /\ cursor' = cursor + 1 /\ Step(Trace[cursor'].op)
             ELSE UNCHANGED allVars
TraceSpec == TraceInit /\ [][TraceNext]_allVars
Matches ==
    LET r == Trace[cursor] IN
    /\ r.asleep = asleep
    /\ r.recovering = (delay > 0)
    /\ r.retry = (~asleep /\ delay > 0 /\ left = 0)
    /\ r.frame = (~asleep /\ frame = 0)
    /\ r.beat = (~asleep /\ beat = 0)
    /\ r.window = (~asleep /\ window = 0)
=====================================================================
