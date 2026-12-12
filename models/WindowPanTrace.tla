---------------------------- MODULE WindowPanTrace ----------------------------
EXTENDS WindowPan, Naturals, Sequences, WindowPanTraceData
VARIABLE i
allVars == <<vars, i>>
Step(r) == CASE r.event = 0 -> Begin
             [] r.event = 1 -> Switch /\ page' = r.page
             [] r.event = 2 -> Delta
TraceInit == Init /\ i = 0
TraceNext == IF i = Len(Trace) THEN UNCHANGED allVars
             ELSE i' = i + 1 /\ Step(Trace[i + 1])
TraceSpec == TraceInit /\ [][TraceNext]_allVars
TraceMatches == i = 0 \/ (page = Trace[i].page /\ discarded = Trace[i].discarded /\ moved = Trace[i].moved)
==============================================================================
