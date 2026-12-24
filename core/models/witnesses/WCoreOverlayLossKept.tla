----------------------- MODULE WCoreOverlayLossKept -----------------------
\* Reversed witness: a frame never hides the overlay, so after a click on another app it stays up without the keyboard. LossHides must reject it.
EXTENDS CoreOverlay

BrokenObserve ==
    /\ visible /\ ~veiled
    /\ keyed' = (active \/ keyed) /\ UNCHANGED <<visible, active, armed, veiled, fading, prior>>
    /\ Did("observe", "None")

BrokenSpec == Init /\ [][NextWith(Hotkey, Escape, BrokenObserve, KeyCheck, Switch, Reveal)]_vars
=============================================================================
