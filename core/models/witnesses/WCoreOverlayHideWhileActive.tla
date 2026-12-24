------------------- MODULE WCoreOverlayHideWhileActive -------------------
\* Reversed witness: a frame hides an overlay that has had the keyboard, whatever it has now. NoHideWhileActive must reject it.
EXTENDS CoreOverlay

BrokenObserve ==
    /\ visible /\ ~veiled
    /\ IF keyed THEN Hide(FALSE) /\ Did("observe", "Hide")
       ELSE keyed' = active /\ UNCHANGED <<visible, active, armed, veiled, fading, prior>> /\ Did("observe", "None")

BrokenSpec == Init /\ [][NextWith(Hotkey, Escape, BrokenObserve, KeyCheck, Switch, Reveal)]_vars
=============================================================================
