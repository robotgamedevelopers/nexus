-------------------------- MODULE WSprintRehookRead -------------------------
\* Reversed witness: a helper that keeps the record but hooks the AI in again for a read too (identity, policy show),
\* so a read changes the sprint. ReadNeverHooks must reject it.
EXTENDS SprintRehook

CallRead ==
    /\ Step
    /\ \E a \in Answers :
        /\ a.said = "first" /\ record = a.role
        /\ Ev("read", a.said, a.role, TRUE)
        /\ sprint' = a.role /\ fresh' = TRUE
    /\ UNCHANGED <<record, own>>

BrokenSpec == Init /\ [][Next \/ CallRead]_vars
=============================================================================
