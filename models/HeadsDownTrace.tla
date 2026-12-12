----------------------- MODULE HeadsDownTrace -----------------------
EXTENDS Naturals, Sequences, HeadsDownTraceData
VARIABLES s, i
H == INSTANCE HeadsDown WITH Fault <- "none"
vars == <<s, i>>
Init == H!Init /\ i = 0
Step == /\ i < Len(Trace)
        /\ LET a == Trace[i+1].action IN H!Enabled(s,a) /\ s' = H!Run(s,a)
        /\ i' = i+1
End == i = Len(Trace) /\ UNCHANGED vars
TraceSpec == Init /\ [][Step \/ End]_vars

\* The real Hub receives Send while stopped. The observer checks the FIFO,
\* what reached the driver, the transcript and the relative release order.
Matches == i = 0 \/ Trace[i].seen =
    [armed |-> s.phase = "hold", stopped |-> s.stopped, queue |-> s.queue,
     released |-> s.released, reports |-> s.reports, ordered |-> s.ordered]
=====================================================================
