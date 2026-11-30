-------------------------- MODULE WHelloLinkAbove --------------------------
\* Reversed witness: a link that speaks the newer end's format, above what the older end reads (a window of 7 and a
\* server of 6 linked at 7). LinkWithinBounds must reject it.
EXTENDS MCHello

Max(a, b) == IF a < b THEN b ELSE a

AboveConnect ==
    /\ outcome = "none"
    /\ LET end == SideOf(w, s) IN
        IF end = "none"
        THEN /\ outcome' = "linked"
             /\ format' = Max(Proto[w], Proto[s])
             /\ side' = "none"
             /\ said' = "none"
        ELSE /\ outcome' = "refused"
             /\ side' = end
             /\ said' = end
             /\ format' = 0
    /\ UNCHANGED <<w, s>>

AboveSpec == Init /\ [][AboveConnect \/ \E win, srv \in Releases : Deploy(win, srv)]_vars
=============================================================================
