--------------------------- MODULE WCreditsSent ---------------------------
\* Reversed witness: a turn the person did not type opens while held ("sent"). NothingSentWhileHeld must reject it.
EXTENDS OutOfCredits

BrokenSpec == Init /\ [][NextWith("sent") /\ Bounded']_vars
BrokenSent == NothingSentWhileHeld
=============================================================================
