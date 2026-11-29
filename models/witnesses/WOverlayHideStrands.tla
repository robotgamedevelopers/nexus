------------------------- MODULE WOverlayHideStrands -------------------------
\* Reversed witness: the bug of 2026-11-29. The hide only orders the panel out (Prax setVisible, orderOut) and gives
\* the keyboard back to no app, so after Escape, Command-Q or the hotkey Safari is frontmost without the keyboard
\* until clicked. HideReturnsKeyboard must reject it.
EXTENDS Overlay

StrandingHotkey ==
    LET a == IF visible /\ active THEN "Hide" ELSE "Show" IN
    /\ \E granted \in BOOLEAN : CarryWith(a, granted, FALSE)
    /\ Arm(a)
    /\ keyed' = FALSE
    /\ Did("hotkey", a)

StrandingEscape ==
    LET a == IF visible THEN "Hide" ELSE "None" IN
    /\ CarryWith(a, FALSE, FALSE)
    /\ Arm(a)
    /\ keyed' = IF a = "None" THEN keyed ELSE FALSE
    /\ Did("escape", a)

BrokenSpec == Init /\ [][NextWith(StrandingHotkey, StrandingEscape, Observe, KeyCheck)]_vars
=============================================================================
