-------------------------- MODULE WHelloWrongSide --------------------------
\* Reversed witness: a refusal that tells the person to update the window when it is the server that is too old.
\* NamesOlder must reject it.
EXTENDS MCHello

WrongConnect ==
    /\ outcome = "none"
    /\ LET end == SideOf(w, s) IN
        IF end = "none"
        THEN /\ outcome' = "linked"
             /\ format' = Min(Proto[w], Proto[s])
             /\ side' = "none"
             /\ said' = "none"
        ELSE /\ outcome' = "refused"
             /\ side' = "window"
             /\ said' = "window"
             /\ format' = 0
    /\ UNCHANGED <<w, s>>

WrongSpec == Init /\ [][WrongConnect \/ \E win, srv \in Releases : Deploy(win, srv)]_vars
=============================================================================
