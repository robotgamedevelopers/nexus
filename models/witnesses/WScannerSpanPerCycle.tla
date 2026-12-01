------------------------ MODULE WScannerSpanPerCycle ------------------------
\* Reversed witness: the range the head crosses is the pips shown at the cycle's start, held for the whole cycle (the
\* window before 2026-11-30, ScannerSpans), so a pip added while the head sweeps right is not reached: it turns one
\* short. TurnsAtLastLamp must reject it.
EXTENDS ScannerExtent

HeldForTheCycle(e, s) ==
    /\ e \in Unit..(MaxLamps * Unit)
    /\ e = IF (frame + 1) % Cycle = 0 THEN Target ELSE ext

BrokenSpec == Init /\ [][TickWith(HeldForTheCycle) \/ Show \/ \E n \in Lamps : See(n)]_vars
=============================================================================
