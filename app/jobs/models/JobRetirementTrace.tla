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
\* In parallel, walk both recovery paths (retry, cold reopen) for each refused
\* action (notice write, held retirement). Each retry must preserve its own line,
\* even though the session already contained a different job's completion.
ReportRecovered == /\ Len(Recovered) = 4
                   /\ Recovered[Index].delivered
                   /\ Recovered[Index].audits = 1
                   /\ ~Recovered[Index].pending
\* A cold adopt that loses a process must also replay its outstanding report.
\* The walk emits one Boolean for the whole replay. Check it in every state
\* so TLC reports a named invariant violation even on the initial state.
LostNotice == /\ committed \in BOOLEAN
              /\ LostRecovered
OneNotice == Observed[Index].notices = (IF committed THEN 1 ELSE 0)
=============================================================================
