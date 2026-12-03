--------------------------- MODULE WHouseOutside ---------------------------
\* Reversed witness: a run judges a directory without asking whether it is inside a managed root, so a build tree
\* outside them all (the person's own, another program's) is removed. NothingOutside must reject it.
EXTENDS MCHousekeeping

BrokenEligible(d) == d \notin gone /\ quiet[d] /\ ~busy[d] /\ (Kind[d] \in Regenerable \/ (CloneOK(d) /\ ClonesRemove))

BrokenSpec == Init /\ [][NextWith(ScanBy(BrokenEligible, Listable), LAMBDA d : ClaimBy(BrokenEligible, Listable, d),
                                   Start)]_vars
=============================================================================
