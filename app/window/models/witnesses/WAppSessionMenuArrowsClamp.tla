----------------------- MODULE WAppSessionMenuArrowsClamp -----------------------
\* Reversed witness, the arrows' arithmetic with WrapRows on (ui_flags session_menu_wrap_sessions true): Down on the last
\* row stays there and Up on the top stays there, a clamp the setting turns off. ArrowsClampUnlessWrap must reject it.
EXTENDS AppSessionMenu

Clamp(k) == IF hovered = None THEN Order[1]
            ELSE IF k = "down" THEN Order[Min(Idx(hovered) + 1, Len(Order))]
            ELSE Order[Max(Idx(hovered) - 1, 1)]

BrokenKey == \E k \in Keys :
    /\ moving' = FALSE
    /\ IF phase = "open"
         THEN CASE k \in {"up", "down"} -> hovered' = Clamp(k) /\ chosen' = None /\ UNCHANGED <<phase, decided>>
                [] k = "enter" -> chosen' = hovered /\ Close
                [] k = "other" -> chosen' = None /\ UNCHANGED <<phase, hovered, decided>>
                [] OTHER -> chosen' = None /\ Close
         ELSE chosen' = None /\ UNCHANGED <<phase, hovered, decided>>
    /\ Did(k, "off")

BrokenSpec == Init /\ [][NextWith(Press, Move, Lift, BrokenKey)]_vars
=============================================================================
