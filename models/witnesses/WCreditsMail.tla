--------------------------- MODULE WCreditsMail ---------------------------
\* Reversed witness: another AI's message goes into the turn that checks an account out of credits ("mailout"; Emma,
\* 2026-12-12: 28 messages written into her check turn, each answered "Your AI credits balance is too low to
\* continue."). NothingSentWhileHeld must reject it.
EXTENDS OutOfCredits

BrokenSpec == Init /\ [][NextWith("mailout") /\ Bounded']_vars
BrokenMail == NothingSentWhileHeld
=============================================================================
