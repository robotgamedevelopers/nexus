------------------------- MODULE WCreditsWaitStuck -------------------------
\* Reversed witness: what came during a provider's stated wait (a wake, a bus message) is kept and never sent once the
\* wait passes ("stuck"), under the same fairness as WaitLiveSpec. HeldDeliversAfterWait must reject it.
EXTENDS OutOfCredits

BrokenSpec ==
    /\ Init /\ [][NextWith("stuck")]_vars
    /\ WF_vars(TimeWith("stuck") /\ waits /\ ~waits')
    /\ WF_vars(TimeWith("stuck") /\ held /\ ~held')
    /\ WF_vars(NextWith("stuck") /\ open /\ ~open')
    /\ SF_vars(DeliverWith("stuck"))
BrokenStuck == HeldDeliversAfterWait
=============================================================================
