--------------------- MODULE WCoreOverlayHideStrands ---------------------
\* Reversed witness: the hide orders the window out and gives the keyboard to no app, so the app from before waits for a click. HideReturnsKeyboard must reject it.
EXTENDS CoreOverlay

StrandingEscape ==
    /\ visible
    /\ HideWith(FALSE, FALSE) /\ Did("escape", "Hide")

BrokenSpec == Init /\ [][NextWith(Hotkey, StrandingEscape, Observe, KeyCheck, Switch, Reveal)]_vars
=============================================================================
