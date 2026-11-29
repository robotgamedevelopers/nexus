----------------------- MODULE WOverlayEscapeIgnored -----------------------
\* Reversed witness: Escape hides nothing. EscapeHides must reject it.
EXTENDS Overlay

BrokenEscape ==
    /\ UNCHANGED <<visible, active, armed, keyed, prior>>
    /\ Did("escape", "None")

BrokenSpec == Init /\ [][NextWith(Hotkey, BrokenEscape, Observe, KeyCheck)]_vars
=============================================================================
