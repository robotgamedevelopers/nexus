--------------------- MODULE WCoreOverlayRefusedKept ---------------------
\* Reversed witness: the key check never hides, so a show without the keyboard stays up over other apps. RefusedShowHides must reject it.
EXTENDS CoreOverlay

BrokenKeyCheck ==
    /\ armed /\ armed' = FALSE /\ keyed' = (visible /\ active)
    /\ UNCHANGED <<visible, active, veiled, fading, prior>>
    /\ Did("keycheck", "None")

BrokenSpec == Init /\ [][NextWith(Hotkey, Escape, Observe, BrokenKeyCheck, Switch, Reveal)]_vars
=============================================================================
