------------------------- MODULE WCreditsWaitSent -------------------------
\* Reversed witness: a turn the person did not type opens while the wait a provider stated with a rate limit or an
\* overload is ahead ("waitsent"), as the server did before that wait was held. NothingSentWhileHeld must reject it.
EXTENDS OutOfCredits

BrokenSpec == Init /\ [][NextWith("waitsent") /\ Bounded']_vars
BrokenWaitSent == NothingSentWhileHeld
=============================================================================
