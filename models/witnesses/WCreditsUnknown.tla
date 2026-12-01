--------------------------- MODULE WCreditsUnknown ---------------------------
\* Reversed witness: a lookup that failed, or said neither, paints the bubble ("unknownpaints"): a false "Out of
\* credits". ShownIsKnownOut must reject it.
EXTENDS OutOfCredits

BrokenSpec == Init /\ [][NextWith("unknownpaints") /\ Bounded']_vars
BrokenUnknown == ShownIsKnownOut
=============================================================================
