---------------------- MODULE WAppSessionMenuOutsideKeeps ----------------------
\* Reversed witness: a press off the rows of an open menu leaves it open (a menu that has to be closed by its own
\* key). PressOffTheRowsCloses must reject it.
EXTENDS AppSessionMenu

BrokenPress == \E at \in Places :
    /\ chosen' = None
    /\ moving' = FALSE
    /\ IF phase = "open"
         THEN IF at \in Rows THEN phase' = "held" /\ hovered' = at /\ decided' = TRUE ELSE UNCHANGED <<phase, hovered, decided>>
         ELSE IF phase = "held"
           THEN Close
           ELSE /\ phase' = IF at = "active" THEN "held" ELSE "closed"
                /\ hovered' = None
                /\ decided' = FALSE
    /\ Did("press", at)

BrokenSpec == Init /\ [][NextWith(BrokenPress, Move, Lift, Key)]_vars
=============================================================================
