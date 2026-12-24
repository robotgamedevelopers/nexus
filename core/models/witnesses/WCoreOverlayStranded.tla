----------------------- MODULE WCoreOverlayStranded -----------------------
\* Reversed witness: neither a frame nor the key check hides the overlay, so it stands over other apps for good. NeverStranded must reject it.
EXTENDS CoreOverlay

BrokenObserve ==
    /\ visible /\ ~veiled
    /\ keyed' = (active \/ keyed) /\ UNCHANGED <<visible, active, armed, veiled, fading, prior>>
    /\ Did("observe", "None")

BrokenKeyCheck ==
    /\ armed /\ armed' = FALSE /\ keyed' = (visible /\ active)
    /\ UNCHANGED <<visible, active, veiled, fading, prior>>
    /\ Did("keycheck", "None")

BrokenSpec == Init /\ [][NextWith(Hotkey, Escape, BrokenObserve, BrokenKeyCheck, Switch, Reveal)]_vars
    /\ WF_vars(BrokenObserve) /\ WF_vars(BrokenKeyCheck) /\ WF_vars(Reveal) /\ WF_vars(FadeEnd)
=============================================================================
