------------------- MODULE WCoreOverlaySwitchGivesBack -------------------
\* Reversed witness: the app switcher's hide gives the keyboard to the app from before, not to the one the person picks. SwitchKeepsKeyboard must reject it.
EXTENDS CoreOverlay

BrokenSwitch == visible /\ HideWith(FALSE, TRUE) /\ Did("switch", "Hide")

BrokenSpec == Init /\ [][NextWith(Hotkey, Escape, Observe, KeyCheck, BrokenSwitch, Reveal)]_vars
=============================================================================
