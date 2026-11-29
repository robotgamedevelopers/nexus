------------------- MODULE WClientRestartReclaimsLive -------------------
\* Reversed witness: the old window takes the lock back as soon as it has asked the new one to stop, without waiting
\* for it to end. A new window that holds the lock and is still writing then shares the home with the old one.
\* OneWriter must reject it.
EXTENDS ClientRestart

HastyReclaim ==
    /\ old = "stopping"
    /\ old' = "idle"
    /\ lock' = "old"
    /\ said' = FALSE
    /\ UNCHANGED new

BrokenSpec == Init /\ [][Next \/ HastyReclaim]_vars
=============================================================================
