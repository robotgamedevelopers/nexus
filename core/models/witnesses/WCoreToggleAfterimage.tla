---------------------- MODULE WCoreToggleAfterimage ----------------------
\* Reversed witness: a fade ends without taking the window off the screen, as AppKit's own order-out did. StillIsWhole must reject it.
EXTENDS CoreToggleMotion

BrokenOut ==
    \E l \in 0..level : level' = l /\ phase' = (IF l = 0 THEN "still" ELSE "out") /\ UNCHANGED onScreen

BrokenSpec == Init /\ [][NextWith(Show, Reveal, FrameWith(BrokenOut))]_vars
=============================================================================
