-------------------------- MODULE WHouseNoRecheck --------------------------
\* Reversed witness: a run removes what its scan listed without judging it again, so a directory a build started in
\* after the scan is removed under it. RemovesOnlySafe must reject it.
EXTENDS MCHousekeeping

BrokenClaim(d) ==
    /\ phase = "claim"
    /\ d \in pending
    /\ pending' = pending \ {d}
    /\ IF dry THEN last' = [d |-> d, what |-> "would"] /\ UNCHANGED gone
              ELSE last' = [d |-> d, what |-> "removed"] /\ gone' = gone \cup {d}
    /\ UNCHANGED <<busy, quiet, dirty, phase, dry, low, why>> /\ UNCHANGED server

BrokenSpec == Init /\ [][NextWith(Scan, BrokenClaim, Start)]_vars
=============================================================================
