-------------------- MODULE WClientRestartExitsEarly --------------------
\* Reversed witness: the old window ends as soon as it has started the new one and let the lock go, before the new one
\* says it is up. A new window that then fails leaves no window at all. AlwaysAWindow must reject it.
EXTENDS ClientRestart

EarlyExit ==
    /\ old = "waiting"
    /\ old' = "gone"
    /\ UNCHANGED <<new, lock, said>>

BrokenSpec == Init /\ [][Next \/ EarlyExit]_vars
=============================================================================
