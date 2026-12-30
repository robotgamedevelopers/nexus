------------------------- MODULE AppDriverEndingTrace -------------------------
\* Walks over the real DriverEnding (app/drivers/tests/driver_ending_walk.cpp), one driver after another.
EXTENDS AppDriverEnding, AppDriverEndingTraceData, Sequences
VARIABLE cursor
allVars == <<cursor, vars>>
Do(r) == CASE r.op = "exits" -> Exits [] r.op = "term" -> Term [] r.op = "kill" -> Kills(r.driver) [] r.op = "done" -> Done
           [] r.op = "second" -> Second
           [] r.op = "again" -> /\ done /\ phase' = "closed" /\ waited' = 0 /\ driver' = "runs" /\ deaf' = r.deaf /\ done' = FALSE /\ hurried' = FALSE /\ server' = r.server
           [] OTHER -> FALSE
TraceInit == Init /\ cursor = 1 /\ deaf = Trace[1].deaf /\ server = Trace[1].server
TraceNext == \/ cursor < Len(Trace) /\ cursor' = cursor + 1 /\ Do(Trace[cursor'])
             \/ cursor = Len(Trace) /\ UNCHANGED allVars
TraceSpec == TraceInit /\ [][TraceNext]_allVars
TraceMatches == LET r == Trace[cursor] IN phase = r.phase /\ driver = r.driver /\ done = r.done /\ waited = r.waited
=============================================================================
