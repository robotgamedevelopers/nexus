------------------------------ MODULE WTouchPanNoCancel ------------------------------
\* Reversed witness: a drag pans without cancelling its finger's press, so the window takes a press and a pan of the same
\* finger, and the drag selects as it scrolls. CancelBeforeBegin must reject it.
EXTENDS MCTouchPan

BrokenSpec == Init /\ [][NextWith("no-cancel")]_vars
=============================================================================
