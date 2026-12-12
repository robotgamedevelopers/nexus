--------------------------- MODULE SessionLifeTrace ---------------------------
\* The code's walk (tests/store/session_close_walk.cpp) against SessionLife: each record is the event the walk drove
\* through the real Hub and DurableStore, and what the store held after it: the next id, the open sessions, the closed
\* ones and the archived among them, the count, and the open sessions whose stored driver has a turn open.
EXTENDS SessionLife, SessionLifeTraceData, Sequences
\* The server clears its clean flag on load even if there was no work (sync::applyStoredStep). Keep that distinction
\* here so the exhaustive spec need only track actual work. A crash restores the last flushed flags.
VARIABLES cursor, clean, dClean
allVars == <<cursor, vars, clean, dClean>>
TraceInit == Init /\ cursor = 1 /\ clean = {} /\ dClean = {}
Flags(r) == /\ clean' = CASE r.event = "crash" -> dClean
                            [] r.event = "make" /\ MakeOk -> clean \cup {next}
                            [] r.event = "work" -> clean \ {r.id}
                            [] OTHER -> clean \cap open'
            /\ dClean' = IF r.event = "flush" THEN clean ELSE dClean
TraceNext == IF cursor < Len(Trace)
    THEN /\ cursor' = cursor + 1
         /\ LET r == Trace[cursor'] IN Do(r.event, r.id) /\ Flags(r)
    ELSE UNCHANGED allVars
TraceSpec == TraceInit /\ [][TraceNext]_allVars
Matches == LET r == Trace[cursor] IN
           /\ next = r.next /\ open = r.open /\ closed = r.closed /\ count = r.count
           /\ archived = r.archived /\ turn \cap open = r.turn
           /\ clean = r.clean
=============================================================================
