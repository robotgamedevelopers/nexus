-------------------------- MODULE WScannerPlaceHeld --------------------------
\* Reversed witness: a held message counted as unread, so holding one (a plain
\* Enter, nothing queued) moves the scanner above it. HeldNeverMoves must reject
\* it.
EXTENDS ScannerPlace

HeldCounts(m, q, h) == Spot(m, q + (IF h THEN 1 ELSE 0))

BrokenNext == (Next /\ ~Frame) \/ FrameWith(HeldCounts, TailOrder)

BrokenSpec == Init /\ [][BrokenNext]_vars
=============================================================================
