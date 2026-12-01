------------------------- MODULE WScannerPlaceBlank -------------------------
\* Reversed witness: the lamps hidden while they move (the strip taken out at
\* the old spot and drawn again at the new one once the glide is over), so a
\* round draws no scanner. OneScanner must reject it.
EXTENDS ScannerPlace

BlankFrame ==
    LET s == Spot(marks, queued) IN
    /\ spot' = s
    /\ left' = IF reduced THEN 0
               ELSE IF s # spot THEN Frames
               ELSE IF left > 0 THEN left - 1 ELSE 0
    /\ tail' = IF left' > 0 THEN Bubbles(TailOrder(s, queued, sending, held))
               ELSE TailOrder(s, queued, sending, held)
    /\ fresh' = TRUE
    /\ UNCHANGED <<queued, sending, held, marks, reduced>>

BrokenNext == (Next /\ ~Frame) \/ BlankFrame

BrokenSpec == Init /\ [][BrokenNext]_vars
=============================================================================
