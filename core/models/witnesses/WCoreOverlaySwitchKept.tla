---------------------- MODULE WCoreOverlaySwitchKept ----------------------
\* Reversed witness: the app switcher hides nothing. SwitchedIsHidden must reject it.
EXTENDS CoreOverlay

BrokenSwitch == UNCHANGED state /\ Did("switch", "None")

BrokenSpec == Init /\ [][NextWith(Hotkey, Escape, Observe, KeyCheck, BrokenSwitch, Reveal)]_vars
=============================================================================
