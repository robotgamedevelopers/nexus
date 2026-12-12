------------------------- MODULE BrokerCopyTrace -------------------------
EXTENDS BrokerCopy, BrokerCopyData, Sequences
VARIABLE i
allVars == <<i, vars>>
TraceInit == Init /\ i = 1
TraceNext ==
    IF phase < Trace[i].step
    THEN Advance /\ UNCHANGED i
    ELSE IF i < Len(Trace)
         THEN /\ phase' = 0 /\ visible' = 0 /\ acked' = FALSE
              /\ dataSynced' = FALSE /\ publicationSynced' = FALSE
              /\ i' = i + 1
         ELSE UNCHANGED allVars
TraceSpec == TraceInit /\ [][TraceNext]_allVars
Matches == phase = Trace[i].step =>
             /\ visible = Trace[i].visible
             /\ dataSynced = Trace[i].dataSynced
             /\ publicationSynced = Trace[i].publicationSynced
===========================================================================
