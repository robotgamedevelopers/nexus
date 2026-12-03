-------------------------- MODULE WCreditsModelOut --------------------------
\* Reversed witness: Fable's own limit read as the account's usage limit ("modelout": the driver before it took "You're
\* out of usage credits. Switch to another model to continue." for the account's), so the account is out, pinned and
\* red on every model (Glenn, 2026-12-02). NoAccountOutForModel must reject it.
EXTENDS OutOfCredits

BrokenSpec == Init /\ [][NextWith("modelout") /\ Bounded']_vars
BrokenModelOut == NoAccountOutForModel
=============================================================================
