--------------------------- MODULE WBusStagePartial ---------------------------
\* Reversed witness: a cut delivery's staged part put in place (the file published before the line ended), so a
\* replay would find a different file, or the AI a part. NeverPartial must reject it.
EXTENDS BusBodyStaging

PlaceCut == /\ spilled /\ ~ended /\ ~acked
            /\ placed' = written
            /\ held' = 0 /\ written' = 0 /\ spilled' = FALSE
            /\ UNCHANGED <<n, ended, acked, cuts>>
BrokenSpec == Init /\ [][Next \/ PlaceCut]_vars
=============================================================================
