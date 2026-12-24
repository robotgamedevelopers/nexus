----------------------- MODULE WAppSessionMenuArrowsWrap -----------------------
\* Reversed witness, the arrows' arithmetic with WrapRows off, as shipped: Down on the last row goes to the top and Up on
\* the top to the last (owner, 2026-12-04: "maybe it should not wrap. yes."). ArrowsClampUnlessWrap must reject it.
EXTENDS AppSessionMenu

WrapStep(k) == Wrapped(hovered, k)

BrokenKey == \E k \in Keys :
    /\ moving' = FALSE
    /\ IF phase = "open"
         THEN CASE k \in {"up", "down"} -> hovered' = WrapStep(k) /\ chosen' = None /\ UNCHANGED <<phase, decided>>
                [] k = "enter" -> chosen' = hovered /\ Close
                [] k = "other" -> chosen' = None /\ UNCHANGED <<phase, hovered, decided>>
                [] OTHER -> chosen' = None /\ Close
         ELSE chosen' = None /\ UNCHANGED <<phase, hovered, decided>>
    /\ Did(k, "off")

BrokenSpec == Init /\ [][NextWith(Press, Move, Lift, BrokenKey)]_vars
=============================================================================
