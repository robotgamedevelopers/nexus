------------------------------ MODULE WTouchPanCaughtLeaks ------------------------------
\* Reversed witness: the finger that stopped a coast has its lift passed on, so stopping a coast taps whatever lies under
\* the finger. CaughtTakesItsFinger must reject it.
EXTENDS MCTouchPan

BrokenSpec == Init /\ [][NextWith("caught-leaks")]_vars
=============================================================================
