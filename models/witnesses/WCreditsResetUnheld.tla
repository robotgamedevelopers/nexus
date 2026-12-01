------------------------ MODULE WCreditsResetUnheld ------------------------
\* Reversed witness: the same lost reset time ("lost") ends the hold before the time the harness gave, so wakes, bus
\* messages, goal reminders and recoveries go to the account again. HeldWhileAhead must reject it.
EXTENDS OutOfCredits

BrokenSpec == Init /\ [][NextWith("lost") /\ Bounded']_vars
BrokenHeld == HeldWhileAhead
=============================================================================
