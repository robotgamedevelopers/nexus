------------------------ MODULE WOverlayRecoverHidden ------------------------
\* Reversed witness: focus recovery (platform.h protectOverlayFocus) without its visibility guard, so after a hide the
\* hidden panel takes the keyboard back from the app it was given to. NoKeyWhileHidden must reject it.
EXTENDS Overlay

HiddenRestore ==
    /\ ~visible /\ ~active
    /\ active' = TRUE
    /\ prior' = FALSE
    /\ UNCHANGED <<visible, keyed, armed>>
    /\ Did("restore", "None")

BrokenSpec == Init /\ [][Next \/ HiddenRestore]_vars
=============================================================================
