---------------------- MODULE WAppSessionMenuDecidedMoves ----------------------
\* Reversed witness: a slide sideways across a wide row, after the press went down onto the menu, still closes the menu
\* and moves the tab (no deciding). DecidedStaysTheMenu must reject it.
EXTENDS AppSessionMenu

BrokenMove == \E at \in Places, way \in Ways :
    /\ chosen' = None
    /\ CASE phase = "open" ->
              /\ hovered' = (IF at \in Rows THEN at ELSE None) /\ UNCHANGED <<phase, moving, decided>>
         [] phase = "held" /\ way = "sideways" ->
              /\ phase' = "tabmove" /\ hovered' = None /\ moving' = TRUE /\ UNCHANGED decided
         [] phase = "held" ->
              /\ hovered' = (IF at \in Rows THEN at ELSE None) /\ UNCHANGED <<phase, moving>>
              /\ decided' = (decided \/ way = "down")
         [] OTHER -> UNCHANGED <<phase, hovered, moving, decided>>
    /\ Did(IF way = "sideways" THEN "side" ELSE "move", at)

BrokenSpec == Init /\ [][NextWith(Press, BrokenMove, Lift, Key)]_vars
=============================================================================
