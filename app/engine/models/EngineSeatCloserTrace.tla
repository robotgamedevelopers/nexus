--------------------------- MODULE EngineSeatCloserTrace ---------------------------
\* Binds EngineSeatCloser to the real SeatCloser: app/tests/engine_seat_closer_walk.cpp hands it closes that wait until
\* the walk lets them go, and records each step with what the object says then (passed, own) and what the closes saw (which
\* one is being closed, how many are). A thread the system refuses is not walked: nothing here can make it refuse.
EXTENDS EngineSeatCloser, EngineSeatCloserTraceData, TLC

VARIABLE cursor

Step(r) == CASE r.op = "hand" -> Hand(r.k, r.n)
             [] r.op = "start" -> Start(TRUE)
             [] r.op = "take" -> Take
             [] r.op = "finish" -> Finish
             [] r.op = "end" -> End
             [] OTHER -> FALSE

TraceInit == Init /\ cursor = 1
TraceNext == IF cursor < Len(Trace) THEN cursor' = cursor + 1 /\ Step(Trace[cursor'])
             ELSE UNCHANGED <<cursor, vars>>
TraceSpec == TraceInit /\ [][TraceNext]_<<cursor, vars>>

Matches == LET r == Trace[cursor] IN passed = r.passed /\ own = r.own /\ cur = r.cur /\ closed = r.closed
====================================================================================
