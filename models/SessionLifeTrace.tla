--------------------------- MODULE SessionLifeTrace ---------------------------
\* The code's walk (tests/store/session_close_walk.cpp) against SessionLife: each record is the event the walk drove
\* through the real Hub and DurableStore, and what the store held after it: the next id, the open sessions, the closed
\* ones and the archived among them, the count, and the open sessions whose stored driver has a turn open.
EXTENDS SessionLife, SessionLifeTraceData, Sequences
VARIABLE cursor
allVars == <<cursor, vars>>
TraceInit == Init /\ cursor = 1
TraceNext == IF cursor < Len(Trace)
    THEN /\ cursor' = cursor + 1
         /\ LET r == Trace[cursor'] IN Do(r.event, r.id)
    ELSE UNCHANGED allVars
TraceSpec == TraceInit /\ [][TraceNext]_allVars
Matches == LET r == Trace[cursor] IN
           /\ next = r.next /\ open = r.open /\ closed = r.closed /\ count = r.count
           /\ archived = r.archived /\ turn \cap open = r.turn
           /\ {i \in open : i \notin work} = r.clean
=============================================================================
