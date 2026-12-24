----------------------- MODULE WAppSessionMenuKeyedLoses -----------------------
\* Reversed witness: a menu the keys opened loses its light when the pointer moves off the rows, so a nudge of the
\* mouse leaves Enter nothing to pick. KeyedAlwaysLit must reject it.
EXTENDS AppSessionMenu

BrokenMove == \E at \in Places, way \in Ways :
    /\ chosen' = None
    /\ CASE phase = "open" ->
              /\ hovered' = (IF at \in Rows THEN at ELSE None) /\ UNCHANGED <<phase, moving, decided>>
         [] phase = "held" /\ way = "sideways" /\ ~decided ->
              /\ phase' = "tabmove" /\ hovered' = None /\ moving' = TRUE /\ UNCHANGED decided
         [] phase = "held" ->
              /\ hovered' = (IF at \in Rows THEN at ELSE None) /\ UNCHANGED <<phase, moving>>
              /\ decided' = (decided \/ way = "down")
         [] OTHER -> UNCHANGED <<phase, hovered, moving, decided>>
    /\ Did(IF way = "sideways" THEN "side" ELSE "move", at)

BrokenSpec == Init /\ [][NextWith(Press, BrokenMove, Lift, Key)]_vars
=============================================================================
