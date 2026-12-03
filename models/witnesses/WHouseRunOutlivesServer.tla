--------------------- MODULE WHouseRunOutlivesServer ---------------------
\* Reversed witness: the server stops and leaves its run going (its own process group, nothing to end it), as every
\* nexus-server did until 2026-12-03 (mini-m5: 491 runs behind their servers). NoRunWithoutServer must reject it.
EXTENDS MCHousekeeping

LeavesItsRun ==
    /\ up /\ stops < StopsBound
    /\ up' = FALSE /\ stops' = stops + 1
    /\ UNCHANGED <<phase, pending, dry, low, why, scheduled, last>> /\ UNCHANGED world

BrokenSpec == Init /\ [][NextStop(Scan, Claim, Start, LeavesItsRun)]_vars
=============================================================================
