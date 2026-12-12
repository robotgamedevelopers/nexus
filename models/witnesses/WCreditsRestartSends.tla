----------------------- MODULE WCreditsRestartSends -----------------------
\* Reversed witness: the person's restart while the account is out of credits with a reset time ahead lifts the
\* credits' hold, and the new driver is sent the server's "Please continue" before the reset ("restartsends").
\* NothingSentWhileHeld must reject it.
EXTENDS OutOfCredits

BrokenSpec == Init /\ [][NextWith("restartsends") /\ Bounded']_vars
BrokenRestartSends == NothingSentWhileHeld
=============================================================================
