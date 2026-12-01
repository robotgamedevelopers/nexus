------------------------- MODULE WCreditsWaitStuck -------------------------
\* Reversed witness: what came during a provider's stated wait (a wake, a bus message) is kept and never sent once the
\* wait passes ("stuck"). HeldDeliversAfterWait must reject it.
EXTENDS OutOfCredits

BrokenSpec == WaitLiveSpecWith("stuck")
BrokenStuck == HeldDeliversAfterWait
=============================================================================
