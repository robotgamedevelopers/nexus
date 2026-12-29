------------------------- MODULE WCreditsOldAnswer --------------------------
\* Reversed witness: a /usage that started a lookup was answered at once from an old reading ("oldanswer": the hub that
\* waited only with no reading to show, so the first card was stale and the person asked again for the true one; Glenn,
\* 2026-12-28). UsageWaits must reject it.
EXTENDS OutOfCredits

BrokenSpec == Init /\ [][NextWith("oldanswer") /\ Bounded']_vars
=============================================================================
