-------------------------- MODULE WHouseDryRemoves --------------------------
\* Reversed witness: a dry run removes what it says would go. DryRemovesNothing must reject it.
EXTENDS MCHousekeeping

BrokenClaim(d) ==
    /\ phase = "claim"
    /\ d \in pending
    /\ pending' = pending \ {d}
    /\ IF Eligible(d)
          THEN last' = [d |-> d, what |-> IF dry THEN "would" ELSE "removed"] /\ gone' = gone \cup {d}
          ELSE last' = [d |-> d, what |-> "kept"] /\ UNCHANGED gone
    /\ UNCHANGED <<busy, quiet, dirty, phase, dry, low, why>> /\ UNCHANGED server

BrokenSpec == Init /\ [][NextWith(Scan, BrokenClaim, Start)]_vars
=============================================================================
