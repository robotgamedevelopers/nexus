---------------------------- MODULE ReexecTrace ------------------------------
EXTENDS Reexec, ReexecData, Sequences
VARIABLE i
TraceInit == /\ Init /\ i = 1 /\ s = Rows[1]
TraceNext == /\ i < Len(Rows) /\ Next /\ i' = i + 1 /\ s' = Rows[i']
TraceSpec == TraceInit /\ [][TraceNext]_<<s, initial, i>>
TraceUnfinished == i < Len(Rows)
=============================================================================
