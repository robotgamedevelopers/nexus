--------------------- MODULE TerminalMouseModesTrace ---------------------
EXTENDS Sequences, TerminalMouseModes, TerminalMouseModesTraceData
VARIABLE n
TraceInit == Init /\ n = 0 /\ Len(Trace) > 0
TraceNext == /\ n < Len(Trace)
             /\ n' = n + 1
             /\ LET s == Trace[n+1] IN Step(s.a,s.b,s.on)
Done == n = Len(Trace) /\ UNCHANGED <<modes,n>>
TraceSpec == TraceInit /\ [][TraceNext \/ Done]_<<modes,n>>
TraceMatches == n = 0 \/ Trace[n].observed = modes
==========================================================================
