-------------------- MODULE WCoreOverlayKeyBeforeFrame --------------------
\* Reversed witness: a show gives the keyboard to the window before nexus's frame is on it, so keys go to a window nobody sees. NoKeyWhileVeiled must reject it.
EXTENDS CoreOverlay

BrokenHotkey ==
    /\ ~visible /\ ~fading
    /\ visible' = TRUE /\ veiled' = TRUE /\ UNCHANGED <<keyed, fading>>
    /\ \E granted \in BOOLEAN : GiveKeyboard(granted)
    /\ Did("hotkey", "Show")

BrokenSpec == Init /\ [][NextWith(BrokenHotkey, Escape, Observe, KeyCheck, Switch, Reveal)]_vars
=============================================================================
