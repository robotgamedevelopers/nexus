--------------------------- MODULE WCreditsBlocked ---------------------------
\* Reversed witness: a switch of account keeps the limit's hold on starting ("kept"), so the prompts the person queued
\* never go on the new account. BlockedOnlyByItsAccount must reject it.
EXTENDS OutOfCredits

BrokenSpec == Init /\ [][NextWith("kept") /\ Bounded']_vars
BrokenBlocked == BlockedOnlyByItsAccount
=============================================================================
