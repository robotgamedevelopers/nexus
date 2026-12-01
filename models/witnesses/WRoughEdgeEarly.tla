------------------------- MODULE WRoughEdgeEarly -------------------------
\* Reversed witness: the receipt is given when the report is written, before it is durable (fsync), and a crash
\* then loses it. NeverLost must reject it.
EXTENDS RoughEdge

ReportEarly(a, e) ==
    /\ running /= "down"
    /\ pend' = pend \cup {<<a, e>>} /\ receipts' = receipts \cup {<<a, e>>}
    /\ UNCHANGED <<running, starts, disk, delivered, tells, recorded>>

Flush ==
    /\ pend /= {}
    /\ disk' = disk \cup pend /\ pend' = {}
    /\ UNCHANGED <<running, starts, receipts, delivered, tells, recorded>>

BrokenSpec == Init /\ [][Next \/ Flush \/ \E a \in AIs, e \in Edges : ReportEarly(a, e)]_vars
=============================================================================
