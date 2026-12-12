--------------------------- MODULE BusTickTrace ---------------------------
EXTENDS BusTick, BusTickTraceData

\* The test injects one metadata conflict without changing the set of due
\* wakes. Only the inputs and the result after restart are observable.
VARIABLE retried
allVars == <<vars, retried>>
TraceInit == Init /\ retried = FALSE
TraceNext ==
    \/ Prepare /\ UNCHANGED retried
    \/ ~retried /\ Conflict /\ due' = due /\ retried' = TRUE
    \/ retried /\ Commit /\ UNCHANGED retried
    \/ phase = "done" /\ UNCHANGED allVars
TraceSpec == TraceInit /\ [][TraceNext]_allVars

TickMatches ==
    /\ Len(Trace) = 2
    /\ Trace[1].due = Cardinality(Wakes)
    /\ phase = "done" =>
        /\ Trace[2].due = Cardinality(due)
        /\ Trace[2].reported = reported
        /\ Trace[2].committed = Cardinality(committed)
============================================================================
