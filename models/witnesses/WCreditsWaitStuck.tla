------------------------- MODULE WCreditsWaitStuck -------------------------
\* Reversed witness: what came during a provider's stated wait (a wake, a bus message) is kept and never sent once the
\* wait passes ("stuck"), under the same fairness as WaitLiveSpec. HeldDeliversAfterWait must reject it.
EXTENDS OutOfCredits

BrokenSpec ==
    /\ Init /\ [][NextWith("stuck")]_vars
    /\ WF_vars(WaitPasses /\ MailKept)
    /\ WF_vars(ResetPasses /\ MailKept)
    /\ WF_vars(Error /\ MailKept)
    /\ SF_vars(DeliverWith("stuck") /\ MailKept)
BrokenStuck == HeldDeliversAfterWait
=============================================================================
