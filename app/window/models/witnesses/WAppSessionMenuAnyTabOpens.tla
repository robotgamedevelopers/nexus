---------------------- MODULE WAppSessionMenuAnyTabOpens ----------------------
\* Reversed witness: a press on another tab (or the second press of a double-click on one) opens the menu too.
\* OpensOnlyOnTheActiveTab must reject it.
EXTENDS AppSessionMenu

BrokenPress == \E at \in Places :
    /\ chosen' = None
    /\ moving' = FALSE
    /\ IF phase = "open"
         THEN IF at \in Rows THEN phase' = "held" /\ hovered' = at /\ decided' = TRUE ELSE Close
         ELSE IF phase = "held"
           THEN Close
           ELSE /\ phase' = IF at \in {"active", "other"} THEN "held" ELSE "closed"
                /\ hovered' = None
                /\ decided' = FALSE
    /\ Did("press", at)

BrokenSpec == Init /\ [][NextWith(BrokenPress, Move, Lift, Key)]_vars
=============================================================================
