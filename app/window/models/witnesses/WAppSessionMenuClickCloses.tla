--------------------- MODULE WAppSessionMenuClickCloses ---------------------
\* Reversed witness: the old press-and-hold menu, which a lift off its rows always closed, so a click on the tab never
\* left it open (owner, 2026-12-04: "it should be the click when the tab is already selected"). AClickLeavesItOpen must
\* reject it.
EXTENDS AppSessionMenu

BrokenLift == \E at \in Places :
    /\ moving' = FALSE
    /\ CASE phase = "held" /\ at \in Rows -> chosen' = at /\ Close
         [] phase = "held" -> chosen' = None /\ Close
         [] phase = "tabmove" -> chosen' = None /\ phase' = "closed" /\ UNCHANGED <<hovered, decided>>
         [] OTHER -> chosen' = None /\ UNCHANGED <<phase, hovered, decided>>
    /\ Did("lift", at)

BrokenSpec == Init /\ [][NextWith(Press, Move, BrokenLift, Key)]_vars
=============================================================================
