------------------------ MODULE WReloadRetrySeenFirst ------------------------
\* Reversed witness: an install is marked seen before it is tried, so a try that fails is never made again (the window
\* before 2026-11-30). GivesUpOnlyAtMax must reject it.
EXTENDS ReloadRetry

BrokenEnd(outcome) ==
    /\ st = "trying"
    /\ st' = CASE outcome = "loaded" -> "loaded"
               [] outcome = "incompatible" -> "incompatible"
               [] OTHER -> "givenup"
    /\ UNCHANGED <<installed, installs, rev, marker, attempts>>

BrokenSpec == Init /\ [][NextWith(BrokenEnd)]_vars
=============================================================================
