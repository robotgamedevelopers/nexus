------------------------- MODULE WOverlaySwitchKept -------------------------
\* Reversed witness: the app switcher hides nothing, the bug of 2026-12-02 (Command-Tab left the overlay up, and focus
\* protection took the keyboard back). SwitchedIsHidden must reject it.
EXTENDS Overlay

BrokenSwitch ==
    /\ UNCHANGED <<visible, active, keyed, armed, prior>>
    /\ Did("switch", "None")

BrokenSpec == Init /\ [][NextWithSwitch(Hotkey, Escape, Observe, KeyCheck, BrokenSwitch)]_vars
=============================================================================
