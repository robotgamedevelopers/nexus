------------------- MODULE WCoreOverlayEscapeKeepsKeyed -------------------
\* Reversed witness: Escape hides the overlay but keeps the note that it had the keyboard. KeyedOnlyVisible must reject it.
EXTENDS CoreOverlay

BrokenEscape ==
    /\ visible
    /\ visible' = FALSE /\ active' = FALSE /\ armed' = FALSE /\ veiled' = FALSE
    /\ prior' = (prior \/ active) /\ UNCHANGED <<keyed, fading>>
    /\ Did("escape", "Hide")

BrokenSpec == Init /\ [][NextWith(Hotkey, BrokenEscape, Observe, KeyCheck, Switch, Reveal)]_vars
=============================================================================
