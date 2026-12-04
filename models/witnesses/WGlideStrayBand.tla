------------------------------ MODULE WGlideStrayBand ------------------------------
\* Reversed witness: a key during a finger's drag past an end ends the pan but keeps its band, which then stands with
\* nothing to take it back. NoStrayBand must reject it.
EXTENDS MCGlide

KeyKeeps(d) == EventBandWith(Clamp, d, "key", over)

BrokenSpec == Init /\ [][NextWith(Press, KeyKeeps, Wheel, Release, Frame, Interrupt)]_vars
=============================================================================
