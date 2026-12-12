-------------------------- MODULE JobRetirementTrace --------------------------
EXTENDS Naturals, Sequences, JobRetirementData

\* For both exit and cancellation, observe the failed save, then retry by polling.
\* The held row carries the actual exit until the job row can take its place.
VARIABLES operation, committed
vars == <<operation, committed>>
Init == /\ operation = 1
        /\ committed = FALSE
Retry == /\ ~committed
         /\ committed' = TRUE
         /\ UNCHANGED operation
NextJob == /\ committed /\ operation = 1
           /\ operation' = 2
           /\ committed' = FALSE
Spec == Init /\ [][Retry \/ NextJob]_vars

Index == 2 * operation - (IF committed THEN 0 ELSE 1)
ExitSurvives == /\ Len(Observed) = 4
                /\ Observed[Index].committed = committed
                /\ Observed[Index].retained = ~committed
OneNotice == Observed[Index].notices = (IF committed THEN 1 ELSE 0)
=============================================================================
