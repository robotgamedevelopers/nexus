------------------------ MODULE DriverCompactionTrace ------------------------
EXTENDS DriverCompaction, DriverCompactionTraceData
VARIABLE i
allVars == <<i, vars>>
TraceInit == Init /\ i = 0
TraceNext == IF i < Len(Trace) THEN
                 /\ i' = i + 1
                 /\ Step(Trace[i'].op, Trace[i'].key)
             ELSE UNCHANGED allVars
TraceSpec == TraceInit /\ [][TraceNext]_allVars
TraceMatches == i > 0 => Trace[i].report = report /\ Trace[i].active = active
=============================================================================
