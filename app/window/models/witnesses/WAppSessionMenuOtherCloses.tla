----------------------- MODULE WAppSessionMenuOtherCloses -----------------------
\* Reversed witness: any other key closes the open menu and goes on to the prompt (the menu #940 made), so typing
\* reaches the prompt before Enter or Escape. OpenIsModal must reject it.
EXTENDS AppSessionMenu

BrokenKey == \E k \in Keys :
    /\ moving' = FALSE
    /\ IF phase = "open"
         THEN CASE k \in {"up", "down"} -> hovered' = Step(k) /\ chosen' = None /\ UNCHANGED <<phase, decided>>
                [] k = "enter" -> chosen' = hovered /\ Close
                [] OTHER -> chosen' = None /\ Close
         ELSE chosen' = None /\ UNCHANGED <<phase, hovered, decided>>
    /\ Did(k, "off")

BrokenSpec == Init /\ [][NextWith(Press, Move, Lift, BrokenKey)]_vars
=============================================================================
