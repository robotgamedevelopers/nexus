---------------------- MODULE WSessionMenuAILeavesMenu ----------------------
\* Reversed witness: Left or Right selects the next AI's tab but the menu stays under the tab it was under.
\* MenuUnderTheSelectedAI must reject it.
EXTENDS SessionMenu

BrokenAIKey == \E d \in {"left", "right"} :
    /\ phase = "open"
    /\ ai' = NextAI(ai, d)
    /\ hovered' = shownOf[ai']
    /\ keyed' = TRUE
    /\ chosen' = None
    /\ UNCHANGED <<phase, moving, decided, shownOf, home, menuAI>>
    /\ Did(IF d = "left" THEN "aileft" ELSE "airight", "off")

BrokenSpec == Init /\ [][NextWithAll(Press, Move, Lift, Key, Command, BrokenAIKey, Follow)]_vars
=============================================================================
