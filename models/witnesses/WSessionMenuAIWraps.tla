------------------------- MODULE WSessionMenuAIWraps -------------------------
\* Reversed witness: Right on the last AI's tab goes to the first, and Left on the first to the last (a wrap, where the
\* owner said "Do not wrap the selection left/right in the tab group for AIs"). AIStepClamps must reject it.
EXTENDS SessionMenu

WrappedAI(a, d) == IF d = "right" THEN AIOrder[(AIdx(a) % Len(AIOrder)) + 1]
                 ELSE AIOrder[IF AIdx(a) = 1 THEN Len(AIOrder) ELSE AIdx(a) - 1]

BrokenAIKey == \E d \in {"left", "right"} :
    /\ phase = "open"
    /\ ai' = WrappedAI(ai, d)
    /\ menuAI' = ai'
    /\ hovered' = shownOf[ai']
    /\ keyed' = TRUE
    /\ chosen' = None
    /\ UNCHANGED <<phase, moving, decided, shownOf, home>>
    /\ Did(IF d = "left" THEN "aileft" ELSE "airight", "off")

BrokenSpec == Init /\ [][NextWithAll(Press, Move, Lift, Key, Command, BrokenAIKey, Follow)]_vars
=============================================================================
