------------------------ MODULE WRoughEdgeNeverTold ------------------------
\* Reversed witness: the pass never hands the hub a tell (a report is kept, the fix lands, and the AI is never
\* told). Told must reject it.
EXTENDS RoughEdge

Quiet ==
    \/ \E a \in AIs, e \in Edges : Report(a, e) \/ Record(a, e)
    \/ Crash
    \/ \E b \in Builds : Start(b)

BrokenSpec == Init /\ [][Quiet]_vars /\ WF_vars(\E b \in Builds : Start(b))
=============================================================================
