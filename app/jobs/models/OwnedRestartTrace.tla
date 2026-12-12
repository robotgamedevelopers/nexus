--------------------------- MODULE OwnedRestartTrace ---------------------------
EXTENDS Naturals, Sequences, OwnedRestartData

\* One job. The states observed are reload of the first committed row,
\* replay of the same start, and completion. A repeated start is idempotent.
VARIABLES step, active
vars == <<step, active>>
Init == /\ step = 1
        /\ active = TRUE
Next == /\ step < 3
        /\ step' = step + 1
        /\ active' = (step = 1)
Spec == Init /\ [][Next]_vars
RestartMatches == /\ Len(Observed) = 3
                  /\ Observed[step].rows = (IF active THEN 1 ELSE 0)
                  /\ Observed[step].original = active
==============================================================================
