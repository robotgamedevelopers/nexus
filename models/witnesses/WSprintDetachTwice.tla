------------------------- MODULE WSprintDetachTwice -------------------------
\* Reversed witness: a helper that starts a new run on every call, not seeing the one still running (no pid file
\* read), so two ups run at once. OneRunAtATime must reject it.
EXTENDS SprintDetach

CallStarts ==
    /\ Step /\ run = "running"
    /\ open' = open + 1 /\ last' = "started-running"
    /\ UNCHANGED <<run, ends, told>>

BrokenSpec == Init /\ [][Next \/ CallStarts]_vars
=============================================================================
