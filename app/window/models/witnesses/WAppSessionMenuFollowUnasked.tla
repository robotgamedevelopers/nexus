--------------------- MODULE WAppSessionMenuFollowUnasked ----------------------
\* Reversed witness: a tab key opens the menu on an AI's tab though no menu was open and none was followed ("if you
\* already have an ai session menu open"). NoFollowUnasked must reject it.
EXTENDS AppSessionMenu

BrokenWith(to, op) ==
    LET on == FollowsTabStep IN
    /\ phase \in {"closed", "open"}
    /\ chosen' = None
    /\ follow' = on
    /\ IF to = ai
         THEN UNCHANGED <<phase, hovered, decided, keyed, ai, home, menuAI>>
         ELSE /\ ai' = to
              /\ home' = to
              /\ decided' = FALSE
              /\ IF on /\ to \in AIs
                   THEN phase' = "open" /\ hovered' = shownOf[to] /\ keyed' = TRUE /\ menuAI' = to
                   ELSE phase' = "closed" /\ hovered' = None /\ keyed' = FALSE /\ menuAI' = None
    /\ UNCHANGED shownOf
    /\ UNCHANGED moving
    /\ Did(op, to)
BrokenStep == (\E d \in {"left", "right"} : BrokenWith(Beside(ai, d), IF d = "left" THEN "tableft" ELSE "tabright"))
              \/ (\E t \in Tabs : BrokenWith(t, "tabto")) \/ Release

BrokenSpec == Init /\ [][NextWithAll(Press, Move, Lift, Key, Command, BrokenStep, Follow)]_vars
=============================================================================
