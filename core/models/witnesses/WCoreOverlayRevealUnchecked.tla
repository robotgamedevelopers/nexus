------------------- MODULE WCoreOverlayRevealUnchecked -------------------
\* Reversed witness: the reveal asks for the keyboard and arms no check that it came. UnkeyedIsChecked must reject it.
EXTENDS CoreOverlay

BrokenReveal ==
    /\ veiled /\ veiled' = FALSE
    /\ \E granted \in BOOLEAN : active' = granted /\ prior' = (prior /\ ~granted)
    /\ UNCHANGED <<visible, keyed, armed, fading>>
    /\ Did("reveal", "None")

BrokenSpec == Init /\ [][NextWith(Hotkey, Escape, Observe, KeyCheck, Switch, BrokenReveal)]_vars
=============================================================================
