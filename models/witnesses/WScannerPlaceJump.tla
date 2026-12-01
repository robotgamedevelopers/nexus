------------------------- MODULE WScannerPlaceJump -------------------------
\* Reversed witness: no glide, the lamps jump to the new spot in the round it
\* changes although motion is not reduced. GlideStarts must reject it.
EXTENDS ScannerPlace

JumpFrame ==
    /\ spot' = Spot(marks, queued)
    /\ left' = 0
    /\ tail' = TailOrder(spot', queued, sending, held)
    /\ fresh' = TRUE
    /\ UNCHANGED <<queued, sending, held, marks, reduced>>

BrokenNext == (Next /\ ~Frame) \/ JumpFrame

BrokenSpec == Init /\ [][BrokenNext]_vars
=============================================================================
