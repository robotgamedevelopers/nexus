---------------------------- MODULE ReexecTrace ------------------------------
EXTENDS Reexec, ReexecData, Sequences
VARIABLE i
TraceInit == /\ Init /\ i = 1 /\ s = Rows[1]
\* Pick the action by phase only. Predict the fields independently so a bad
\* lock, lost child or cleared crash budget produces a named counterexample.
TraceNext == /\ i < Len(Rows) /\ Next /\ i' = i + 1 /\ s'.phase = Rows[i'].phase
TraceSpec == TraceInit /\ [][TraceNext]_<<s, initial, i>>
TraceMatches == s = Rows[i]
TraceUnfinished == i < Len(Rows)
=============================================================================
