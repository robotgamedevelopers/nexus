--------------------------- MODULE WCreditsPastReset ---------------------------
\* Reversed witness: an "out" answer kept, and its bubble shown, after its reset time arrived ("pastreset": the reuse
\* time alone deciding). NoBubblePastReset must reject it (Glenn, 2026-12-01: "the exception being I think if the
\* account reset time has arrived!").
EXTENDS OutOfCredits

BrokenSpec == Init /\ [][NextWith("pastreset") /\ Bounded']_vars
BrokenPastReset == NoBubblePastReset
=============================================================================
