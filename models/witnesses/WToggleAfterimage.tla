-------------------------- MODULE WToggleAfterimage --------------------------
\* Reversed witness: a hide whose fade ends without taking the window off the screen, so it stays there unseen and
\* part of the screen (as AppKit's default order-out left the panel on screen, fading, for 337 ms after nexus had hidden
\* it, 2026-11-30). StillIsWhole must reject it.
EXTENDS ToggleMotion

BrokenOut ==
    \E l \in 0..level :
        /\ level' = l
        /\ phase' = IF l = 0 THEN "still" ELSE "out"
        /\ UNCHANGED onScreen

BrokenSpec == Init /\ [][NextWith(Show, Reveal, FrameWith(BrokenOut))]_vars
=============================================================================
