--------------------------- MODULE WCreditsTrying ---------------------------
\* Reversed witness: while out of credits and a turn tries to run ("trying": the rule before 2026-12-06), the "Out of
\* credits" bubble stayed up and no working cursor was drawn, leaving the session looking stuck while it booted or ran
\* tools. TryingIsBlue must reject it.
EXTENDS OutOfCredits

BrokenSpec == Init /\ [][NextWith("trying") /\ Bounded']_vars
BrokenTrying == TryingIsBlueWith("trying")
=============================================================================
