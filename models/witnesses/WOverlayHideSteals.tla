------------------------- MODULE WOverlayHideSteals -------------------------
\* Reversed witness: every hide activates the app from before, also the frame's hide after Command-Tab or a click on
\* another app, which takes the keyboard from the app the person chose. HideKeepsOthers must reject it.
EXTENDS Overlay

StealingObserve ==
    LET a == IF visible /\ ~active /\ keyed THEN "Hide" ELSE "None" IN
    /\ IF a = "Hide" THEN visible' = FALSE /\ active' = FALSE /\ prior' = TRUE
                     ELSE UNCHANGED <<visible, active, prior>>
    /\ Arm(a)
    /\ keyed' = (visible /\ active)
    /\ Did("observe", a)

BrokenSpec == Init /\ [][NextWith(Hotkey, Escape, StealingObserve, KeyCheck)]_vars
=============================================================================
