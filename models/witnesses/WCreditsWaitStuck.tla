------------------------- MODULE WCreditsWaitStuck -------------------------
\* Reversed witness: what came during a provider's stated wait (a wake, a bus message) is kept and never sent once the
\* wait passes ("stuck"), under the same fairness as WaitLiveSpec. HeldDeliversAfterWait must reject it.
EXTENDS OutOfCredits

BrokenSpec ==
    /\ Init /\ [][NextWith("stuck")]_vars
    /\ WF_vars(waits /\ ~waits' /\ TimeWith("stuck"))
    /\ WF_vars(held /\ ~held' /\ TimeWith("stuck"))
    /\ WF_vars(open /\ ~open' /\ NextWith("stuck"))
    /\ SF_vars(DeliverWith("stuck"))
BrokenStuck == HeldDeliversAfterWait
=============================================================================
