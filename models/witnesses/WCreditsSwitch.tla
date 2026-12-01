--------------------------- MODULE WCreditsSwitch ---------------------------
\* Reversed witness: a switch of account keeps the old account's credits ("kept": Supervisor::setAccount before it),
\* so the red bubble and the hold stay on the new account. AccountNamed must reject it.
EXTENDS OutOfCredits

BrokenSpec == Init /\ [][NextWith("kept") /\ Bounded']_vars
BrokenSwitch == AccountNamed
=============================================================================
