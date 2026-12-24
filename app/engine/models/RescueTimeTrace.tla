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
    /\ r.recovering = recovering
    /\ r.retry = (recovering /\ left = 0)
    /\ r.frame = (frame = 0)
    /\ r.beat = (beat = 0)
    /\ r.window = (window = 0)
=====================================================================
