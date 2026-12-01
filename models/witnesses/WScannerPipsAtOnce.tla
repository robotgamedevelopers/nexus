------------------------- MODULE WScannerPipsAtOnce -------------------------
\* Reversed witness: the pips shown are the agents seen, at once (the window before 2026-11-30), so an agent that
\* comes and goes within a frame or two shows a pip and takes it away: a flicker. PipsLasted must reject it.
EXTENDS ScannerExtent

SeeAtOnce(n) ==
    /\ n \in Lamps
    /\ n # raw
    /\ raw' = n
    /\ above' = [k \in Lamps |-> IF k <= Min(raw, n) THEN above[k] ELSE 0]
    /\ count' = n
    /\ since' = 0
    /\ UNCHANGED <<ext, head, frame>>

BrokenSpec == Init /\ [][Tick \/ \E n \in Lamps : SeeAtOnce(n)]_vars
=============================================================================
