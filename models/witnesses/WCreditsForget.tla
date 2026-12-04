-------------------------- MODULE WCreditsForget ---------------------------
\* Reversed witness: the server before the credits book kept an account's out of credits in memory only, so a restart
\* while held cleared the hold, and the work it owed started at once on an account out of credits for days (Studio,
\* 2026-12-03: emma's Antigravity account). HoldOutlivesRestart must reject it.
EXTENDS OutOfCredits

BrokenSpec == Init /\ [][NextWith("forget") /\ Bounded']_vars
=============================================================================
