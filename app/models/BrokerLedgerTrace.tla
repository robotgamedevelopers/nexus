--------------------------- MODULE BrokerLedgerTrace ---------------------------
EXTENDS Naturals, Sequences, BrokerLedgerData

\* The broker observes a job, restarts, observes it again, finishes it
\* and restarts a second time. Only completion changes durable membership.
VARIABLES step, active
vars == <<step, active>>
Init == /\ step = 1
        /\ active = TRUE
Next == /\ step < 5
        /\ step' = step + 1
        /\ active' = IF step = 3 THEN FALSE ELSE active
Spec == Init /\ [][Next]_vars
LedgerMatches == /\ Len(Observed) = 5
                 /\ Observed[step].rows = (IF active THEN 1 ELSE 0)
                 /\ Observed[step].original = active
==============================================================================
