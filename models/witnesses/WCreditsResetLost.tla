------------------------- MODULE WCreditsResetLost -------------------------
\* Reversed witness: a later usage limit that gives no reset time writes "none" over the time the harness gave before
\* ("lost": Credits::limitReported before it, which set reported_ = resetAt.value_or(0)), so the bubble loses its
\* "Resets at" line and the hold ends while the time has not come. ResetKept must reject it.
EXTENDS OutOfCredits

BrokenSpec == Init /\ [][NextWith("lost") /\ Bounded']_vars
BrokenKept == ResetKept
=============================================================================
