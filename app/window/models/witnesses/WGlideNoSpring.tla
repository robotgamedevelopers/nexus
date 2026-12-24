------------------------------ MODULE WGlideNoSpring ------------------------------
\* Reversed witness: a finger let go past an end ends the pan, and no spring takes the page back: the band stands.
\* LetGoSprings must reject it.
EXTENDS MCGlide

BrokenSpec == Init /\ [][NextFull(Press, Key, Wheel, Release, Frame, Interrupt, PanEndWith(FALSE))]_vars
=============================================================================
