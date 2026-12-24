----------------------- MODULE WAppSessionMenuEscapePicks -----------------------
\* Reversed witness: Escape on the open menu picks the lit row as Enter does, so backing out changes the session shown.
\* EscapeRestores must reject it.
EXTENDS AppSessionMenu

BrokenKey == \E k \in Keys :
    /\ moving' = FALSE
    /\ IF phase = "open"
         THEN CASE k \in {"up", "down"} -> hovered' = Step(k) /\ chosen' = None /\ UNCHANGED <<phase, decided>>
                [] k \in {"enter", "esc"} -> chosen' = hovered /\ Close
                [] OTHER -> chosen' = None /\ UNCHANGED <<phase, hovered, decided>>
         ELSE chosen' = None /\ UNCHANGED <<phase, hovered, decided>>
    /\ Did(k, "off")

BrokenSpec == Init /\ [][NextWith(Press, Move, Lift, BrokenKey)]_vars
=============================================================================
