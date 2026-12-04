----------------------- MODULE WSessionMenuArrowsWrap -----------------------
\* Reversed witness, the arrows' arithmetic: Down from the last row wraps to the top and Up from the top to the last.
\* ArrowsStepOneRow must reject it.
EXTENDS SessionMenu

Wrap(k) == IF hovered = None THEN Order[1]
           ELSE IF k = "down" THEN Order[(Idx(hovered) % Len(Order)) + 1]
           ELSE Order[IF Idx(hovered) = 1 THEN Len(Order) ELSE Idx(hovered) - 1]

BrokenKey == \E k \in Keys :
    /\ moving' = FALSE
    /\ IF phase = "open"
         THEN CASE k \in {"up", "down"} -> hovered' = Wrap(k) /\ chosen' = None /\ UNCHANGED <<phase, decided>>
                [] k = "enter" -> chosen' = hovered /\ Close
                [] OTHER -> chosen' = None /\ Close
         ELSE chosen' = None /\ UNCHANGED <<phase, hovered, decided>>
    /\ Did(k, "off")

BrokenSpec == Init /\ [][NextWith(Press, Move, Lift, BrokenKey)]_vars
=============================================================================
