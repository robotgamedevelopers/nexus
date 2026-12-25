--------------------- MODULE WAppSessionMenuCommandOpensTop ---------------------
\* Reversed witness: Command-Up/Down opens the menu with its top row lit, whatever session the tab shows, not one step
\* from the shown session. CommandOpensOnTheShown must reject it.
EXTENDS AppSessionMenu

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
