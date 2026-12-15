--------------------------- MODULE WHouseAIClone ---------------------------
\* Reversed witness: a run judges a clone by git whoever may write it, so a clean, pushed clone an AI may write is
\* listed and, with whole clones on, removed. KeepsAIClones must reject it.
EXTENDS MCHousekeeping

BrokenCloneOK(d) == Kind[d] = "clone" /\ ~dirty[d]
BrokenEligible(d) == Free(d) /\ (Kind[d] \in Regenerable \/ (BrokenCloneOK(d) /\ ClonesRemove))
BrokenListable(d) == Free(d) /\ BrokenCloneOK(d) /\ ~ClonesRemove

BrokenSpec == Init /\ [][NextWith(ScanBy(BrokenEligible, BrokenListable),
                                   LAMBDA d : ClaimBy(BrokenEligible, BrokenListable, d), Start)]_vars
=============================================================================
