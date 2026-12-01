--------------------------- MODULE WCreditsStale ---------------------------
\* Reversed witness: a lookup's result for the account the session has left paints its bubble ("stale": a result kept
\* per session and applied when it lands, as scrubbing a, b with a's answer arriving late would). BubbleOnItsAccount
\* must reject it.
EXTENDS OutOfCredits

BrokenSpec == Init /\ [][NextWith("stale") /\ Bounded']_vars
BrokenStale == BubbleOnItsAccount
=============================================================================
