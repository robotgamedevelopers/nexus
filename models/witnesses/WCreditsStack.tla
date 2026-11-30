--------------------------- MODULE WCreditsStack ---------------------------
\* Reversed witness: a second limit while out adds a second bubble ("stack"). OneBubble must reject it.
EXTENDS OutOfCredits

BrokenSpec == Init /\ [][NextWith("stack") /\ Bounded']_vars
BrokenOne == OneBubble
=============================================================================
