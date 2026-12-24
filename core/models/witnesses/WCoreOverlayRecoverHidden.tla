-------------------- MODULE WCoreOverlayRecoverHidden --------------------
\* Reversed witness: focus recovery without its visibility guard, so a hidden overlay takes the keyboard back. NoKeyWhileHidden must reject it.
EXTENDS CoreOverlay

HiddenRestore ==
    /\ ~visible /\ active' = TRUE /\ prior' = FALSE
    /\ UNCHANGED <<visible, keyed, armed, veiled, fading>>
    /\ Did("restore", "None")

BrokenSpec == Init /\ [][Next \/ HiddenRestore]_vars
=============================================================================
