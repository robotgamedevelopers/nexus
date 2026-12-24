------------------ MODULE WCoreOverlayHotkeyHidesUnkeyed ------------------
\* Reversed witness: the hotkey hides any visible overlay, so a press after it lost the keyboard hides it instead of showing it. HotkeyShows must reject it.
EXTENDS CoreOverlay

BrokenHotkey ==
    LET a == IF visible THEN "Hide" ELSE "Show" IN
    /\ IF a = "Hide" THEN Hide(TRUE) ELSE Show
    /\ Did("hotkey", a)

BrokenSpec == Init /\ [][NextWith(BrokenHotkey, Escape, Observe, KeyCheck, Switch, Reveal)]_vars
=============================================================================
