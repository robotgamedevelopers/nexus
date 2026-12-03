--------------------------- MODULE WHouseUnpushed ---------------------------
\* Reversed witness: whole clones are on, and a clone is judged by its age and use alone, so one with uncommitted,
\* stashed or unpushed work is removed. RemovesOnlySafe must reject it.
EXTENDS MCHousekeeping

BrokenEligible(d) == Free(d) /\ (Kind[d] \in Regenerable \/ Kind[d] = "clone")
NoList(d) == FALSE

BrokenSpec == Init /\ [][NextWith(ScanBy(BrokenEligible, NoList), LAMBDA d : ClaimBy(BrokenEligible, NoList, d),
                                   Start)]_vars
=============================================================================
