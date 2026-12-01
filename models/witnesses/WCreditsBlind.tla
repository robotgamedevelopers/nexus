--------------------------- MODULE WCreditsBlind ---------------------------
\* Reversed witness: the server before the check at a switch ("blind"): a session switched to an account known to be
\* out showed nothing until a prompt reached the limit. FreshOutIsShown must reject it.
EXTENDS OutOfCredits

BrokenSpec == Init /\ [][NextWith("blind") /\ Bounded']_vars
BrokenBlind == FreshOutIsShown
=============================================================================
