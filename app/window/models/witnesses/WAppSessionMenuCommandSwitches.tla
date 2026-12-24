--------------------- MODULE WAppSessionMenuCommandSwitches ---------------------
\* Reversed witness: Command-Up/Down on the open menu shows the session it lights at once (the step #941 made), instead
\* of waiting for Enter. ShownOnlyByPick must reject it.
EXTENDS AppSessionMenu

BrokenCommand == \E k \in {"up", "down"} :
    /\ chosen' = None
    /\ CASE phase = "closed" ->
              phase' = "open" /\ hovered' = shownRow /\ keyed' = TRUE /\ decided' = FALSE /\ UNCHANGED shownOf
         [] phase = "open" ->
              /\ hovered' = Step(k) /\ shownOf' = [shownOf EXCEPT ![ai] = Step(k)] /\ UNCHANGED <<phase, decided, keyed>>
         [] OTHER -> UNCHANGED <<phase, hovered, decided, keyed, shownOf>>
    /\ UNCHANGED moving
    /\ CmdFollow
    /\ Did(IF k = "up" THEN "cmdup" ELSE "cmddown", "off")

BrokenSpec == Init /\ [][NextWithCommand(Press, Move, Lift, Key, BrokenCommand)]_vars
=============================================================================
