------------------------ MODULE DashboardInputTrace -------------------------
EXTENDS DashboardInput, DashboardInputTraceData, Naturals, Sequences
VARIABLE row
traceVars == <<vars, row>>
Step == /\ row < Len(Trace)
        /\ row' = row + 1
        /\ Frame(Trace[row + 1].text, Trace[row + 1].dashboard)
Done == row = Len(Trace) /\ UNCHANGED traceVars
TraceSpec == (Init /\ row = 0) /\ [][Step \/ Done]_traceVars
TraceMatches == row = 0 \/ (responder = Trace[row].held /\ again = Trace[row].requested
                             /\ editing = Trace[row].editing)
=============================================================================
