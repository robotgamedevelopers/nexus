----------------------- MODULE WRoughEdgeWrongBuild -----------------------
\* Reversed witness: a tell is owed because the edge was listed as fixed by some build (the newest, or one the record
\* saw), not by the build the server runs: after a roll back an AI is told "fixed" by a build without the fix.
\* ToldOnlyIfFixed must reject it.
EXTENDS RoughEdge

DeliverAnyBuild(a, e) ==
    /\ running /= "down" /\ e \in UNION {Lists(b) : b \in Builds}
    /\ <<a, e>> \in disk /\ <<a, e>> \notin recorded /\ delivered[<<a, e>>] = 0
    /\ delivered' = [delivered EXCEPT ![<<a, e>>] = @ + 1]
    /\ tells' = tells \cup {<<a, e, running>>}
    /\ UNCHANGED <<running, starts, disk, pend, receipts, recorded>>

BrokenSpec == Init /\ [][Next \/ \E a \in AIs, e \in Edges : DeliverAnyBuild(a, e)]_vars
=============================================================================
