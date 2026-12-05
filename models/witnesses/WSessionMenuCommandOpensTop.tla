--------------------- MODULE WSessionMenuCommandOpensTop ---------------------
\* Reversed witness: Command-Up/Down opens the menu with its top row lit, whatever session the tab shows, so the person
\* cannot see which session they are using. CommandOpensOnTheShown must reject it.
EXTENDS SessionMenu

BrokenCommand == \E k \in {"up", "down"} :
    /\ chosen' = None
    /\ CASE phase = "closed" ->
              phase' = "open" /\ hovered' = Order[1] /\ keyed' = TRUE /\ decided' = FALSE
         [] phase = "open" -> hovered' = Step(k) /\ UNCHANGED <<phase, decided, keyed>>
         [] OTHER -> UNCHANGED <<phase, hovered, decided, keyed>>
    /\ UNCHANGED <<moving, shownOf>>
    /\ CmdFollow
    /\ Did(IF k = "up" THEN "cmdup" ELSE "cmddown", "off")

BrokenSpec == Init /\ [][NextWithCommand(Press, Move, Lift, Key, BrokenCommand)]_vars
=============================================================================
