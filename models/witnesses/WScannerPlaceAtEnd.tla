------------------------- MODULE WScannerPlaceAtEnd -------------------------
\* Reversed witness: the scanner drawn last whatever is queued (the strip out of
\* the flow at the column's foot, as before the setting), so the bubbles the AI
\* has not read stand above it. AboveUnread must reject it.
EXTENDS ScannerPlace

AtEnd(s, q, n, h) == TailOrder("end", q, n, h)

BrokenNext == (Next /\ ~Frame) \/ FrameWith(SpotRule, AtEnd)

BrokenSpec == Init /\ [][BrokenNext]_vars
=============================================================================
