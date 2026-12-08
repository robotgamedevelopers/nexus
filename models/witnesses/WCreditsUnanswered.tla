------------------------- MODULE WCreditsUnanswered -------------------------
\* Reversed witness: a lookup's end leaves the /usage waiting on it unanswered ("unanswered": the hub that forgot the
\* answers waiting on a lookup, so the person who asked is never answered). AnswerWaitsOnLookup must reject it.
EXTENDS OutOfCredits

BrokenSpec == Init /\ [][NextWith("unanswered") /\ Bounded']_vars
BrokenUnanswered == AnswerWaitsOnLookup
=============================================================================
