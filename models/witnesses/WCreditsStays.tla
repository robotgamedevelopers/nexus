--------------------------- MODULE WCreditsStays ---------------------------
\* Reversed witness: a turn answered keeps the bubble ("stays"). BubbleOnlyWhileOut must reject it.
EXTENDS OutOfCredits

BrokenSpec == Init /\ [][NextWith("stays") /\ Bounded']_vars
BrokenGone == BubbleOnlyWhileOut
=============================================================================
