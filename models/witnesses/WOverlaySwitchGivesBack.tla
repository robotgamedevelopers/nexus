---------------------- MODULE WOverlaySwitchGivesBack ----------------------
\* Reversed witness: the app switcher's hide gives the keyboard back to the app from before the show, as a dismiss
\* does, taking it from the app the person picks. SwitchKeepsKeyboard must reject it.
EXTENDS Overlay

BrokenSwitch ==
    LET a == IF visible THEN "Hide" ELSE "None" IN
    /\ CarryWith(a, FALSE, TRUE)
    /\ Arm(a)
    /\ keyed' = IF a = "None" THEN keyed ELSE FALSE
    /\ Did("switch", a)

BrokenSpec == Init /\ [][NextWithSwitch(Hotkey, Escape, Observe, KeyCheck, BrokenSwitch)]_vars
=============================================================================
