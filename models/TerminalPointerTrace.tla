---------------------- MODULE TerminalPointerTrace ----------------------
EXTENDS TerminalPointer, TerminalPointerTraceData, Sequences
VARIABLE n
TraceInit == Init /\ n = 0 /\ Len(Trace) > 0
TraceNext == /\ n < Len(Trace)
             /\ n' = n + 1
             /\ LET s == Trace[n+1] IN Step(s.kind, s.id, s.grid /\ ~s.shift /\ s.reports)
Done == n = Len(Trace) /\ UNCHANGED <<vars,n>>
TraceSpec == TraceInit /\ [][TraceNext \/ Done]_<<vars,n>>
TraceMatches == n = 0 \/ (Trace[n].owner = owner /\ Trace[n].offered = offered)
========================================================================
