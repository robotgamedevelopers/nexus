--------------------- MODULE WAppSessionMenuSidewaysKeeps ---------------------
\* Reversed witness: a sideways drag from the held menu keeps the menu, and the tab never moves. SidewaysIsTheTabsMove
\* must reject it.
EXTENDS AppSessionMenu

BrokenMove == \E at \in Places, way \in Ways :
    /\ chosen' = None
    /\ CASE phase = "open" ->
              /\ hovered' = (IF at \in Rows THEN at ELSE None) /\ UNCHANGED <<phase, moving, decided>>
         [] phase = "held" ->
              /\ hovered' = (IF at \in Rows THEN at ELSE None) /\ UNCHANGED <<phase, moving>>
              /\ decided' = (decided \/ way = "down")
         [] OTHER -> UNCHANGED <<phase, hovered, moving, decided>>
    /\ Did(IF way = "sideways" THEN "side" ELSE "move", at)

BrokenSpec == Init /\ [][NextWith(Press, BrokenMove, Lift, Key)]_vars
=============================================================================
