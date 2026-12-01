-------------------------- MODULE WSprintDetachTold -------------------------
\* Reversed witness: a helper that tells an ended run and keeps its files, so the next call tells the same end again
\* (and never starts the next run). EachEndToldOnce must reject it.
EXTENDS SprintDetach

CallKeeps ==
    /\ Step /\ run = "ended"
    /\ told' = told + 1 /\ last' = "ended"
    /\ UNCHANGED <<run, open, ends>>

BrokenSpec == Init /\ [][Next \/ CallKeeps]_vars
=============================================================================
