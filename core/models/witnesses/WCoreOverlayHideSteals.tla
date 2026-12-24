---------------------- MODULE WCoreOverlayHideSteals ----------------------
\* Reversed witness: the frame's hide activates the app from before, taking the keyboard from the app the person chose. HideKeepsOthers must reject it.
EXTENDS CoreOverlay

StealingObserve ==
    /\ visible /\ ~veiled /\ ~active /\ keyed
    /\ visible' = FALSE /\ keyed' = FALSE /\ armed' = FALSE /\ prior' = TRUE
    /\ UNCHANGED <<active, veiled, fading>>
    /\ Did("observe", "Hide")

BrokenSpec == Init /\ [][NextWith(Hotkey, Escape, StealingObserve, KeyCheck, Switch, Reveal)]_vars
=============================================================================
