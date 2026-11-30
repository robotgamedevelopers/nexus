--------------------------- MODULE WHelloNoRaise ---------------------------
\* Reversed witness: kinds added within one format, the format never raised (how View, TakeQueue and the rest came in
\* within 5), so the window's floor, its own format, admits the older server, which reads them as unknown and drops
\* them. NoSilentDrop must reject it.
EXTENDS Hello

WReleases == 1..4
WProto == [r \in WReleases |-> 5]
WWFloor == WProto
WSFloor == [r \in WReleases |-> 1]
WAdds == [r \in WReleases |-> CASE r = 1 -> {"send", "signin"}
                                [] r = 3 -> {"view", "takequeue"}
                                [] OTHER -> {}]
=============================================================================
