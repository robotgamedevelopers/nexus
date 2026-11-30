--------------------------- MODULE WHelloNoFloor ---------------------------
\* Reversed witness: the window's floor is 1, as before t-wire-version (its min_peer was the server's, kMinPeer), so a
\* window of 6 links to a server of 5, which drops its View and its TakeQueue. NoSilentDrop must reject it.
EXTENDS Hello

WReleases == 1..4
WProto == [r \in WReleases |-> IF r <= 2 THEN 5 ELSE 6]
WWFloor == [r \in WReleases |-> 1]
WSFloor == [r \in WReleases |-> 1]
WAdds == [r \in WReleases |-> CASE r = 1 -> {"send", "signin"}
                                [] r = 3 -> {"view", "takequeue"}
                                [] OTHER -> {}]
=============================================================================
