-------------------------- MODULE WHelloBelowFloor -------------------------
\* Reversed witness: a window that links whatever the server's format, its floor not read (a window of 7 linked to a
\* server of 5 at 5, below the 6 its kinds need). LinkWithinBounds must reject it.
EXTENDS MCHello

BelowConnect ==
    /\ outcome = "none"
    /\ LET end == IF Proto[w] < SFloor[s] THEN "window" ELSE "none" IN
        IF end = "none"
        THEN /\ outcome' = "linked"
             /\ format' = Min(Proto[w], Proto[s])
             /\ side' = "none"
             /\ said' = "none"
        ELSE /\ outcome' = "refused"
             /\ side' = end
             /\ said' = end
             /\ format' = 0
    /\ UNCHANGED <<w, s>>

BelowSpec == Init /\ [][BelowConnect \/ \E win, srv \in Releases : Deploy(win, srv)]_vars
=============================================================================
