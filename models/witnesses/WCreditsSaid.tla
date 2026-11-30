--------------------------- MODULE WCreditsSaid ---------------------------
\* Reversed witness: a limit while out is told in the transcript ("said"). NothingSaidWhileOut must reject it.
EXTENDS OutOfCredits

BrokenSpec == Init /\ [][NextWith("said") /\ Bounded']_vars
BrokenSaid == NothingSaidWhileOut
=============================================================================
