-------------------------- MODULE WRoughEdgeTwice --------------------------
\* Reversed witness: the tell is delivered with no id the hub keeps it by, so a crash between the delivery and its
\* record has the next server tell the AI again. TellOnce must reject it.
EXTENDS RoughEdge

DeliverAgain(a, e) ==
    /\ running /= "down" /\ e \in Lists(running)
    /\ <<a, e>> \in disk /\ <<a, e>> \notin recorded /\ delivered[<<a, e>>] < 2
    /\ delivered' = [delivered EXCEPT ![<<a, e>>] = @ + 1]
    /\ tells' = tells \cup {<<a, e, running>>}
    /\ UNCHANGED <<running, starts, disk, pend, receipts, recorded>>

BrokenSpec == Init /\ [][Next \/ \E a \in AIs, e \in Edges : DeliverAgain(a, e)]_vars
=============================================================================
