------------------------ MODULE WSessionMenuAIClamps ------------------------
\* Reversed witness: Right on the last AI's tab, or Left on the first, stays there (a clamp, where the owner wants the
\* up/down "to wrap around, not clamp"). AIStepWraps must reject it.
EXTENDS SessionMenu

Clamped(a, d) == IF d = "right" THEN AIOrder[Min(AIdx(a) + 1, Len(AIOrder))] ELSE AIOrder[Max(AIdx(a) - 1, 1)]

BrokenAIKey == \E d \in {"left", "right"} :
    /\ phase = "open"
    /\ ai' = Clamped(ai, d)
    /\ menuAI' = ai'
    /\ hovered' = shownOf[ai']
    /\ keyed' = TRUE
    /\ chosen' = None
    /\ UNCHANGED <<phase, moving, decided, shownOf, home>>
    /\ Did(IF d = "left" THEN "aileft" ELSE "airight", "off")

BrokenSpec == Init /\ [][NextWithAll(Press, Move, Lift, Key, Command, BrokenAIKey, Follow)]_vars
=============================================================================
