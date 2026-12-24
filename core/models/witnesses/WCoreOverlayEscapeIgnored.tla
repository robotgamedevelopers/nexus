-------------------- MODULE WCoreOverlayEscapeIgnored --------------------
\* Reversed witness: Escape hides nothing. EscapeHides must reject it.
EXTENDS CoreOverlay

BrokenEscape == UNCHANGED state /\ Did("escape", "None")

BrokenSpec == Init /\ [][NextWith(Hotkey, BrokenEscape, Observe, KeyCheck, Switch, Reveal)]_vars
=============================================================================
