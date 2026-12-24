---------------------- MODULE WAppSessionMenuEscapeKeeps ----------------------
\* Reversed witness: Escape is not the menu's, so the open menu stays while Escape goes on to whatever is under it.
\* EscapeCloses must reject it.
EXTENDS AppSessionMenu

BrokenKey == \E k \in Keys :
    /\ moving' = FALSE
    /\ IF phase = "open" /\ k # "esc"
         THEN CASE k \in {"up", "down"} -> hovered' = Step(k) /\ chosen' = None /\ UNCHANGED <<phase, decided>>
                [] OTHER -> chosen' = hovered /\ Close
         ELSE chosen' = None /\ UNCHANGED <<phase, hovered, decided>>
    /\ Did(k, "off")

BrokenSpec == Init /\ [][NextWith(Press, Move, Lift, BrokenKey)]_vars
=============================================================================
