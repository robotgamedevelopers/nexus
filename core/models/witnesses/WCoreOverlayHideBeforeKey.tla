-------------------- MODULE WCoreOverlayHideBeforeKey --------------------
\* Reversed witness: a frame hides any shown overlay without the keyboard, so one is hidden before the keyboard arrives. NoHideBeforeKey must reject it.
EXTENDS CoreOverlay

BrokenObserve ==
    /\ visible /\ ~veiled /\ ~active
    /\ Hide(FALSE) /\ Did("observe", "Hide")

BrokenSpec == Init /\ [][NextWith(Hotkey, Escape, BrokenObserve, KeyCheck, Switch, Reveal)]_vars
=============================================================================
