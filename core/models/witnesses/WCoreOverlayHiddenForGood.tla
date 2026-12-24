------------------ MODULE WCoreOverlayHiddenForGood ------------------
\* Reversed witness: v1's key check, which hides a refused show whether or not a press could bring it back.
\* RefusedShowStays must reject it.
EXTENDS CoreOverlay

BrokenKeyCheck == armed /\ visible /\ ~active /\ Hide(FALSE) /\ Did("keycheck", "Hide")

BrokenSpec == Init /\ [][NextWith(Hotkey, Escape, Observe, BrokenKeyCheck, Switch, Reveal)]_vars
=============================================================================
